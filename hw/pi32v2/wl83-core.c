/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "exec/cpu-interrupt.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "cpu.h"
#include "wl83-core.h"

#define WL83_TTMR_BASE 0x00ffe0ec
#define WL83_TTMR_CON 0
#define WL83_TTMR_CNT 4
#define WL83_TTMR_PRD 8
#define WL83_TTMR_ENABLE BIT(0)
#define WL83_TTMR_ACK BIT(6)
#define WL83_TTMR_HZ 16000000
#define WL83_ICFG_BASE 0x00ffe100
#define WL83_ILAT_BASE 0x00ffe1a0
#define WL83_IWKUP_NUM 0x00ffe1b0
#define WL83_CORE_STRIDE 0x800
#define WL83_ISR_ENTRY 0x0011fe00
#define WL83_IRQ_TICK 3
#define WL83_IRQ_TIMER0 4
#define WL83_IRQ_TIMER1 5
#define WL83_IRQ_UART1 8
#define WL83_IRQ_SARADC 15
#define WL83_IRQ_DCP 57
#define WL83_IRQ_SOFT0 120
#define WL83_ICACHE_BASE 0x00ffe400
#define WL83_ICACHE_BUSY BIT(30)
#define WL83_ICACHE_FLUSH_ALL 0xca000010
#define WL83_ICACHE_FLUSH_REGION 0xca000020
#define WL83_ICACHE_INVALIDATE_REGION 0xca000040
#define WL83_L1P_STATUS 0x00ff0500
#define WL83_L1P_INVALIDATE_LINE 0x00ff05d4
#define WL83_L1P_TAG_BASE 0x0037c000
#define WL83_L1P_TAG_SCAN_SIZE (1024 * 8)

#define WL83_TIMER0_BASE 0x00fc0800
#define WL83_TIMER0_CON 0
#define WL83_TIMER0_CNT 4
#define WL83_TIMER0_PRD 8
#define WL83_TIMER0_STOP 0
#define WL83_TIMER0_LRC_MODE 0x1001
#define WL83_TIMER0_ACK BIT(14)
#define WL83_TIMER0_PENDING BIT(15)
#define WL83_TIMER0_LRC_TICK_NS 5000

#define WL83_TIMER1_BASE 0x00fc0814
#define WL83_TIMER1_CON 0
#define WL83_TIMER1_CNT 4
#define WL83_TIMER1_PRD 8
#define WL83_TIMER1_ACK BIT(14)
#define WL83_TIMER1_PENDING BIT(15)
#define WL83_TIMER1_STD12M_MODE 0x1401
#define WL83_TIMER1_PRESCALE_MASK (0xf << 4)
#define WL83_TIMER1_HZ 12000000

typedef struct WL83ICache {
    MemoryRegion iomem;
    uint32_t control;
    uint32_t emu_msg;
    uint32_t region[2];
} WL83ICache;

typedef struct WL83Core {
    MemoryRegion tick_iomem;
    MemoryRegion icfg_iomem;
    MemoryRegion latch_iomem;
    MemoryRegion wake_iomem;
    MemoryRegion l1p_status;
    MemoryRegion l1p_tags;
    MemoryRegion l1p_invalidate;
    CPUState *cpu;
    uint32_t tick[3];
    QEMUTimer *tick_timer;
    int64_t tick_epoch_ns;
    bool tick_pending;
    bool timer0_pending;
    bool timer1_pending;
    bool uart1_pending;
    bool saradc_pending;
    bool dcp_pending;
    uint32_t wake_irq;
    uint32_t icfg[32];
    uint8_t soft_pending;
    WL83ICache icache[2];
} WL83Core;

typedef struct WL83Timer0 {
    MemoryRegion iomem;
    QEMUTimer *timer;
    WL83Core *owner;
    uint32_t control, count, period;
    int64_t epoch_ns;
    bool pending;
} WL83Timer0;

typedef struct WL83Timer1 {
    MemoryRegion iomem;
    QEMUTimer *timer;
    WL83Core *owner;
    uint32_t regs[5];
    int64_t epoch_ns;
} WL83Timer1;

typedef struct WL83DebugRegisters {
    MemoryRegion iomem;
    uint32_t words[16];
} WL83DebugRegisters;

static uint64_t wl83_debug_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83DebugRegisters *s = opaque;

    return s->words[addr / sizeof(uint32_t)];
}

static void wl83_debug_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    WL83DebugRegisters *s = opaque;

    qemu_log_mask(LOG_UNIMP, "%s+%#" HWADDR_PRIx " = %#" PRIx64
                  " (register storage only)\n", memory_region_name(&s->iomem),
                  addr, value);
    s->words[addr / sizeof(uint32_t)] = value;
}

static const MemoryRegionOps wl83_debug_ops = {
    .read = wl83_debug_read,
    .write = wl83_debug_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_debug_reset(void *opaque)
{
    WL83DebugRegisters *s = opaque;

    memset(s->words, 0, sizeof(s->words));
}

static void wl83_debug_init(void)
{
    static const struct {
        hwaddr address;
        unsigned size;
        const char *name;
    } registers[] = {
        { 0x00fc0000, 4, "wl83-lemu.wren" },
        { 0x00fc0014, 16, "wl83-lemu.msg" },
        { 0x00fe0000, 4, "wl83-hemu.wren" },
        { 0x00fe0014, 16, "wl83-hemu.msg" },
        { 0x00ff0200, 4, "wl83-cemu.wren" },
        { 0x00ff0214, 16, "wl83-cemu.msg" },
        { 0x00fc0300, 12, "wl83-wwdg" },
        { 0x00ff031c, 4, "wl83-tzmpu.con7" },
        { 0x00ff035c, 4, "wl83-tzmpu.cid7" },
        { 0x00ff039c, 4, "wl83-tzmpu.beg7" },
        { 0x00ff03dc, 4, "wl83-tzmpu.end7" },
        { 0x00ff0508, 4, "wl83-l1p.emu-msg" },
        { 0x00ffe1c0, 4, "wl83-core0.etm-con" },
        { 0x00ffe200, 0x30, "wl83-core0.emu" },
        { 0x00ffe9c0, 4, "wl83-core1.etm-con" },
        { 0x00ffea00, 0x30, "wl83-core1.emu" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(registers); i++) {
        WL83DebugRegisters *s = g_new0(WL83DebugRegisters, 1);

        memory_region_init_io(&s->iomem, NULL, &wl83_debug_ops, s,
                              registers[i].name, registers[i].size);
        memory_region_add_subregion(get_system_memory(), registers[i].address,
                                    &s->iomem);
        qemu_register_reset(wl83_debug_reset, s);
    }
}

static int wl83_pending_irq(void *opaque)
{
    WL83Core *s = opaque;
    int selected = -1;
    unsigned priority = 0;
    unsigned tick_config = extract32(s->icfg[0], WL83_IRQ_TICK * 4, 4);
    unsigned timer1_config = extract32(s->icfg[0], WL83_IRQ_TIMER1 * 4, 4);
    unsigned uart1_config = extract32(s->icfg[1], (WL83_IRQ_UART1 % 8) * 4, 4);
    unsigned saradc_config = extract32(s->icfg[1], (WL83_IRQ_SARADC % 8) * 4, 4);
    unsigned dcp_config = extract32(s->icfg[WL83_IRQ_DCP / 8],
                                    (WL83_IRQ_DCP % 8) * 4, 4);

    if (s->tick_pending && (tick_config & 1)) {
        selected = WL83_IRQ_TICK;
        priority = tick_config >> 1;
    }
    if (s->timer1_pending && (timer1_config & 1) &&
        (selected < 0 || (timer1_config >> 1) > priority)) {
        selected = WL83_IRQ_TIMER1;
        priority = timer1_config >> 1;
    }
    if (s->uart1_pending && (uart1_config & 1) &&
        (selected < 0 || (uart1_config >> 1) > priority)) {
        selected = WL83_IRQ_UART1;
        priority = uart1_config >> 1;
    }
    if (s->saradc_pending && (saradc_config & 1) &&
        (selected < 0 || (saradc_config >> 1) > priority)) {
        selected = WL83_IRQ_SARADC;
        priority = saradc_config >> 1;
    }

    if (s->dcp_pending && (dcp_config & 1) &&
        (selected < 0 || (dcp_config >> 1) > priority)) {
        selected = WL83_IRQ_DCP;
        priority = dcp_config >> 1;
    }

    for (unsigned bit = 0; bit < 8; bit++) {
        unsigned config = extract32(s->icfg[WL83_IRQ_SOFT0 / 8], bit * 4, 4);

        if ((s->soft_pending & BIT(bit)) && (config & 1) &&
            (selected < 0 || (config >> 1) > priority)) {
            selected = WL83_IRQ_SOFT0 + bit;
            priority = config >> 1;
        }
    }
    return selected;
}

static void wl83_irq_update(WL83Core *s)
{
    if (wl83_pending_irq(s) >= 0) {
        cpu_interrupt(s->cpu, CPU_INTERRUPT_HARD);
    } else {
        cpu_reset_interrupt(s->cpu, CPU_INTERRUPT_HARD);
    }
}

static bool wl83_idle_wake_pending(void *opaque)
{
    WL83Core *s = opaque;

    return s->timer0_pending && s->wake_irq == WL83_IRQ_TIMER0;
}

void wl83_core_set_saradc_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->saradc_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_uart1_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->uart1_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_dcp_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->dcp_pending = level;
    wl83_irq_update(s);
}

static void wl83_timer0_wake(CPUState *cpu, run_on_cpu_data data)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    if (wl83_idle_wake_pending(s)) {
        cpu->halted = false;
    }
}

static void wl83_timer0_expired(void *opaque)
{
    WL83Timer0 *s = opaque;

    s->pending = true;
    s->count = s->period;
    if (s->owner) {
        s->owner->timer0_pending = true;
        if (wl83_idle_wake_pending(s->owner)) {
            async_run_on_cpu(s->owner->cpu, wl83_timer0_wake, RUN_ON_CPU_NULL);
        }
    }
}

static uint64_t wl83_timer0_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Timer0 *s = opaque;

    switch (addr) {
    case WL83_TIMER0_CNT:
        if (timer_pending(s->timer)) {
            int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            uint64_t elapsed = (now - s->epoch_ns) / WL83_TIMER0_LRC_TICK_NS;

            return MIN((uint64_t)s->count + elapsed, s->period);
        }
        return s->count;
    case WL83_TIMER0_PRD:
        return s->period;
    default:
        return s->control | (s->pending ? WL83_TIMER0_PENDING : 0);
    }
}

static MemTxResult wl83_timer0_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83Timer0 *s = opaque;

    if (addr != WL83_TIMER0_CON && s->control == WL83_TIMER0_LRC_MODE) {
        qemu_log_mask(LOG_UNIMP, "wl83-timer0: register write while running\n");
        return MEMTX_ERROR;
    }
    if (addr == WL83_TIMER0_CNT) {
        s->count = value;
    } else if (addr == WL83_TIMER0_PRD) {
        s->period = value;
    } else {
        uint32_t control = value & ~(WL83_TIMER0_ACK | WL83_TIMER0_PENDING);

        if (control != WL83_TIMER0_STOP && control != WL83_TIMER0_LRC_MODE) {
            qemu_log_mask(LOG_UNIMP, "wl83-timer0: unsupported control %#x\n",
                          control);
            return MEMTX_ERROR;
        }
        if (value & WL83_TIMER0_ACK) {
            s->pending = false;
            if (s->owner) {
                s->owner->timer0_pending = false;
            }
        }
        if (control != s->control) {
            if (control == WL83_TIMER0_LRC_MODE && s->pending) {
                qemu_log_mask(LOG_UNIMP, "wl83-timer0: restart without acknowledgement\n");
                return MEMTX_ERROR;
            }
            s->control = control;
            if (control == WL83_TIMER0_LRC_MODE) {
                uint64_t ticks = s->period > s->count ? s->period - s->count : 1;

                s->owner = current_cpu ? PI32V2_CPU(current_cpu)->irq_opaque : NULL;
                s->epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
                timer_mod_ns(s->timer, s->epoch_ns + ticks * WL83_TIMER0_LRC_TICK_NS);
            } else {
                s->count = wl83_timer0_read(s, WL83_TIMER0_CNT, 4);
                timer_del(s->timer);
            }
        }
    }
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_timer0_ops = {
    .read = wl83_timer0_read,
    .write_with_attrs = wl83_timer0_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_timer0_reset(void *opaque)
{
    WL83Timer0 *s = opaque;

    timer_del(s->timer);
    s->control = s->count = s->period = 0;
    s->owner = NULL;
    s->pending = false;
}

static void wl83_timer0_init(void)
{
    WL83Timer0 *s = g_new0(WL83Timer0, 1);

    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wl83_timer0_expired, s);
    memory_region_init_io(&s->iomem, NULL, &wl83_timer0_ops, s,
                          "wl83-timer0-lrc", 12);
    memory_region_add_subregion(get_system_memory(), WL83_TIMER0_BASE, &s->iomem);
    qemu_register_reset(wl83_timer0_reset, s);
}

static bool wl83_timer1_running(WL83Timer1 *s)
{
    return (s->regs[0] & ~WL83_TIMER1_PRESCALE_MASK) == WL83_TIMER1_STD12M_MODE &&
           s->regs[WL83_TIMER1_PRD / 4] != 0;
}

static unsigned wl83_timer1_prescale(WL83Timer1 *s)
{
    /* The SDK timer_div table stores powers of two in encoded order. */
    static const uint8_t shifts[16] = {
        0, 2, 4, 6, 1, 3, 5, 7, 8, 10, 12, 14, 9, 11, 13, 15,
    };

    return shifts[extract32(s->regs[0], 4, 4)];
}

static uint64_t wl83_timer1_elapsed(WL83Timer1 *s, int64_t now)
{
    return muldiv64(now - s->epoch_ns, WL83_TIMER1_HZ, NANOSECONDS_PER_SECOND)
           >> wl83_timer1_prescale(s);
}

static uint32_t wl83_timer1_count(WL83Timer1 *s, int64_t now)
{
    uint64_t count = s->regs[WL83_TIMER1_CNT / 4];

    if (wl83_timer1_running(s)) {
        count += wl83_timer1_elapsed(s, now);
        count %= s->regs[WL83_TIMER1_PRD / 4];
    }
    return count;
}

static void wl83_timer1_schedule(WL83Timer1 *s, int64_t now)
{
    uint64_t ticks = wl83_timer1_elapsed(s, now) +
                     s->regs[WL83_TIMER1_PRD / 4] - wl83_timer1_count(s, now);
    uint64_t deadline = muldiv64_round_up(ticks << wl83_timer1_prescale(s),
                                          NANOSECONDS_PER_SECOND, WL83_TIMER1_HZ);

    timer_mod_ns(s->timer, s->epoch_ns + deadline);
}

static void wl83_timer1_expired(void *opaque)
{
    WL83Timer1 *s = opaque;

    s->owner->timer1_pending = true;
    wl83_irq_update(s->owner);
    wl83_timer1_schedule(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static uint64_t wl83_timer1_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Timer1 *s = opaque;

    if (addr == WL83_TIMER1_CNT) {
        return wl83_timer1_count(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    if (addr == WL83_TIMER1_CON && s->owner->timer1_pending) {
        return s->regs[0] | WL83_TIMER1_PENDING;
    }
    return s->regs[addr / 4];
}

static void wl83_timer1_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    WL83Timer1 *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (addr > WL83_TIMER1_PRD) {
        qemu_log_mask(LOG_UNIMP, "wl83-timer1: PWM/filter register storage only\n");
        s->regs[addr / 4] = value;
        return;
    }
    if (addr == WL83_TIMER1_CON) {
        if (value & WL83_TIMER1_ACK) {
            s->owner->timer1_pending = false;
            wl83_irq_update(s->owner);
        }
        value &= ~(WL83_TIMER1_ACK | WL83_TIMER1_PENDING);
        if (value == s->regs[0]) {
            return;
        }
        if ((value & 3) &&
            (value & ~WL83_TIMER1_PRESCALE_MASK) != WL83_TIMER1_STD12M_MODE) {
            qemu_log_mask(LOG_UNIMP, "wl83-timer1: unsupported control %#"
                          PRIx64 "\n", value);
        }
    }
    s->regs[WL83_TIMER1_CNT / 4] = wl83_timer1_count(s, now);
    s->regs[addr / 4] = value;
    s->epoch_ns = now;

    if (wl83_timer1_running(s)) {
        wl83_timer1_schedule(s, now);
    } else {
        timer_del(s->timer);
    }
}

static const MemoryRegionOps wl83_timer1_ops = {
    .read = wl83_timer1_read,
    .write = wl83_timer1_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_timer1_reset(void *opaque)
{
    WL83Timer1 *s = opaque;

    timer_del(s->timer);
    memset(s->regs, 0, sizeof(s->regs));
    s->epoch_ns = 0;
}

static void wl83_timer1_init(WL83Core *owner)
{
    WL83Timer1 *s = g_new0(WL83Timer1, 1);

    /* The demo firmware registers IRQ 5 on core 0. */
    s->owner = owner;
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wl83_timer1_expired, s);
    memory_region_init_io(&s->iomem, NULL, &wl83_timer1_ops, s,
                          "wl83-timer1", sizeof(s->regs));
    memory_region_add_subregion(get_system_memory(), WL83_TIMER1_BASE, &s->iomem);
    qemu_register_reset(wl83_timer1_reset, s);
}

static uint64_t wl83_wake_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Core *s = opaque;

    return s->wake_irq;
}

static void wl83_wake_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    WL83Core *s = opaque;

    s->wake_irq = value;
}

static const MemoryRegionOps wl83_wake_ops = {
    .read = wl83_wake_read,
    .write = wl83_wake_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_tick_elapsed(WL83Core *s, int64_t now)
{
    return muldiv64(now - s->tick_epoch_ns, WL83_TTMR_HZ, NANOSECONDS_PER_SECOND);
}

static uint64_t wl83_tick_period(WL83Core *s)
{
    return (uint64_t)s->tick[WL83_TTMR_PRD / 4] + 1;
}

static uint32_t wl83_tick_count(WL83Core *s, int64_t now)
{
    uint32_t count = s->tick[WL83_TTMR_CNT / 4];

    if (s->tick[0] & WL83_TTMR_ENABLE) {
        count = (count + wl83_tick_elapsed(s, now)) % wl83_tick_period(s);
    }
    return count;
}

static void wl83_tick_schedule(WL83Core *s, int64_t now)
{
    uint64_t elapsed = wl83_tick_elapsed(s, now);
    uint64_t remaining = wl83_tick_period(s) - wl83_tick_count(s, now);
    uint64_t deadline = muldiv64_round_up(elapsed + remaining,
                                          NANOSECONDS_PER_SECOND, WL83_TTMR_HZ);

    timer_mod_ns(s->tick_timer, s->tick_epoch_ns + deadline);
}

static void wl83_tick_expired(void *opaque)
{
    WL83Core *s = opaque;

    s->tick_pending = true;
    wl83_irq_update(s);
    wl83_tick_schedule(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static uint64_t wl83_tick_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Core *s = opaque;

    if (addr == WL83_TTMR_CNT) {
        return wl83_tick_count(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }

    return s->tick[addr / sizeof(uint32_t)];
}

static void wl83_tick_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    WL83Core *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (addr == WL83_TTMR_CON) {
        if (value & WL83_TTMR_ACK) {
            s->tick_pending = false;
            wl83_irq_update(s);
        }
        value &= 0xff & ~WL83_TTMR_ACK;
        if (value == s->tick[0]) {
            return;
        }
    }
    s->tick[WL83_TTMR_CNT / 4] = wl83_tick_count(s, now);
    s->tick[addr / 4] = value;
    s->tick_epoch_ns = now;

    if (s->tick[0] & WL83_TTMR_ENABLE) {
        wl83_tick_schedule(s, now);
    } else {
        timer_del(s->tick_timer);
    }
}

static bool wl83_tick_accepts(void *opaque, hwaddr addr, unsigned size,
                              bool is_write, MemTxAttrs attrs)
{
    return size == 4 || (addr == 0 && size == 1);
}

static const MemoryRegionOps wl83_tick_ops = {
    .read = wl83_tick_read,
    .write = wl83_tick_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .accepts = wl83_tick_accepts,
    },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static uint64_t wl83_icfg_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Core *s = opaque;

    return s->icfg[addr / sizeof(uint32_t)];
}

static void wl83_icfg_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    WL83Core *s = opaque;

    s->icfg[addr / sizeof(uint32_t)] = value;
    wl83_irq_update(s);
}

static const MemoryRegionOps wl83_icfg_ops = {
    .read = wl83_icfg_read,
    .write = wl83_icfg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_latch_read(void *opaque, hwaddr addr, unsigned size)
{
    /* The SDK uses read-modify-write on the write-only set register. */
    return 0;
}

static void wl83_latch_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    WL83Core *s = opaque;

    if (addr == 0) {
        s->soft_pending |= value;
    } else {
        s->soft_pending &= ~value;
    }
    wl83_irq_update(s);
}

static const MemoryRegionOps wl83_latch_ops = {
    .read = wl83_latch_read,
    .write = wl83_latch_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static MemTxResult wl83_icache_read(void *opaque, hwaddr addr, uint64_t *value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83ICache *s = opaque;

    if (addr == 0) {
        *value = s->control | BIT(31);
        return MEMTX_OK;
    }
    if (addr == 8) {
        *value = s->emu_msg;
        return MEMTX_OK;
    }
    if (addr == 0x14 || addr == 0x18) {
        *value = s->region[(addr - 0x14) / 4];
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-icache: unsupported read at %#" HWADDR_PRIx
                  "\n", addr);
    return MEMTX_ERROR;
}

static MemTxResult wl83_icache_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    WL83ICache *s = opaque;

    if (addr == 0) {
        s->control = value & ~WL83_ICACHE_BUSY;
        return MEMTX_OK;
    }
    if (addr == 8) {
        qemu_log_mask(LOG_UNIMP, "wl83-icache: EMU_MSG register storage only\n");
        s->emu_msg = value;
        return MEMTX_OK;
    }
    if (addr == 0x14 || addr == 0x18) {
        s->region[(addr - 0x14) / 4] = value;
        return MEMTX_OK;
    }
    /* Direct boot uses coherent guest memory, so these commands complete here. */
    if (addr == 0x10 && (value == WL83_ICACHE_FLUSH_ALL ||
                        value == WL83_ICACHE_FLUSH_REGION ||
                        value == WL83_ICACHE_INVALIDATE_REGION)) {
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-icache: unsupported write %#" PRIx64
                  " at offset %#" HWADDR_PRIx "\n", value, addr);
    return MEMTX_ERROR;
}

static const MemoryRegionOps wl83_icache_ops = {
    .read_with_attrs = wl83_icache_read,
    .write_with_attrs = wl83_icache_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_cache_status_read(void *opaque, hwaddr addr, unsigned size)
{
    /* IcuWaitIdle and DcuWaitIdle test bit 31 for completion. */
    return BIT(31);
}

static const MemoryRegionOps wl83_cache_status_ops = {
    .read = wl83_cache_status_read,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_cache_tag_read(void *opaque, hwaddr addr, unsigned size)
{
    /* Coherent direct boot has no modeled guest cache lines. */
    return 0;
}

static const MemoryRegionOps wl83_cache_tag_ops = {
    .read = wl83_cache_tag_read,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_l1p_invalidate_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size)
{
    /* Coherent direct boot has no guest L1P line to invalidate. */
}

static const MemoryRegionOps wl83_l1p_invalidate_ops = {
    .write = wl83_l1p_invalidate_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_core_reset(void *opaque)
{
    WL83Core *s = opaque;

    memset(s->tick, 0, sizeof(s->tick));
    timer_del(s->tick_timer);
    s->tick_epoch_ns = 0;
    s->tick_pending = false;
    s->timer0_pending = false;
    s->timer1_pending = false;
    s->uart1_pending = false;
    s->saradc_pending = false;
    s->dcp_pending = false;
    s->wake_irq = 0;
    memset(s->icfg, 0, sizeof(s->icfg));
    s->soft_pending = 0;
    for (size_t i = 0; i < ARRAY_SIZE(s->icache); i++) {
        s->icache[i].control = 0;
        s->icache[i].emu_msg = 0;
        memset(s->icache[i].region, 0, sizeof(s->icache[i].region));
    }
    wl83_irq_update(s);
}

void wl83_core_init(CPUState *cpu)
{
    WL83Core *s = g_new0(WL83Core, 1);
    PI32V2CPU *pi32 = PI32V2_CPU(cpu);
    hwaddr offset = cpu->cpu_index * WL83_CORE_STRIDE;

    s->cpu = cpu;
    if (!offset) {
        wl83_debug_init();
        wl83_timer0_init();
        wl83_timer1_init(s);
    }
    pi32->pending_irq = wl83_pending_irq;
    pi32->idle_wake_pending = wl83_idle_wake_pending;
    pi32->irq_opaque = s;
    pi32->vector_base = WL83_ISR_ENTRY;
    /* The ELF direct-boot clock starts at the SDK's 16 MHz system rate. */
    s->tick_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wl83_tick_expired, s);
    memory_region_init_io(&s->tick_iomem, NULL, &wl83_tick_ops, s,
                          "wl83-core-tick", sizeof(s->tick));
    memory_region_add_subregion(get_system_memory(), WL83_TTMR_BASE + offset,
                                &s->tick_iomem);
    memory_region_init_io(&s->icfg_iomem, NULL, &wl83_icfg_ops, s,
                          "wl83-core-icfg", sizeof(s->icfg));
    memory_region_add_subregion(get_system_memory(), WL83_ICFG_BASE + offset,
                                &s->icfg_iomem);
    memory_region_init_io(&s->latch_iomem, NULL, &wl83_latch_ops, s,
                          "wl83-core-ilat", 8);
    memory_region_add_subregion(get_system_memory(), WL83_ILAT_BASE + offset,
                                &s->latch_iomem);
    memory_region_init_io(&s->wake_iomem, NULL, &wl83_wake_ops, s,
                          "wl83-core-iwkup", 4);
    memory_region_add_subregion(get_system_memory(), WL83_IWKUP_NUM + offset,
                                &s->wake_iomem);
    if (!offset) {
        /* The SDK polls both ICU banks even with one vCPU. */
        for (size_t i = 0; i < ARRAY_SIZE(s->icache); i++) {
            WL83ICache *cache = &s->icache[i];

            memory_region_init_io(&cache->iomem, NULL, &wl83_icache_ops, cache,
                                  i ? "wl83-core1-icache" : "wl83-core0-icache",
                                  0x1c);
            memory_region_add_subregion(get_system_memory(),
                                        WL83_ICACHE_BASE + i * WL83_CORE_STRIDE,
                                        &cache->iomem);
        }
        memory_region_init_io(&s->l1p_status, NULL, &wl83_cache_status_ops, s,
                              "wl83-l1p.status", 4);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_STATUS,
                                    &s->l1p_status);
        memory_region_init_io(&s->l1p_tags, NULL, &wl83_cache_tag_ops, s,
                              "wl83-l1p.tags", WL83_L1P_TAG_SCAN_SIZE);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_TAG_BASE,
                                    &s->l1p_tags);
        memory_region_init_io(&s->l1p_invalidate, NULL, &wl83_l1p_invalidate_ops,
                              s, "wl83-l1p.invalidate", 4);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_INVALIDATE_LINE,
                                    &s->l1p_invalidate);
    }
    qemu_register_reset(wl83_core_reset, s);
}
