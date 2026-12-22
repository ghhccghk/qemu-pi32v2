/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bitmap.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "exec/cpu-interrupt.h"
#include "hw/core/irq.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "trace/trace-hw_pi32v2.h"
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
#define WL83_IRQ_UART2 9
#define WL83_IRQ_SPI1 11
#define WL83_IRQ_EXTI 14
#define WL83_IRQ_SARADC 15
#define WL83_IRQ_GPCNT 16
#define WL83_IRQ_PMU_SOFT 21
#define WL83_IRQ_SPI2 28
#define WL83_IRQ_CAN 36
#define WL83_IRQ_LEDC 37
#define WL83_IRQ_TIMER4 40
#define WL83_IRQ_TIMER5 41
#define WL83_IRQ_DCP 57
#define WL83_IRQ_DMM 77
#define WL83_IRQ_DMA2D 82
#define WL83_IRQ_GPU 83
#define WL83_IRQ_SOFT0 120
#define WL83_ICACHE_BASE 0x00ffe400
#define WL83_ICACHE_BUSY BIT(30)
#define WL83_ICACHE_FLUSH_ALL 0xca000010
#define WL83_ICACHE_FLUSH_REGION 0xca000020
#define WL83_ICACHE_INVALIDATE_REGION 0xca000040
#define WL83_L1P_CON 0x00ff0500
#define WL83_L1P_ENABLE BIT(0)
#define WL83_L1P_WAY_MASK (0xff << 8)
#define WL83_L1P_IDLE BIT(31)
#define WL83_L1P_FLUSH_LINE 0x00ff05c8
#define WL83_L1P_FLUSH_INVALIDATE_LINE 0x00ff05cc
#define WL83_L1P_INVALIDATE_LINE 0x00ff05d4
#define WL83_L1P_TAG_BASE 0x0037c000
#define WL83_L1P_TAG_SCAN_SIZE (1024 * 8)
#define WL83_L1P_AUX_TAG_BASE 0x0037f000
#define WL83_L1P_AUX_TAG_SIZE 0x400

#define WL83_TIMER0_BASE 0x00fc0800
#define WL83_TIMER0_CON 0
#define WL83_TIMER0_CNT 4
#define WL83_TIMER0_PRD 8
#define WL83_TIMER0_STOP 0
#define WL83_TIMER0_LRC_MODE 0x1001
#define WL83_TIMER0_RC16M_MODE 0x0c11
#define WL83_TIMER0_MARGIN_MODE 0x1811
#define WL83_TIMER0_ACK BIT(14)
#define WL83_TIMER0_PENDING BIT(15)
#define WL83_TIMER0_LRC_HZ 200000
/* Rates implied by the SDK's udelay_rc_16M and udelay_margin routines. */
#define WL83_TIMER0_RC16M_HZ 4000000
#define WL83_TIMER0_MARGIN_HZ 6000000

#define WL83_TIMER1_BASE 0x00fc0814
#define WL83_TIMER1_STD12M_MODE 0x1401
#define WL83_TIMER1_HZ 12000000
#define WL83_TIMER4_BASE 0x00fc0850
#define WL83_TIMER4_LSB_MODE 0x0401
#define WL83_TIMER4_OSC_MODE 0x0009
/* LSB rate observed in the SDK's NOR boot configuration. */
#define WL83_TIMER4_LSB_HZ 16000000
/* timer_test2 uses clk_get("osc") with the SDK's 24 MHz configuration. */
#define WL83_TIMER4_OSC_HZ 24000000
#define WL83_TIMER_CON 0
#define WL83_TIMER_CNT 4
#define WL83_TIMER_PRD 8
#define WL83_TIMER_ACK BIT(14)
#define WL83_TIMER_PENDING BIT(15)
#define WL83_TIMER_PRESCALE_MASK (0xf << 4)
#define WL83_TIMER5_BASE 0x00fc0864
#define WL83_TIMER_CAPTURE_RISING 2
#define WL83_TIMER_CAPTURE_FALLING 3
#define WL83_TIMER_CAPTURE_MODE 3
#define WL83_TIMER_CAPTURE_CLOCK_MASK (0xf << 10)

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
    MemoryRegion l1p_con_iomem;
    MemoryRegion l1p_tags;
    MemoryRegion l1p_aux_tags;
    MemoryRegion l1p_line_commands;
    CPUState *cpu;
    uint32_t tick[3];
    QEMUTimer *tick_timer;
    int64_t tick_epoch_ns;
    bool tick_pending;
    bool timer0_pending;
    bool timer1_pending;
    bool timer4_pending;
    bool timer5_pending;
    uint8_t uart_pending;
    bool spi1_pending;
    bool spi2_pending;
    bool can_pending;
    bool saradc_pending;
    bool gpcnt_pending;
    bool pmu_soft_pending;
    bool ledc_pending;
    bool dcp_pending;
    bool dma2d_pending;
    bool gpu_pending;
    uint32_t wake_irq;
    uint32_t icfg[32];
    uint32_t l1p_control;
    uint8_t soft_pending;
    DECLARE_BITMAP(preview_pending, 128);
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

typedef struct WL83PeriodicTimerClock {
    uint32_t mode;
    uint32_t frequency;
} WL83PeriodicTimerClock;

typedef struct WL83PeriodicTimer {
    MemoryRegion iomem;
    QEMUTimer *timer;
    WL83Core *owner;
    bool *pending;
    const WL83PeriodicTimerClock *clocks;
    size_t num_clocks;
    hwaddr base;
    uint32_t regs[5];
    int64_t epoch_ns;
} WL83PeriodicTimer;

typedef struct WL83CaptureTimer {
    MemoryRegion iomem;
    WL83Core *cores[2];
    uint32_t control, count, captured;
    uint32_t clock_hz;
    int64_t epoch_ns;
    bool pending;
} WL83CaptureTimer;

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

static void wl83_debug_map(hwaddr address, unsigned size, const char *name)
{
    WL83DebugRegisters *s = g_new0(WL83DebugRegisters, 1);

    memory_region_init_io(&s->iomem, NULL, &wl83_debug_ops, s, name, size);
    memory_region_add_subregion(get_system_memory(), address, &s->iomem);
    qemu_register_reset(wl83_debug_reset, s);
}

void wl83_sdram_protection_storage_init(void)
{
    /* Region 6 of TZMPU and region 3 of TZASC are configured by debug_init. */
    wl83_debug_map(0x00ff0318, 4, "wl83-tzmpu.con6");
    wl83_debug_map(0x00ff0358, 4, "wl83-tzmpu.cid6");
    wl83_debug_map(0x00ff0398, 4, "wl83-tzmpu.beg6");
    wl83_debug_map(0x00ff03d8, 4, "wl83-tzmpu.end6");
    wl83_debug_map(0x00fe0a0c, 4, "wl83-tzasc.con3");
    wl83_debug_map(0x00fe0a4c, 4, "wl83-tzasc.rgn3");
    wl83_debug_map(0x00fe0a8c, 4, "wl83-tzasc.ida3");
    wl83_debug_map(0x00fe0acc, 4, "wl83-tzasc.idb3");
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
        wl83_debug_map(registers[i].address, registers[i].size,
                       registers[i].name);
    }
}

static int wl83_pending_irq(void *opaque)
{
    WL83Core *s = opaque;
    int selected = -1;
    unsigned priority = 0;
    unsigned tick_config = extract32(s->icfg[0], WL83_IRQ_TICK * 4, 4);
    unsigned timer1_config = extract32(s->icfg[0], WL83_IRQ_TIMER1 * 4, 4);
    unsigned spi1_config = extract32(s->icfg[1], (WL83_IRQ_SPI1 % 8) * 4, 4);
    unsigned saradc_config = extract32(s->icfg[1], (WL83_IRQ_SARADC % 8) * 4, 4);
    unsigned gpcnt_config = extract32(s->icfg[WL83_IRQ_GPCNT / 8],
                                     (WL83_IRQ_GPCNT % 8) * 4, 4);
    unsigned pmu_config = extract32(s->icfg[WL83_IRQ_PMU_SOFT / 8],
                                   (WL83_IRQ_PMU_SOFT % 8) * 4, 4);
    unsigned spi2_config = extract32(s->icfg[WL83_IRQ_SPI2 / 8],
                                     (WL83_IRQ_SPI2 % 8) * 4, 4);
    unsigned can_config = extract32(s->icfg[WL83_IRQ_CAN / 8],
                                    (WL83_IRQ_CAN % 8) * 4, 4);
    unsigned ledc_config = extract32(s->icfg[WL83_IRQ_LEDC / 8],
                                     (WL83_IRQ_LEDC % 8) * 4, 4);
    unsigned timer4_config = extract32(s->icfg[WL83_IRQ_TIMER4 / 8],
                                       (WL83_IRQ_TIMER4 % 8) * 4, 4);
    unsigned timer5_config = extract32(s->icfg[WL83_IRQ_TIMER5 / 8],
                                       (WL83_IRQ_TIMER5 % 8) * 4, 4);
    unsigned dcp_config = extract32(s->icfg[WL83_IRQ_DCP / 8],
                                    (WL83_IRQ_DCP % 8) * 4, 4);
    unsigned dma2d_config = extract32(s->icfg[WL83_IRQ_DMA2D / 8],
                                      (WL83_IRQ_DMA2D % 8) * 4, 4);
    unsigned gpu_config = extract32(s->icfg[WL83_IRQ_GPU / 8],
                                    (WL83_IRQ_GPU % 8) * 4, 4);

    if (s->tick_pending && (tick_config & 1)) {
        selected = WL83_IRQ_TICK;
        priority = tick_config >> 1;
    }
    if (s->timer1_pending && (timer1_config & 1) &&
        (selected < 0 || (timer1_config >> 1) > priority)) {
        selected = WL83_IRQ_TIMER1;
        priority = timer1_config >> 1;
    }
    for (unsigned irq = WL83_IRQ_UART1; irq <= WL83_IRQ_UART2; irq++) {
        unsigned config = extract32(s->icfg[irq / 8], (irq % 8) * 4, 4);

        if ((s->uart_pending & BIT(irq - WL83_IRQ_UART1)) && (config & 1) &&
            (selected < 0 || (config >> 1) > priority)) {
            selected = irq;
            priority = config >> 1;
        }
    }
    if (s->spi1_pending && (spi1_config & 1) &&
        (selected < 0 || (spi1_config >> 1) > priority)) {
        selected = WL83_IRQ_SPI1;
        priority = spi1_config >> 1;
    }
    if (s->saradc_pending && (saradc_config & 1) &&
        (selected < 0 || (saradc_config >> 1) > priority)) {
        selected = WL83_IRQ_SARADC;
        priority = saradc_config >> 1;
    }
    if (s->gpcnt_pending && (gpcnt_config & 1) &&
        (selected < 0 || (gpcnt_config >> 1) > priority)) {
        selected = WL83_IRQ_GPCNT;
        priority = gpcnt_config >> 1;
    }
    if (s->pmu_soft_pending && (pmu_config & 1) &&
        (selected < 0 || (pmu_config >> 1) > priority)) {
        selected = WL83_IRQ_PMU_SOFT;
        priority = pmu_config >> 1;
    }
    if (s->spi2_pending && (spi2_config & 1) &&
        (selected < 0 || (spi2_config >> 1) > priority)) {
        selected = WL83_IRQ_SPI2;
        priority = spi2_config >> 1;
    }
    if (s->can_pending && (can_config & 1) &&
        (selected < 0 || (can_config >> 1) > priority)) {
        selected = WL83_IRQ_CAN;
        priority = can_config >> 1;
    }
    if (s->ledc_pending && (ledc_config & 1) &&
        (selected < 0 || (ledc_config >> 1) > priority)) {
        selected = WL83_IRQ_LEDC;
        priority = ledc_config >> 1;
    }
    if (s->timer4_pending && (timer4_config & 1) &&
        (selected < 0 || (timer4_config >> 1) > priority)) {
        selected = WL83_IRQ_TIMER4;
        priority = timer4_config >> 1;
    }
    if (s->timer5_pending && (timer5_config & 1) &&
        (selected < 0 || (timer5_config >> 1) > priority)) {
        selected = WL83_IRQ_TIMER5;
        priority = timer5_config >> 1;
    }
    if (s->dcp_pending && (dcp_config & 1) &&
        (selected < 0 || (dcp_config >> 1) > priority)) {
        selected = WL83_IRQ_DCP;
        priority = dcp_config >> 1;
    }
    if (s->dma2d_pending && (dma2d_config & 1) &&
        (selected < 0 || (dma2d_config >> 1) > priority)) {
        selected = WL83_IRQ_DMA2D;
        priority = dma2d_config >> 1;
    }
    if (s->gpu_pending && (gpu_config & 1) &&
        (selected < 0 || (gpu_config >> 1) > priority)) {
        selected = WL83_IRQ_GPU;
        priority = gpu_config >> 1;
    }

    for (unsigned bit = 0; bit < 8; bit++) {
        unsigned config = extract32(s->icfg[WL83_IRQ_SOFT0 / 8], bit * 4, 4);

        if ((s->soft_pending & BIT(bit)) && (config & 1) &&
            (selected < 0 || (config >> 1) > priority)) {
            selected = WL83_IRQ_SOFT0 + bit;
            priority = config >> 1;
        }
    }
    for (unsigned irq = find_first_bit(s->preview_pending, 128);
         irq < 128; irq = find_next_bit(s->preview_pending, 128, irq + 1)) {
        unsigned config = extract32(s->icfg[irq / 8], (irq % 8) * 4, 4);

        if ((config & 1) && (selected < 0 || (config >> 1) > priority)) {
            selected = irq;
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

static void wl83_core_set_preview_irq(CPUState *cpu, unsigned irq, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    if (test_bit(irq, s->preview_pending) != level) {
        change_bit(irq, s->preview_pending);
        trace_wl83_preview_irq(cpu->cpu_index, irq, level);
        wl83_irq_update(s);
    }
}

void wl83_core_set_exti_irq(CPUState *cpu, bool level)
{
    wl83_core_set_preview_irq(cpu, WL83_IRQ_EXTI, level);
}

void wl83_core_set_dmm_irq(CPUState *cpu, bool level)
{
    wl83_core_set_preview_irq(cpu, WL83_IRQ_DMM, level);
}

void wl83_core_set_saradc_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->saradc_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_gpcnt_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->gpcnt_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_pmu_soft_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->pmu_soft_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_uart_irq(CPUState *cpu, unsigned port, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    assert(port == 1 || port == 2);
    s->uart_pending = deposit32(s->uart_pending, port - 1, 1, level);
    wl83_irq_update(s);
}

void wl83_core_set_spi1_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->spi1_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_spi2_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->spi2_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_can_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->can_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_ledc_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->ledc_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_dcp_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->dcp_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_dma2d_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->dma2d_pending = level;
    wl83_irq_update(s);
}

void wl83_core_set_gpu_irq(CPUState *cpu, bool level)
{
    WL83Core *s = PI32V2_CPU(cpu)->irq_opaque;

    s->gpu_pending = level;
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

static unsigned wl83_timer0_frequency(uint32_t control)
{
    switch (control) {
    case WL83_TIMER0_LRC_MODE:
        return WL83_TIMER0_LRC_HZ;
    case WL83_TIMER0_RC16M_MODE:
        return WL83_TIMER0_RC16M_HZ;
    case WL83_TIMER0_MARGIN_MODE:
        return WL83_TIMER0_MARGIN_HZ;
    default:
        return 0;
    }
}

static uint64_t wl83_timer0_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Timer0 *s = opaque;

    switch (addr) {
    case WL83_TIMER0_CNT:
        if (timer_pending(s->timer)) {
            int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            uint64_t elapsed = muldiv64(now - s->epoch_ns,
                                       wl83_timer0_frequency(s->control),
                                       NANOSECONDS_PER_SECOND);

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

    if (addr != WL83_TIMER0_CON && s->control != WL83_TIMER0_STOP) {
        qemu_log_mask(LOG_UNIMP, "wl83-timer0: register write while running\n");
        return MEMTX_ERROR;
    }
    if (addr == WL83_TIMER0_CNT) {
        s->count = value;
    } else if (addr == WL83_TIMER0_PRD) {
        s->period = value;
    } else {
        uint32_t control = value & ~(WL83_TIMER0_ACK | WL83_TIMER0_PENDING);
        unsigned frequency = wl83_timer0_frequency(control);

        if (control != WL83_TIMER0_STOP && !frequency) {
            qemu_log_mask(LOG_UNIMP, "wl83-timer0: unsupported control %#x\n",
                          control);
            return MEMTX_ERROR;
        }
        if (control != WL83_TIMER0_STOP && control != s->control &&
            s->control != WL83_TIMER0_STOP) {
            qemu_log_mask(LOG_UNIMP, "wl83-timer0: mode change while running\n");
            return MEMTX_ERROR;
        }
        if (value & WL83_TIMER0_ACK) {
            s->pending = false;
            if (s->owner) {
                s->owner->timer0_pending = false;
            }
        }
        if (control != s->control) {
            if (control != WL83_TIMER0_STOP && s->pending) {
                qemu_log_mask(LOG_UNIMP, "wl83-timer0: restart without acknowledgement\n");
                return MEMTX_ERROR;
            }
            if (control != WL83_TIMER0_STOP) {
                uint64_t ticks = s->period > s->count ? s->period - s->count : 1;
                uint64_t duration = muldiv64_round_up(ticks,
                                                     NANOSECONDS_PER_SECOND,
                                                     frequency);

                s->owner = control == WL83_TIMER0_LRC_MODE && current_cpu ?
                           PI32V2_CPU(current_cpu)->irq_opaque : NULL;
                s->epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
                timer_mod_ns(s->timer, s->epoch_ns + duration);
            } else {
                s->count = wl83_timer0_read(s, WL83_TIMER0_CNT, 4);
                timer_del(s->timer);
            }
            s->control = control;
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
                          "wl83-timer0", 12);
    memory_region_add_subregion(get_system_memory(), WL83_TIMER0_BASE, &s->iomem);
    qemu_register_reset(wl83_timer0_reset, s);
}

static uint32_t wl83_periodic_timer_hz(const WL83PeriodicTimer *s, uint32_t con)
{
    uint32_t mode = con & ~WL83_TIMER_PRESCALE_MASK;

    for (size_t i = 0; i < s->num_clocks; i++) {
        if (mode == s->clocks[i].mode) {
            return s->clocks[i].frequency;
        }
    }
    return 0;
}

static unsigned wl83_timer_prescale(uint32_t control)
{
    /* The SDK timer_div table stores powers of two in encoded order. */
    static const uint8_t shifts[16] = {
        0, 2, 4, 6, 1, 3, 5, 7, 8, 10, 12, 14, 9, 11, 13, 15,
    };

    return shifts[extract32(control, 4, 4)];
}

static uint64_t wl83_periodic_timer_elapsed(WL83PeriodicTimer *s, int64_t now,
                                           uint32_t hz)
{
    return muldiv64(now - s->epoch_ns, hz, NANOSECONDS_PER_SECOND)
           >> wl83_timer_prescale(s->regs[0]);
}

static uint32_t wl83_periodic_timer_count(WL83PeriodicTimer *s, int64_t now)
{
    uint64_t count = s->regs[WL83_TIMER_CNT / 4];
    uint32_t hz = wl83_periodic_timer_hz(s, s->regs[0]);
    uint32_t period = s->regs[WL83_TIMER_PRD / 4];

    if (hz && period) {
        count += wl83_periodic_timer_elapsed(s, now, hz);
        count %= period;
    }
    return count;
}

static void wl83_periodic_timer_schedule(WL83PeriodicTimer *s, int64_t now,
                                         uint32_t hz)
{
    uint32_t count = wl83_periodic_timer_count(s, now);
    unsigned prescale = wl83_timer_prescale(s->regs[0]);
    uint64_t ticks = wl83_periodic_timer_elapsed(s, now, hz) +
                     s->regs[WL83_TIMER_PRD / 4] - count;
    uint64_t deadline = muldiv64_round_up(ticks << prescale,
                                          NANOSECONDS_PER_SECOND, hz);

    timer_mod_ns(s->timer, s->epoch_ns + deadline);
}

static void wl83_periodic_timer_expired(void *opaque)
{
    WL83PeriodicTimer *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t hz = wl83_periodic_timer_hz(s, s->regs[0]);

    *s->pending = true;
    trace_wl83_periodic_timer_expired(s->base, s->regs[0], now);
    wl83_irq_update(s->owner);
    wl83_periodic_timer_schedule(s, now, hz);
}

static uint64_t wl83_periodic_timer_read(void *opaque, hwaddr addr,
                                         unsigned size)
{
    WL83PeriodicTimer *s = opaque;

    if (addr == WL83_TIMER_CNT) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        return wl83_periodic_timer_count(s, now);
    }
    if (addr == WL83_TIMER_CON && *s->pending) {
        return s->regs[0] | WL83_TIMER_PENDING;
    }
    return s->regs[addr / 4];
}

static void wl83_periodic_timer_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    WL83PeriodicTimer *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t hz;

    if (addr > WL83_TIMER_PRD) {
        qemu_log_mask(LOG_UNIMP, "%s: PWM/filter register storage only\n",
                      memory_region_name(&s->iomem));
        s->regs[addr / 4] = value;
        return;
    }
    if (addr == WL83_TIMER_CON) {
        if (value & WL83_TIMER_ACK) {
            *s->pending = false;
            wl83_irq_update(s->owner);
        }
        value &= ~(WL83_TIMER_ACK | WL83_TIMER_PENDING);
        if (value == s->regs[0]) {
            return;
        }
        if ((value & 3) && !wl83_periodic_timer_hz(s, value)) {
            qemu_log_mask(LOG_UNIMP, "%s: unsupported control 0x%"
                          PRIx64 "\n", memory_region_name(&s->iomem), value);
        }
    }
    s->regs[WL83_TIMER_CNT / 4] = wl83_periodic_timer_count(s, now);
    s->regs[addr / 4] = value;
    s->epoch_ns = now;

    hz = wl83_periodic_timer_hz(s, s->regs[0]);
    if (hz && s->regs[WL83_TIMER_PRD / 4]) {
        wl83_periodic_timer_schedule(s, now, hz);
    } else {
        timer_del(s->timer);
    }
}

static const MemoryRegionOps wl83_periodic_timer_ops = {
    .read = wl83_periodic_timer_read,
    .write = wl83_periodic_timer_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_periodic_timer_reset(void *opaque)
{
    WL83PeriodicTimer *s = opaque;

    timer_del(s->timer);
    memset(s->regs, 0, sizeof(s->regs));
    s->epoch_ns = 0;
}

static void wl83_periodic_timer_init(WL83Core *owner, bool *pending,
                                    hwaddr base, const char *name,
                                    const WL83PeriodicTimerClock *clocks,
                                    size_t num_clocks)
{
    WL83PeriodicTimer *s = g_new0(WL83PeriodicTimer, 1);

    s->owner = owner;
    s->pending = pending;
    s->clocks = clocks;
    s->num_clocks = num_clocks;
    s->base = base;
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wl83_periodic_timer_expired, s);
    memory_region_init_io(&s->iomem, NULL, &wl83_periodic_timer_ops, s,
                          name, sizeof(s->regs));
    memory_region_add_subregion(get_system_memory(), base, &s->iomem);
    qemu_register_reset(wl83_periodic_timer_reset, s);
}

static void wl83_capture_pending(WL83CaptureTimer *s, bool level)
{
    s->pending = level;
    for (size_t i = 0; i < ARRAY_SIZE(s->cores); i++) {
        WL83Core *core = s->cores[i];

        if (core) {
            core->timer5_pending = level;
            wl83_irq_update(core);
        }
    }
}

static uint32_t wl83_capture_count(const WL83CaptureTimer *s, int64_t now)
{
    uint64_t ticks = muldiv64(now - s->epoch_ns, s->clock_hz,
                             NANOSECONDS_PER_SECOND);

    return s->count + (ticks >> wl83_timer_prescale(s->control));
}

static void wl83_capture_edge(void *opaque, int pin, int level)
{
    WL83CaptureTimer *s = opaque;
    int mode = level ? WL83_TIMER_CAPTURE_RISING : WL83_TIMER_CAPTURE_FALLING;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->clock_hz && (s->control & WL83_TIMER_CAPTURE_MODE) == mode) {
        s->captured = wl83_capture_count(s, now);
        trace_wl83_timer5_capture(level, s->captured, now);
        wl83_capture_pending(s, true);
    }
}

static MemTxResult wl83_capture_read(void *opaque, hwaddr addr, uint64_t *value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83CaptureTimer *s = opaque;

    switch (addr) {
    case WL83_TIMER_CON:
        *value = s->control | (s->pending ? WL83_TIMER_PENDING : 0);
        return MEMTX_OK;
    case WL83_TIMER_CNT:
        *value = wl83_capture_count(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        return MEMTX_OK;
    case WL83_TIMER_PRD:
        *value = s->captured;
        return MEMTX_OK;
    default:
        return MEMTX_ERROR;
    }
}

static MemTxResult wl83_capture_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    WL83CaptureTimer *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t control, hz = 0;

    switch (addr) {
    case WL83_TIMER_CON:
        control = value & ~(WL83_TIMER_ACK | WL83_TIMER_PENDING);
        if (control & ~(WL83_TIMER_CAPTURE_MODE | WL83_TIMER_PRESCALE_MASK |
                        WL83_TIMER_CAPTURE_CLOCK_MASK)) {
            break;
        }
        if (control & BIT(1)) {
            switch (extract32(control, 10, 4)) {
            case 1:
                hz = WL83_TIMER4_LSB_HZ;
                break;
            case 5:
                hz = WL83_TIMER1_HZ;
                break;
            }
        }
        if (!hz && (control & WL83_TIMER_CAPTURE_MODE)) {
            break;
        }
        if (value & WL83_TIMER_ACK) {
            wl83_capture_pending(s, false);
        }
        if ((s->control ^ control) & ~BIT(0)) {
            s->count = wl83_capture_count(s, now);
            s->epoch_ns = now;
        }
        s->control = control;
        s->clock_hz = hz;
        return MEMTX_OK;
    case WL83_TIMER_CNT:
        s->count = value;
        s->epoch_ns = now;
        trace_wl83_timer5_count_write(s->count, now);
        return MEMTX_OK;
    case WL83_TIMER_PRD:
        s->captured = value;
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-timer5: unsupported write %#" HWADDR_PRIx
                  " = %#" PRIx64 "\n", addr, value);
    return MEMTX_ERROR;
}

static const MemoryRegionOps wl83_capture_ops = {
    .read_with_attrs = wl83_capture_read,
    .write_with_attrs = wl83_capture_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_capture_reset(void *opaque)
{
    WL83CaptureTimer *s = opaque;

    s->control = 0;
    s->count = 0;
    s->captured = 0;
    s->clock_hz = 0;
    s->epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    wl83_capture_pending(s, false);
}

qemu_irq wl83_timer5_init(CPUState *cpu0, CPUState *cpu1)
{
    WL83CaptureTimer *s = g_new0(WL83CaptureTimer, 1);

    s->cores[0] = PI32V2_CPU(cpu0)->irq_opaque;
    s->cores[1] = cpu1 ? PI32V2_CPU(cpu1)->irq_opaque : NULL;
    memory_region_init_io(&s->iomem, NULL, &wl83_capture_ops, s,
                          "wl83-timer5", 0x14);
    memory_region_add_subregion(get_system_memory(), WL83_TIMER5_BASE, &s->iomem);
    qemu_register_reset(wl83_capture_reset, s);
    return qemu_allocate_irq(wl83_capture_edge, s, 0);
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

static uint64_t wl83_l1p_control_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Core *s = opaque;

    /* DcuWaitIdle tests bit 31. This model has no pending cache work. */
    return s->l1p_control | WL83_L1P_IDLE;
}

static MemTxResult wl83_l1p_control_write(void *opaque, hwaddr addr,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    WL83Core *s = opaque;

    /* DcuEnable, DcuDisable and DcuSetWayNum update these fields. */
    if (value & ~(WL83_L1P_ENABLE | WL83_L1P_WAY_MASK | WL83_L1P_IDLE)) {
        return MEMTX_ERROR;
    }
    s->l1p_control = value & (WL83_L1P_ENABLE | WL83_L1P_WAY_MASK);
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_l1p_control_ops = {
    .read = wl83_l1p_control_read,
    .write_with_attrs = wl83_l1p_control_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_cache_tag_read(void *opaque, hwaddr addr, unsigned size)
{
    /* Coherent direct boot has no modeled guest cache lines. */
    return 0;
}

static MemTxResult wl83_cache_tag_write(void *opaque, hwaddr addr,
                                       uint64_t value, unsigned size,
                                       MemTxAttrs attrs)
{
    WL83Core *s = opaque;

    /* DcuInitial clears the first word of each tag with L1P disabled. */
    if ((s->l1p_control & WL83_L1P_ENABLE) || (addr & 7) || value) {
        return MEMTX_ERROR;
    }
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_cache_tag_ops = {
    .read = wl83_cache_tag_read,
    .write_with_attrs = wl83_cache_tag_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static bool wl83_l1p_line_accepts(void *opaque, hwaddr addr, unsigned size,
                                  bool is_write, MemTxAttrs attrs)
{
    return is_write &&
           (addr == 0 ||
            addr == WL83_L1P_FLUSH_INVALIDATE_LINE - WL83_L1P_FLUSH_LINE ||
            addr == WL83_L1P_INVALIDATE_LINE - WL83_L1P_FLUSH_LINE);
}

static void wl83_l1p_line_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    /* CPU and DMA already share coherent memory in the direct-boot model. */
    trace_wl83_l1p_line_command(WL83_L1P_FLUSH_LINE + addr, value);
}

static const MemoryRegionOps wl83_l1p_line_ops = {
    .write = wl83_l1p_line_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
        .accepts = wl83_l1p_line_accepts,
    },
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
    s->timer4_pending = false;
    s->uart_pending = 0;
    s->spi1_pending = false;
    s->spi2_pending = false;
    s->can_pending = false;
    s->saradc_pending = false;
    s->gpcnt_pending = false;
    s->pmu_soft_pending = false;
    s->ledc_pending = false;
    s->dcp_pending = false;
    s->dma2d_pending = false;
    s->gpu_pending = false;
    s->wake_irq = 0;
    bitmap_zero(s->preview_pending, 128);
    memset(s->icfg, 0, sizeof(s->icfg));
    s->soft_pending = 0;
    s->l1p_control = 0;
    for (size_t i = 0; i < ARRAY_SIZE(s->icache); i++) {
        s->icache[i].control = 0;
        s->icache[i].emu_msg = 0;
        memset(s->icache[i].region, 0, sizeof(s->icache[i].region));
    }
    wl83_irq_update(s);
}

void wl83_core_init(CPUState *cpu)
{
    static const WL83PeriodicTimerClock timer1_clocks[] = {
        { WL83_TIMER1_STD12M_MODE, WL83_TIMER1_HZ },
    };
    static const WL83PeriodicTimerClock timer4_clocks[] = {
        { WL83_TIMER4_LSB_MODE, WL83_TIMER4_LSB_HZ },
        { WL83_TIMER4_OSC_MODE, WL83_TIMER4_OSC_HZ },
    };
    WL83Core *s = g_new0(WL83Core, 1);
    PI32V2CPU *pi32 = PI32V2_CPU(cpu);
    hwaddr offset = cpu->cpu_index * WL83_CORE_STRIDE;

    s->cpu = cpu;
    if (!offset) {
        wl83_debug_init();
        wl83_timer0_init();
        /* The SDK demos register both peripheral timer IRQs on core 0. */
        wl83_periodic_timer_init(s, &s->timer1_pending, WL83_TIMER1_BASE,
                                 "wl83-timer1", timer1_clocks,
                                 ARRAY_SIZE(timer1_clocks));
        wl83_periodic_timer_init(s, &s->timer4_pending, WL83_TIMER4_BASE,
                                 "wl83-timer4", timer4_clocks,
                                 ARRAY_SIZE(timer4_clocks));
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
        memory_region_init_io(&s->l1p_con_iomem, NULL, &wl83_l1p_control_ops, s,
                              "wl83-l1p.con", 4);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_CON,
                                    &s->l1p_con_iomem);
        memory_region_init_io(&s->l1p_tags, NULL, &wl83_cache_tag_ops, s,
                              "wl83-l1p.tags", WL83_L1P_TAG_SCAN_SIZE);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_TAG_BASE,
                                    &s->l1p_tags);
        memory_region_init_io(&s->l1p_aux_tags, NULL, &wl83_cache_tag_ops, s,
                              "wl83-l1p.aux-tags", WL83_L1P_AUX_TAG_SIZE);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_AUX_TAG_BASE,
                                    &s->l1p_aux_tags);
        memory_region_init_io(&s->l1p_line_commands, NULL, &wl83_l1p_line_ops,
                              s, "wl83-l1p.line-commands",
                              WL83_L1P_INVALIDATE_LINE - WL83_L1P_FLUSH_LINE + 4);
        memory_region_add_subregion(get_system_memory(), WL83_L1P_FLUSH_LINE,
                                    &s->l1p_line_commands);
    }
    qemu_register_reset(wl83_core_reset, s);
}
