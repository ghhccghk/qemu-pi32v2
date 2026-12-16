/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/crc-ccitt.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-crc.h"

enum {
    CRC_BASE = 0x00fc4900,
    CRC_FIFO = 0,
    CRC_REG = 4,
    GPCRC_BASE = 0x00ff0c00,
    GPCRC_CON = 0,
    GPCRC_POL = 4,
    GPCRC_INIT = 8,
    GPCRC_REG = 12,
    GPCRC_SIZE = 16,
    GPCRC_DATA_MODE = 0x66,
    GPCRC_DATA_BYTE = 0x04,
    GPCRC_DATA_HALF_SWAP = 0x22,
    GPCRC_DATA_WORD_SWAP = 0x40,
    GPCRC_POLY_SHIFT = 3,
    GPCRC_POLY_MASK = 3,
    GPCRC_REFLECT_OUT = BIT(7),
    GPCRC_NO_REFLECT_IN = BIT(8),
    GPCRC_CON_MASK = GPCRC_DATA_MODE | (GPCRC_POLY_MASK << GPCRC_POLY_SHIFT) |
                     GPCRC_REFLECT_OUT | GPCRC_NO_REFLECT_IN,
};

typedef struct WL83GPCRC {
    uint32_t con;
    uint32_t polynomial;
    uint32_t remainder;
    bool configured;
    bool polynomial_set;
    bool seeded;
} WL83GPCRC;

typedef struct WL83CRC {
    MemoryRegion iomem;
    MemoryRegion gpcrc_iomem;
    uint16_t sum;
    WL83GPCRC gpcrc;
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

static unsigned wl83_gpcrc_width(const WL83GPCRC *s)
{
    static const unsigned widths[] = { 32, 16, 8, 7 };

    return widths[(s->con >> GPCRC_POLY_SHIFT) & GPCRC_POLY_MASK];
}

static void wl83_gpcrc_feed(WL83GPCRC *s, uint32_t value)
{
    unsigned width = wl83_gpcrc_width(s);
    uint32_t mask = UINT32_MAX >> (32 - width);
    uint32_t poly = s->polynomial & mask;
    uint32_t remainder = s->remainder & mask;
    unsigned bytes = 4;

    /*
     * gpcrc_calc_u8_buf uses unswapped words and a byte tail.
     * gpcrc_calc_buf_crc_flex selects the swapped halfword or word mode
     * when its inputs are numeric elements of those widths.
     */
    switch (s->con & GPCRC_DATA_MODE) {
    case GPCRC_DATA_BYTE:
        bytes = 1;
        break;
    case GPCRC_DATA_HALF_SWAP:
        value = bswap16(value);
        bytes = 2;
        break;
    case GPCRC_DATA_WORD_SWAP:
        value = bswap32(value);
        break;
    }

    for (unsigned i = 0; i < bytes; i++, value >>= 8) {
        uint8_t byte = value;

        if (!(s->con & GPCRC_NO_REFLECT_IN)) {
            byte = revbit8(byte);
        }
        for (int bit = 7; bit >= 0; bit--) {
            bool feedback = ((remainder >> (width - 1)) ^ (byte >> bit)) & 1;

            remainder = (remainder << 1) & mask;
            if (feedback) {
                remainder ^= poly;
            }
        }
    }
    s->remainder = remainder;
}

static MemTxResult wl83_gpcrc_read(void *opaque, hwaddr addr, uint64_t *value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83GPCRC *s = opaque;

    switch (addr) {
    case GPCRC_CON:
        if (s->configured) {
            *value = s->con;
            return MEMTX_OK;
        }
        break;
    case GPCRC_POL:
        if (s->polynomial_set) {
            *value = s->polynomial;
            return MEMTX_OK;
        }
        break;
    case GPCRC_REG:
        if (s->configured && s->polynomial_set && s->seeded) {
            unsigned shift = 32 - wl83_gpcrc_width(s);
            uint32_t remainder = s->remainder & (UINT32_MAX >> shift);

            *value = s->con & GPCRC_REFLECT_OUT ?
                     revbit32(remainder) >> shift : remainder;
            return MEMTX_OK;
        }
        break;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-gpcrc: unsupported read at %#"
                  HWADDR_PRIx "\n", GPCRC_BASE + addr);
    return MEMTX_ERROR;
}

static MemTxResult wl83_gpcrc_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83GPCRC *s = opaque;
    uint32_t mode = value & GPCRC_DATA_MODE;

    switch (addr) {
    case GPCRC_CON:
        if ((value & ~((uint64_t)GPCRC_CON_MASK)) ||
            (mode != 0 && mode != GPCRC_DATA_BYTE &&
             mode != GPCRC_DATA_HALF_SWAP && mode != GPCRC_DATA_WORD_SWAP)) {
            break;
        }
        s->con = value;
        s->configured = true;
        return MEMTX_OK;
    case GPCRC_POL:
        s->polynomial = value;
        s->polynomial_set = true;
        return MEMTX_OK;
    case GPCRC_INIT:
        s->remainder = value;
        s->seeded = true;
        return MEMTX_OK;
    case GPCRC_REG:
        if (s->configured && s->polynomial_set && s->seeded) {
            wl83_gpcrc_feed(s, value);
            return MEMTX_OK;
        }
        /* Both SDK entry points write zero before setting POL, INIT and CON. */
        if (!value) {
            return MEMTX_OK;
        }
        break;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-gpcrc: unsupported write at %#"
                  HWADDR_PRIx " value %#" PRIx64 "\n", GPCRC_BASE + addr, value);
    return MEMTX_ERROR;
}

static const MemoryRegionOps wl83_gpcrc_ops = {
    .read_with_attrs = wl83_gpcrc_read,
    .write_with_attrs = wl83_gpcrc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_crc_reset(void *opaque)
{
    WL83CRC *s = opaque;

    s->sum = 0;
    s->gpcrc = (WL83GPCRC) { 0 };
}

void wl83_crc_init(void)
{
    WL83CRC *s = g_new0(WL83CRC, 1);

    memory_region_init_io(&s->iomem, NULL, &wl83_crc_ops, s, "wl83-crc", 8);
    memory_region_add_subregion(get_system_memory(), CRC_BASE, &s->iomem);
    memory_region_init_io(&s->gpcrc_iomem, NULL, &wl83_gpcrc_ops, &s->gpcrc,
                          "wl83-gpcrc", GPCRC_SIZE);
    memory_region_add_subregion(get_system_memory(), GPCRC_BASE, &s->gpcrc_iomem);
    qemu_register_reset(wl83_crc_reset, s);
}
