/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/fifo8.h"
#include "qemu/log.h"
#include "chardev/char-fe.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "hw/ssi/ssi.h"
#include "system/address-spaces.h"
#include "system/block-backend-io.h"
#include "system/blockdev.h"
#include "system/dma.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-spi1.h"

enum {
    SPI1_BASE = 0x00fc2700,
    SPI1_CON = 0,
    SPI1_BAUD = 4,
    SPI1_BUF = 8,
    SPI1_ADR = 12,
    SPI1_CNT = 16,
    SPI1_CON1 = 20,
    SPI1_ENABLE = BIT(0),
    SPI1_SLAVE = BIT(1),
    SPI1_RX = BIT(12),
    SPI1_IRQ_ENABLE = BIT(13),
    SPI1_ACK = BIT(14),
    SPI1_DONE = BIT(15),
    SPI1_FIFO_ACK = BIT(17) | BIT(20),
    SPI1_FIFO_PENDING = BIT(18) | BIT(21),
    SPI1_PEER_RX_CAPACITY = 4096,
};

#define TYPE_WL83_SPI1 "wl83-spi1"
OBJECT_DECLARE_SIMPLE_TYPE(WL83SPI1, WL83_SPI1)

struct WL83SPI1 {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    SSIBus *bus;
    CharFrontend peer;
    Fifo8 peer_rx;
    CPUState *cpu;
    qemu_irq flash_cs;
    hwaddr ram_base;
    hwaddr ram_size;
    hwaddr sdram_base;
    hwaddr sdram_size;
    bool selected;
    bool peer_no_cs;
    uint32_t con;
    uint32_t baud;
    uint32_t adr;
    uint8_t buf;
};

static void wl83_spi1_cs(void *opaque, int n, int level)
{
    WL83SPI1 *s = opaque;

    s->selected = s->peer_no_cs || !level;
    qemu_set_irq(s->flash_cs, level);
}

static int wl83_spi1_peer_can_receive(void *opaque)
{
    WL83SPI1 *s = opaque;

    return fifo8_num_free(&s->peer_rx);
}

static void wl83_spi1_peer_receive(void *opaque, const uint8_t *buf, int size)
{
    WL83SPI1 *s = opaque;

    fifo8_push_all(&s->peer_rx, buf, size);
}

static MemTxResult wl83_spi1_peer_transfer(WL83SPI1 *s, uint8_t *buf,
                                          unsigned count, bool receive)
{
    if (receive) {
        if (fifo8_num_used(&s->peer_rx) < count) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-spi1: peer RX requires %u buffered bytes\n",
                          count);
            return MEMTX_ERROR;
        }
        fifo8_peek_buf(&s->peer_rx, buf, count);
    } else if (qemu_chr_fe_write_all(&s->peer, buf, count) != count) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-spi1: peer TX incomplete\n");
        return MEMTX_ERROR;
    }
    return MEMTX_OK;
}

static void wl83_spi1_peer_consume(WL83SPI1 *s, unsigned count)
{
    fifo8_drop(&s->peer_rx, count);
    qemu_chr_fe_accept_input(&s->peer);
}

static void wl83_spi1_update_irq(WL83SPI1 *s)
{
    const uint32_t irq = SPI1_IRQ_ENABLE | SPI1_DONE;

    wl83_core_set_spi1_irq(s->cpu, (s->con & irq) == irq);
}

static uint64_t wl83_spi1_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83SPI1 *s = opaque;

    switch (addr) {
    case SPI1_CON:
        return s->con;
    case SPI1_BAUD:
        return s->baud;
    case SPI1_BUF:
        return s->buf;
    default:
        /* DMA completes synchronously. No count remains and CON1 is idle. */
        return 0;
    }
}

static bool wl83_spi1_dma_in_range(hwaddr base, hwaddr size,
                                  hwaddr address, uint32_t count)
{
    return address >= base && count <= size && address - base <= size - count;
}

static MemTxResult wl83_spi1_dma(WL83SPI1 *s, uint32_t count)
{
    const MemTxAttrs attrs = { .memory = true };
    bool receive = s->con & SPI1_RX;
    bool has_peer = qemu_chr_fe_backend_connected(&s->peer);
    g_autofree uint8_t *buffer = NULL;
    MemTxResult result;

    /* The SDK single-wire LCD sender uses its CPU address for frame DMA. */
    if (!count ||
        (!wl83_spi1_dma_in_range(s->ram_base, s->ram_size, s->adr, count) &&
         !(has_peer && !receive &&
           wl83_spi1_dma_in_range(s->sdram_base, s->sdram_size, s->adr, count)))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-spi1: invalid DMA range 0x%x + 0x%x\n",
                      s->adr, count);
        return MEMTX_ERROR;
    }

    buffer = g_malloc(count);
    if (!receive) {
        result = dma_memory_read(&address_space_memory, s->adr, buffer,
                                 count, attrs);
        if (result != MEMTX_OK) {
            return result;
        }
    }
    if (has_peer) {
        result = wl83_spi1_peer_transfer(s, buffer, count, receive);
        if (result != MEMTX_OK) {
            return result;
        }
    } else {
        for (uint32_t i = 0; i < count; i++) {
            uint8_t byte = ssi_transfer(s->bus, receive ? 0xff : buffer[i]);

            if (receive) {
                buffer[i] = byte;
            }
        }
    }
    if (!receive) {
        return MEMTX_OK;
    }
    result = dma_memory_write(&address_space_memory, s->adr, buffer, count,
                              attrs);
    if (result == MEMTX_OK && has_peer) {
        wl83_spi1_peer_consume(s, count);
    }
    return result;
}

static MemTxResult wl83_spi1_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83SPI1 *s = opaque;
    bool has_peer = qemu_chr_fe_backend_connected(&s->peer);
    MemTxResult result;

    switch (addr) {
    case SPI1_CON:
        s->con = (value & ~(SPI1_DONE | SPI1_ACK | SPI1_FIFO_ACK |
                            SPI1_FIFO_PENDING)) |
                 ((value & SPI1_ACK) ? 0 : s->con & SPI1_DONE);
        wl83_spi1_update_irq(s);
        return MEMTX_OK;
    case SPI1_BAUD:
        s->baud = value;
        return MEMTX_OK;
    case SPI1_ADR:
        s->adr = value;
        return MEMTX_OK;
    }

    /* The SDK sets BUF bit 7 with SPI disabled to configure MOSI idle. */
    if (has_peer && addr == SPI1_BUF && !(s->con & SPI1_ENABLE)) {
        s->buf = value;
        return MEMTX_OK;
    }
    if (!s->selected || (s->con & (SPI1_ENABLE | SPI1_SLAVE)) != SPI1_ENABLE) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-spi1: transfer requires an enabled and selected master\n");
        return MEMTX_ERROR;
    }
    if (addr == SPI1_BUF) {
        if (has_peer) {
            bool receive = s->con & SPI1_RX;
            uint8_t byte = value;

            result = wl83_spi1_peer_transfer(s, &byte, 1, receive);
            if (result != MEMTX_OK) {
                return result;
            }
            s->buf = byte;
            if (receive) {
                wl83_spi1_peer_consume(s, 1);
            }
        } else {
            s->buf = ssi_transfer(s->bus, value & 0xff);
        }
    } else {
        result = wl83_spi1_dma(s, value);
        if (result != MEMTX_OK) {
            return result;
        }
    }
    s->con |= SPI1_DONE;
    wl83_spi1_update_irq(s);
    return MEMTX_OK;
}

static bool wl83_spi1_accepts(void *opaque, hwaddr addr, unsigned size,
                              bool is_write, MemTxAttrs attrs)
{
    return is_write ? addr != SPI1_CON1 : addr != SPI1_ADR;
}

static const MemoryRegionOps wl83_spi1_ops = {
    .read = wl83_spi1_read,
    .write_with_attrs = wl83_spi1_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
        .accepts = wl83_spi1_accepts,
    },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_spi1_reset(void *opaque)
{
    WL83SPI1 *s = opaque;

    s->con = 0;
    s->baud = 0;
    s->adr = 0;
    s->buf = 0;
    if (qemu_chr_fe_backend_connected(&s->peer)) {
        fifo8_reset(&s->peer_rx);
        qemu_chr_fe_accept_input(&s->peer);
    }
    wl83_spi1_cs(s, 0, 1);
    wl83_spi1_update_irq(s);
}

qemu_irq wl83_spi1_init(CPUState *cpu, hwaddr ram_base, hwaddr ram_size,
                        hwaddr sdram_base, hwaddr sdram_size,
                        Chardev *peer, bool peer_no_cs)
{
    DeviceState *dev = qdev_new(TYPE_WL83_SPI1);
    WL83SPI1 *s = WL83_SPI1(dev);

    s->cpu = cpu;
    s->ram_base = ram_base;
    s->ram_size = ram_size;
    s->sdram_base = sdram_base;
    s->sdram_size = sdram_size;
    s->peer_no_cs = peer_no_cs;
    qdev_init_gpio_in_named(dev, wl83_spi1_cs, SSI_GPIO_CS, 1);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    if (peer) {
        fifo8_create(&s->peer_rx, SPI1_PEER_RX_CAPACITY);
        qemu_chr_fe_init(&s->peer, peer, &error_fatal);
        qemu_chr_fe_set_handlers(&s->peer, wl83_spi1_peer_can_receive,
                                 wl83_spi1_peer_receive, NULL, NULL, s,
                                 NULL, true);
    } else {
        DriveInfo *drive = drive_get(IF_MTD, 0, 1);
        DeviceState *flash = qdev_new("w25q64");

        s->bus = ssi_create_bus(dev, "wl83-spi1");
        if (drive) {
            qdev_prop_set_drive_err(flash, "drive", blk_by_legacy_dinfo(drive),
                                    &error_fatal);
        }
        ssi_realize_and_unref(flash, s->bus, &error_fatal);
        s->flash_cs = qdev_get_gpio_in_named(flash, SSI_GPIO_CS, 0);
    }
    memory_region_init_io(&s->iomem, OBJECT(dev), &wl83_spi1_ops, s,
                          "wl83-spi1", SPI1_CON1 + 4);
    memory_region_add_subregion(get_system_memory(), SPI1_BASE, &s->iomem);
    qemu_register_reset(wl83_spi1_reset, s);
    return qdev_get_gpio_in_named(dev, SSI_GPIO_CS, 0);
}

static void wl83_spi1_finalize(Object *obj)
{
    WL83SPI1 *s = WL83_SPI1(obj);

    if (qemu_chr_fe_backend_connected(&s->peer)) {
        qemu_chr_fe_deinit(&s->peer, false);
        fifo8_destroy(&s->peer_rx);
    }
}

static const TypeInfo wl83_spi1_info = {
    .name = TYPE_WL83_SPI1,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(WL83SPI1),
    .instance_finalize = wl83_spi1_finalize,
};

static void wl83_spi1_register_types(void)
{
    type_register_static(&wl83_spi1_info);
}

type_init(wl83_spi1_register_types)
