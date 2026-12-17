/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "chardev/char-fe.h"
#include "qapi/error.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-spi2.h"

enum {
    SPI2_BASE = 0x00fc2800,
    SPI2_CON = 0,
    SPI2_BAUD = 4,
    SPI2_ADR = 12,
    SPI2_CNT = 16,
    SPI2_CON1 = 20,
    SPI2_ENABLE = BIT(0),
    SPI2_SLAVE = BIT(1),
    SPI2_ALT = BIT(2),
    SPI2_STANDARD = BIT(3),
    SPI2_DUAL = BIT(10),
    SPI2_QUAD = BIT(11),
    SPI2_WIDTH = SPI2_ALT | SPI2_STANDARD | SPI2_DUAL | SPI2_QUAD,
    SPI2_RX = BIT(12),
    SPI2_IRQ_ENABLE = BIT(13),
    SPI2_ACK = BIT(14),
    SPI2_DONE = BIT(15),
    SPI2_FIFO_ACK = BIT(17) | BIT(20),
    SPI2_FIFO_PENDING = BIT(18) | BIT(21),
};

typedef struct WL83SPI2 {
    MemoryRegion iomem;
    CharFrontend peer;
    CPUState *cpu;
    uint32_t con;
    uint32_t baud;
    uint32_t adr;
    uint32_t cursor;
    uint32_t remaining;
} WL83SPI2;

static const MemTxAttrs spi2_dma_attrs = { .memory = true };

static void wl83_spi2_update_irq(WL83SPI2 *s)
{
    const uint32_t mask = SPI2_IRQ_ENABLE | SPI2_DONE;

    wl83_core_set_spi2_irq(s->cpu, (s->con & mask) == mask);
}

static bool wl83_spi2_receiving(WL83SPI2 *s)
{
    const uint32_t mode = SPI2_ENABLE | SPI2_SLAVE | SPI2_RX;
    const uint32_t unsupported = SPI2_WIDTH & ~SPI2_STANDARD;

    return (s->con & (mode | unsupported)) == mode;
}

static bool wl83_spi2_transmitting(WL83SPI2 *s)
{
    const uint32_t mask = SPI2_ENABLE | SPI2_SLAVE | SPI2_RX | SPI2_WIDTH;
    uint32_t mode = s->con & mask;

    return mode == (SPI2_ENABLE | SPI2_STANDARD) ||
           mode == (SPI2_ENABLE | SPI2_DUAL);
}

static MemTxResult wl83_spi2_transmit(WL83SPI2 *s, uint32_t count)
{
    uint8_t buf[4096];
    dma_addr_t addr = s->adr;

    while (count) {
        unsigned chunk = MIN(count, sizeof(buf));
        MemTxResult result = dma_memory_read(&address_space_memory, addr, buf,
                                             chunk, spi2_dma_attrs);

        if (result != MEMTX_OK ||
            qemu_chr_fe_write_all(&s->peer, buf, chunk) != chunk) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-spi2: TX DMA failed at 0x%" PRIx64 "\n", addr);
            return MEMTX_ERROR;
        }
        addr += chunk;
        count -= chunk;
    }
    s->con |= SPI2_DONE;
    wl83_spi2_update_irq(s);
    return MEMTX_OK;
}

static int wl83_spi2_can_receive(void *opaque)
{
    WL83SPI2 *s = opaque;

    return wl83_spi2_receiving(s) ? MIN(s->remaining, INT_MAX) : 0;
}

static void wl83_spi2_receive(void *opaque, const uint8_t *buf, int size)
{
    WL83SPI2 *s = opaque;
    MemTxResult result;

    assert(size <= wl83_spi2_can_receive(s));
    result = dma_memory_write(&address_space_memory, s->cursor, buf, size,
                              spi2_dma_attrs);
    if (result != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-spi2: RX DMA failed at 0x%x\n", s->cursor);
        s->remaining = 0;
        return;
    }
    s->cursor += size;
    s->remaining -= size;
    if (!s->remaining) {
        s->con |= SPI2_DONE;
        wl83_spi2_update_irq(s);
    }
}

static uint64_t wl83_spi2_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83SPI2 *s = opaque;

    switch (addr) {
    case SPI2_CON:
        return s->con;
    case SPI2_BAUD:
        return s->baud;
    case SPI2_CNT:
        return s->remaining;
    case SPI2_CON1:
        return 0;
    default:
        g_assert_not_reached();
    }
}

static MemTxResult wl83_spi2_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83SPI2 *s = opaque;

    switch (addr) {
    case SPI2_CON:
        s->con = (value & ~(SPI2_DONE | SPI2_ACK | SPI2_FIFO_ACK |
                            SPI2_FIFO_PENDING)) |
                 ((value & SPI2_ACK) ? 0 : s->con & SPI2_DONE);
        wl83_spi2_update_irq(s);
        if (!wl83_spi2_receiving(s)) {
            s->remaining = 0;
        }
        break;
    case SPI2_BAUD:
        s->baud = value;
        break;
    case SPI2_ADR:
        s->adr = value;
        break;
    case SPI2_CNT: {
        bool tx = wl83_spi2_transmitting(s);
        DMADirection dir = tx ? DMA_DIRECTION_TO_DEVICE
                              : DMA_DIRECTION_FROM_DEVICE;

        if (value &&
            ((!tx && !wl83_spi2_receiving(s)) ||
             s->adr + value > (1ULL << 32) ||
             !dma_memory_valid(&address_space_memory, s->adr, value, dir,
                               spi2_dma_attrs))) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-spi2: unsupported DMA 0x%x + 0x%" PRIx64
                          " (CON 0x%x)\n", s->adr, value, s->con);
            return MEMTX_ERROR;
        }
        if (tx && value) {
            return wl83_spi2_transmit(s, value);
        }
        s->cursor = s->adr;
        s->remaining = value;
        qemu_chr_fe_accept_input(&s->peer);
        break;
    }
    default:
        g_assert_not_reached();
    }
    return MEMTX_OK;
}

static bool wl83_spi2_accepts(void *opaque, hwaddr addr, unsigned size,
                              bool is_write, MemTxAttrs attrs)
{
    return addr == SPI2_CON || addr == SPI2_BAUD || addr == SPI2_CNT ||
           (is_write ? addr == SPI2_ADR : addr == SPI2_CON1);
}

static const MemoryRegionOps wl83_spi2_ops = {
    .read = wl83_spi2_read,
    .write_with_attrs = wl83_spi2_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
        .accepts = wl83_spi2_accepts,
    },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_spi2_reset(void *opaque)
{
    WL83SPI2 *s = opaque;

    s->con = 0;
    s->baud = 0;
    s->adr = 0;
    s->cursor = 0;
    s->remaining = 0;
    wl83_spi2_update_irq(s);
}

void wl83_spi2_init(CPUState *cpu, Chardev *peer)
{
    WL83SPI2 *s = g_new0(WL83SPI2, 1);

    s->cpu = cpu;
    qemu_chr_fe_init(&s->peer, peer, &error_fatal);
    qemu_chr_fe_set_handlers(&s->peer, wl83_spi2_can_receive,
                             wl83_spi2_receive, NULL, NULL, s, NULL, true);
    memory_region_init_io(&s->iomem, NULL, &wl83_spi2_ops, s, "wl83-spi2",
                          SPI2_CON1 + 4);
    memory_region_add_subregion(get_system_memory(), SPI2_BASE, &s->iomem);
    qemu_register_reset(wl83_spi2_reset, s);
}
