/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/crc-ccitt.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-crc.h"

enum {
    CRC_BASE = 0x00fc4900,
    CRC_FIFO = 0,
    CRC_REG = 4,
};

typedef struct WL83CRC {
    MemoryRegion iomem;
    uint16_t sum;
} WL83CRC;

static MemTxResult wl83_crc_read(void *opaque, hwaddr addr, uint64_t *value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83CRC *s = opaque;

    if (addr != CRC_REG) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-crc: read from write-only FIFO\n");
        return MEMTX_ERROR;
    }
    *value = s->sum;
    return MEMTX_OK;
}

static MemTxResult wl83_crc_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83CRC *s = opaque;

    if (addr == CRC_REG && value <= UINT16_MAX) {
        s->sum = value;
        return MEMTX_OK;
    }
    if (addr == CRC_FIFO && value <= UINT8_MAX) {
        /* JLpack and the SDK's CRC16 check the same OTA header bytes. */
        s->sum = crc_ccitt_false_byte(s->sum, value);
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-crc: unsupported write at %#" HWADDR_PRIx
                  " value %#" PRIx64 "\n", addr, value);
    return MEMTX_ERROR;
}

static const MemoryRegionOps wl83_crc_ops = {
    .read_with_attrs = wl83_crc_read,
    .write_with_attrs = wl83_crc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_crc_reset(void *opaque)
{
    WL83CRC *s = opaque;

    s->sum = 0;
}

void wl83_crc_init(void)
{
    WL83CRC *s = g_new0(WL83CRC, 1);

    memory_region_init_io(&s->iomem, NULL, &wl83_crc_ops, s, "wl83-crc", 8);
    memory_region_add_subregion(get_system_memory(), CRC_BASE, &s->iomem);
    qemu_register_reset(wl83_crc_reset, s);
}
