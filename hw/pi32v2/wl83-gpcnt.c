/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-gpcnt.h"

#define GPCNT_BASE          0x00fc3600
#define GPCNT_CON           0
#define GPCNT_NUM           4
#define GPCNT_START         BIT(0)
#define GPCNT_CONFIG        (MAKE_64BIT_MASK(1, 5) | MAKE_64BIT_MASK(8, 5) | \
                             MAKE_64BIT_MASK(16, 4))
#define GPCNT_ACK           BIT(30)
#define GPCNT_PENDING       BIT(31)
#define GPCNT_CAPTURE_MUX   19
#define GPCNT_PLL96         15
#define GPCNT_PLL96_HZ      96000000

typedef struct WL83GPCNT {
    MemoryRegion iomem;
    CPUState *cpu;
    QEMUTimer *window;
    uint32_t con, num, edges;
    bool pending;
} WL83GPCNT;

static void gpcnt_finish(void *opaque)
{
    WL83GPCNT *s = opaque;

    s->num = s->edges;
    s->pending = true;
    wl83_core_set_gpcnt_irq(s->cpu, true);
}

static void gpcnt_edge(void *opaque, int n, int level)
{
    WL83GPCNT *s = opaque;

    if (level && timer_pending(s->window) &&
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) < timer_expire_time_ns(s->window)) {
        s->edges++;
    }
}

static uint64_t gpcnt_read(void *opaque, hwaddr offset, unsigned size)
{
    WL83GPCNT *s = opaque;

    return offset == GPCNT_CON ?
           s->con | (s->pending ? GPCNT_PENDING : 0) : s->num;
}

static MemTxResult gpcnt_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    WL83GPCNT *s = opaque;
    uint32_t con = value;
    bool start = (con & GPCNT_START) && !(s->con & GPCNT_START);

    if (con & ~(GPCNT_CONFIG | GPCNT_START | GPCNT_ACK | GPCNT_PENDING)) {
        qemu_log_mask(LOG_UNIMP, "wl83-gpcnt: unsupported CON bits 0x%08x\n",
                      con);
        return MEMTX_ERROR;
    }
    if (timer_pending(s->window) && (con & GPCNT_START) &&
        ((con ^ s->con) & GPCNT_CONFIG)) {
        qemu_log_mask(LOG_UNIMP, "wl83-gpcnt: changing an active window\n");
        return MEMTX_ERROR;
    }
    if (start && (extract32(con, 8, 5) != GPCNT_PLL96 ||
                  extract32(con, 1, 5) != GPCNT_CAPTURE_MUX)) {
        qemu_log_mask(LOG_UNIMP, "wl83-gpcnt: unsupported clocks 0x%08x\n", con);
        return MEMTX_ERROR;
    }

    if (con & GPCNT_ACK) {
        s->pending = false;
        wl83_core_set_gpcnt_irq(s->cpu, false);
    }
    s->con = con & (GPCNT_CONFIG | GPCNT_START);
    if (!(con & GPCNT_START)) {
        timer_del(s->window);
    } else if (start) {
        /* The SDK defines a window of 32 * 2^cycle reference clock cycles. */
        uint64_t cycles = 32U << extract32(con, 16, 4);
        uint64_t ns = DIV_ROUND_UP(cycles * NANOSECONDS_PER_SECOND,
                                   GPCNT_PLL96_HZ);

        s->edges = 0;
        timer_mod(s->window, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
    }
    return MEMTX_OK;
}

static bool gpcnt_accepts(void *opaque, hwaddr offset, unsigned size,
                          bool write, MemTxAttrs attrs)
{
    return offset == GPCNT_CON || (offset == GPCNT_NUM && !write);
}

static const MemoryRegionOps gpcnt_ops = {
    .read = gpcnt_read,
    .write_with_attrs = gpcnt_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4,
               .accepts = gpcnt_accepts },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void gpcnt_reset(void *opaque)
{
    WL83GPCNT *s = opaque;

    timer_del(s->window);
    s->con = 0;
    s->num = 0;
    s->edges = 0;
    s->pending = false;
    wl83_core_set_gpcnt_irq(s->cpu, false);
}

qemu_irq wl83_gpcnt_init(CPUState *cpu)
{
    WL83GPCNT *s = g_new0(WL83GPCNT, 1);

    s->cpu = cpu;
    s->window = timer_new_ns(QEMU_CLOCK_VIRTUAL, gpcnt_finish, s);
    memory_region_init_io(&s->iomem, NULL, &gpcnt_ops, s, "wl83-gpcnt", 8);
    memory_region_add_subregion(get_system_memory(), GPCNT_BASE, &s->iomem);
    qemu_register_reset(gpcnt_reset, s);
    return qemu_allocate_irq(gpcnt_edge, s, 0);
}
