/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/crc-ccitt.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/reset.h"
#include "trace/trace-hw_pi32v2.h"
#include "wl83-core.h"
#include "wl83-ledc.h"

enum {
    LEDC_BASE = 0x00fc3900,
    LEDC_CLK = 0,
    LEDC_FIRST_CHANNEL = 4,
    LEDC_STRIDE = 0x20,
    LEDC_CHANNELS = 3,
    LEDC_CON = 0,
    LEDC_FD = 4,
    LEDC_LP = 8,
    LEDC_TIX = 12,
    LEDC_RSTX = 16,
    LEDC_ADR = 20,
    LEDC_START = BIT(0),
    LEDC_IRQ_ENABLE = BIT(5),
    LEDC_ACK = BIT(6),
    LEDC_PENDING = BIT(7),
    LEDC_CON_CONFIG = 0x00ff003e,
    LEDC_CLK_SELECT_MASK = 3,
    LEDC_CLK_SOURCE = 2,
    LEDC_SOURCE_HZ = 48000000,
};

typedef struct WL83LEDC WL83LEDC;

typedef struct WL83LEDCChannel {
    WL83LEDC *owner;
    QEMUTimer *timer;
    unsigned index;
    uint32_t con, fd, lp, tix, rstx, adr;
    bool pending;
} WL83LEDCChannel;

struct WL83LEDC {
    MemoryRegion iomem;
    CPUState *cpu;
    hwaddr ram_base, ram_size;
    uint32_t clock;
    WL83LEDCChannel channels[LEDC_CHANNELS];
};

static void wl83_ledc_update_irq(WL83LEDC *s)
{
    bool irq = false;

    for (unsigned i = 0; i < LEDC_CHANNELS; i++) {
        const WL83LEDCChannel *chan = &s->channels[i];

        irq |= chan->pending && (chan->con & LEDC_IRQ_ENABLE);
    }
    wl83_core_set_ledc_irq(s->cpu, irq);
}

static void wl83_ledc_complete(void *opaque)
{
    WL83LEDCChannel *chan = opaque;

    chan->pending = true;
    trace_wl83_ledc_frame_complete(chan->index);
    wl83_ledc_update_irq(chan->owner);
}

static MemTxResult wl83_ledc_start(WL83LEDCChannel *chan, uint32_t control)
{
    const MemTxAttrs attrs = { .memory = true };
    WL83LEDC *s = chan->owner;
    uint32_t bytes = chan->fd / 8;
    unsigned zero_ticks = extract32(chan->tix, 0, 8) +
                          extract32(chan->tix, 8, 8);
    unsigned one_ticks = extract32(chan->tix, 16, 8) +
                         extract32(chan->tix, 24, 8);
    unsigned divider = extract32(control, 16, 8) + 1;
    uint32_t ones = 0;
    uint64_t ticks, ns;
    g_autofree uint8_t *data = NULL;

    if (s->clock != LEDC_CLK_SOURCE || chan->lp || chan->pending ||
        (chan->rstx & 0xff) ||
        !zero_ticks || !one_ticks || !bytes || (chan->fd % 8)) {
        qemu_log_mask(LOG_UNIMP, "wl83-ledc: unsupported frame configuration\n");
        return MEMTX_ERROR;
    }
    if (chan->adr < s->ram_base || bytes > s->ram_size ||
        (hwaddr)chan->adr - s->ram_base > s->ram_size - bytes) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-ledc: invalid DMA range %#x + %#x\n",
                      chan->adr, bytes);
        return MEMTX_ERROR;
    }
    data = g_malloc(bytes);
    if (dma_memory_read(&address_space_memory, chan->adr, data, bytes, attrs)
        != MEMTX_OK) {
        return MEMTX_ERROR;
    }
    for (uint32_t i = 0; i < bytes; i++) {
        ones += ctpop8(data[i]);
    }
    /*
     * The SDK's time-base enum and t_div table imply a 48 MHz parent.
     * Bit order and output inversion do not change the frame duration.
     */
    ticks = (uint64_t)ones * one_ticks +
            (uint64_t)(chan->fd - ones) * zero_ticks + (chan->rstx >> 8);
    ns = muldiv64(ticks * divider, NANOSECONDS_PER_SECOND, LEDC_SOURCE_HZ);
    timer_mod_ns(chan->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
    trace_wl83_ledc_frame_start(chan->index, chan->adr, chan->fd,
                              crc_ccitt_false(0, data, bytes), ns);
    return MEMTX_OK;
}

static MemTxResult wl83_ledc_read(void *opaque, hwaddr addr, uint64_t *value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83LEDC *s = opaque;
    WL83LEDCChannel *chan;

    if (addr == LEDC_CLK) {
        *value = s->clock;
        return MEMTX_OK;
    }
    addr -= LEDC_FIRST_CHANNEL;
    chan = &s->channels[addr / LEDC_STRIDE];

    switch (addr % LEDC_STRIDE) {
    case LEDC_CON:
        *value = chan->con |
                 (timer_pending(chan->timer) ? LEDC_START : 0) |
                 (chan->pending ? LEDC_PENDING : 0);
        return MEMTX_OK;
    case LEDC_FD:
        *value = chan->fd;
        return MEMTX_OK;
    case LEDC_LP:
        *value = chan->lp;
        return MEMTX_OK;
    case LEDC_TIX:
        *value = chan->tix;
        return MEMTX_OK;
    case LEDC_RSTX:
        *value = chan->rstx;
        return MEMTX_OK;
    default:
        return MEMTX_ERROR;
    }
}

static MemTxResult wl83_ledc_write_control(WL83LEDCChannel *chan,
                                          uint32_t value)
{
    bool started = value & LEDC_START;
    bool ack = value & LEDC_ACK;
    bool active = timer_pending(chan->timer);

    if (value & ~(LEDC_CON_CONFIG | LEDC_START | LEDC_ACK | LEDC_PENDING)) {
        return MEMTX_ERROR;
    }
    if (started && !active && !ack &&
        wl83_ledc_start(chan, value) != MEMTX_OK) {
        return MEMTX_ERROR;
    }
    if (!started && active) {
        timer_del(chan->timer);
    }
    if (ack && chan->pending) {
        chan->pending = false;
        trace_wl83_ledc_frame_ack(chan->index);
    }
    chan->con = value & LEDC_CON_CONFIG;
    wl83_ledc_update_irq(chan->owner);
    return MEMTX_OK;
}

static MemTxResult wl83_ledc_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83LEDC *s = opaque;
    WL83LEDCChannel *chan;

    if (addr == LEDC_CLK) {
        if ((value & ~LEDC_CLK_SELECT_MASK) ||
            (value != 0 && value != LEDC_CLK_SOURCE)) {
            return MEMTX_ERROR;
        }
        s->clock = value;
        if (!value) {
            for (unsigned i = 0; i < LEDC_CHANNELS; i++) {
                timer_del(s->channels[i].timer);
            }
        }
        return MEMTX_OK;
    }
    addr -= LEDC_FIRST_CHANNEL;
    chan = &s->channels[addr / LEDC_STRIDE];

    switch (addr % LEDC_STRIDE) {
    case LEDC_CON:
        return wl83_ledc_write_control(chan, value);
    case LEDC_FD:
        chan->fd = value;
        return MEMTX_OK;
    case LEDC_LP:
        chan->lp = value;
        return MEMTX_OK;
    case LEDC_TIX:
        chan->tix = value;
        return MEMTX_OK;
    case LEDC_RSTX:
        chan->rstx = value;
        return MEMTX_OK;
    case LEDC_ADR:
        chan->adr = value;
        return MEMTX_OK;
    default:
        return MEMTX_ERROR;
    }
}

static const MemoryRegionOps wl83_ledc_ops = {
    .read_with_attrs = wl83_ledc_read,
    .write_with_attrs = wl83_ledc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_ledc_reset(void *opaque)
{
    WL83LEDC *s = opaque;

    s->clock = 0;
    for (unsigned i = 0; i < LEDC_CHANNELS; i++) {
        WL83LEDCChannel *chan = &s->channels[i];

        timer_del(chan->timer);
        chan->con = chan->fd = chan->lp = chan->tix = chan->rstx = chan->adr = 0;
        chan->pending = false;
    }
    wl83_ledc_update_irq(s);
}

void wl83_ledc_init(CPUState *cpu, hwaddr ram_base, hwaddr ram_size)
{
    WL83LEDC *s = g_new0(WL83LEDC, 1);

    s->cpu = cpu;
    s->ram_base = ram_base;
    s->ram_size = ram_size;
    for (unsigned i = 0; i < LEDC_CHANNELS; i++) {
        WL83LEDCChannel *chan = &s->channels[i];

        chan->owner = s;
        chan->index = i;
        chan->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, wl83_ledc_complete, chan);
    }
    memory_region_init_io(&s->iomem, NULL, &wl83_ledc_ops, s, "wl83-ledc",
                          LEDC_FIRST_CHANNEL + LEDC_STRIDE * LEDC_CHANNELS);
    memory_region_add_subregion(get_system_memory(), LEDC_BASE, &s->iomem);
    qemu_register_reset(wl83_ledc_reset, s);
}
