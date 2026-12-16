/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/sysbus.h"
#include "hw/ssi/ssi.h"
#include "system/address-spaces.h"
#include "system/block-backend-io.h"
#include "system/blockdev.h"
#include "system/dma.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-nor.h"
#include "wl83-spitz.h"

enum {
    SPITZ_BASE = 0x00fe0280,
    SPITZ_CON = 0,
    SPITZ_BUF = 8,
    SPITZ_ADR = 12,
    SPITZ_COUNT = 16,
    SPITZ_CON1 = 20,
    SPITZ_ENCCON = 24,
    SPITZ_RX = BIT(12),
    SPITZ_ACK = BIT(14),
    SPITZ_DONE = BIT(15),
};

#define TYPE_WL83_SPITZ "wl83-spitz"
OBJECT_DECLARE_SIMPLE_TYPE(WL83SPITZ, WL83_SPITZ)

struct WL83SPITZ {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    SSIBus *bus;
    uint32_t regs[(SPITZ_ENCCON + 4) / 4];
};

static uint64_t wl83_spitz_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83SPITZ *s = opaque;

    return s->regs[addr / 4];
}

static MemTxResult wl83_spitz_dma(WL83SPITZ *s, uint32_t count)
{
    const MemTxAttrs attrs = { .memory = true };
    uint32_t address = s->regs[SPITZ_ADR / 4];
    bool receive = s->regs[SPITZ_CON / 4] & SPITZ_RX;
    g_autofree uint8_t *buffer = NULL;
    MemTxResult result;

    if (count > MiB || (uint64_t)address + count > (1ULL << 32)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-spitz: invalid DMA range %#x + %#x\n", address, count);
        return MEMTX_ERROR;
    }
    if (!count) {
        return MEMTX_OK;
    }
    buffer = g_malloc(count);
    if (!receive) {
        result = dma_memory_read(&address_space_memory, address, buffer, count,
                                 attrs);
        if (result != MEMTX_OK) {
            return result;
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        uint8_t byte = ssi_transfer(s->bus, receive ? 0xff : buffer[i]);

        if (receive) {
            buffer[i] = byte;
        }
    }
    return receive ? dma_memory_write(&address_space_memory, address, buffer,
                                      count, attrs) : MEMTX_OK;
}

static MemTxResult wl83_spitz_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83SPITZ *s = opaque;
    uint32_t *con = &s->regs[SPITZ_CON / 4];

    switch (addr) {
    case SPITZ_CON:
        value = (value & ~(SPITZ_ACK | SPITZ_DONE)) |
                ((value & SPITZ_ACK) ? 0 : *con & SPITZ_DONE);
        break;
    case SPITZ_BUF:
        value = ssi_transfer(s->bus, value & 0xff);
        *con |= SPITZ_DONE;
        break;
    case SPITZ_ENCCON:
        /* The WL83 OTA driver uses 2 for RX with spi_dec_mode disabled. */
        if (value != 0 && value != 2) {
            qemu_log_mask(LOG_UNIMP,
                          "wl83-spitz: unsupported ENCCON value 0x%" PRIx64 "\n",
                          value);
            return MEMTX_ERROR;
        }
        break;
    case SPITZ_COUNT: {
        MemTxResult result = wl83_spitz_dma(s, value);

        if (result != MEMTX_OK) {
            return result;
        }
        *con |= SPITZ_DONE;
        break;
    }
    }
    s->regs[addr / 4] = value;
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_spitz_ops = {
    .read = wl83_spitz_read,
    .write_with_attrs = wl83_spitz_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_spitz_reset(void *opaque)
{
    WL83SPITZ *s = opaque;

    memset(s->regs, 0, sizeof(s->regs));
}

qemu_irq wl83_spitz_init(DeviceState **flash_device)
{
    DeviceState *dev = qdev_new(TYPE_WL83_SPITZ);
    WL83SPITZ *s = WL83_SPITZ(dev);
    DriveInfo *drive = drive_get(IF_MTD, 0, 0);
    BlockBackend *blk = drive ? blk_by_legacy_dinfo(drive) : NULL;
    const char *flash_type = blk ?
        wl83_nor_flash_type(blk_getlength(blk)) : NULL;
    DeviceState *flash = qdev_new(flash_type ?: "w25q80bl");
    qemu_irq cs;

    s->bus = ssi_create_bus(dev, "spi");
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    if (blk) {
        qdev_prop_set_drive_err(flash, "drive", blk, &error_fatal);
    }
    ssi_realize_and_unref(flash, s->bus, &error_fatal);
    *flash_device = flash;
    cs = qdev_get_gpio_in_named(flash, SSI_GPIO_CS, 0);
    memory_region_init_io(&s->iomem, NULL, &wl83_spitz_ops, s,
                          "wl83-spitz", SPITZ_ENCCON + 4);
    memory_region_add_subregion(get_system_memory(), SPITZ_BASE, &s->iomem);
    qemu_register_reset(wl83_spitz_reset, s);
    return cs;
}

static const TypeInfo wl83_spitz_info = {
    .name = TYPE_WL83_SPITZ,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(WL83SPITZ),
};

static void wl83_spitz_register_types(void)
{
    type_register_static(&wl83_spitz_info);
}

type_init(wl83_spitz_register_types)
