/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-dmm.h"

enum {
    DMM_BASE = 0x00f4b000,
    DMM_CON = 0x00,
    DMM_IN_CON1 = 0x04,
    DMM_CCM2_CON3 = 0x4c,
    DMM_LUT_R_PTR = 0x50,
    DMM_LUT_B_DAT = 0x64,
    DMM_TEST_CON = 0x68,
    DMM_OUT_CON4 = 0x6c,
    DMM_REGS_SIZE = 0x70,
    DMM_ENABLE = BIT(0),
    /* Configuration bits written by the SDK's dmm_config before enabling. */
    DMM_CON_CONFIG = 0x073d0000,
};

typedef struct WL83DMM {
    MemoryRegion iomem;
    uint32_t regs[DMM_REGS_SIZE / 4];
} WL83DMM;

static MemTxResult dmm_read(void *opaque, hwaddr offset, uint64_t *value,
                            unsigned size, MemTxAttrs attrs)
{
    WL83DMM *s = opaque;

    if (offset >= DMM_LUT_R_PTR && offset <= DMM_LUT_B_DAT) {
        qemu_log_mask(LOG_UNIMP, "wl83-dmm: unsupported LUT read at +0x%"
                      HWADDR_PRIx "\n", offset);
        return MEMTX_ERROR;
    }
    *value = s->regs[offset / 4];
    return MEMTX_OK;
}

static MemTxResult dmm_write(void *opaque, hwaddr offset, uint64_t value,
                             unsigned size, MemTxAttrs attrs)
{
    WL83DMM *s = opaque;

    switch (offset) {
    case DMM_CON:
        if (value & DMM_ENABLE) {
            qemu_log_mask(LOG_UNIMP, "wl83-dmm: scanout enable is unsupported\n");
            return MEMTX_ERROR;
        }
        if (value & ~(uint64_t)DMM_CON_CONFIG) {
            break;
        }
        /* fall through */
    case DMM_IN_CON1 ... DMM_CCM2_CON3:
    case DMM_OUT_CON4:
        s->regs[offset / 4] = value;
        return MEMTX_OK;
    case DMM_LUT_R_PTR ... DMM_TEST_CON:
        /* The SDK clears these during initial configuration. */
        if (!value) {
            return MEMTX_OK;
        }
        break;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-dmm: unsupported write at +0x%"
                  HWADDR_PRIx " value 0x%" PRIx64 "\n", offset, value);
    return MEMTX_ERROR;
}

static const MemoryRegionOps dmm_ops = {
    .read_with_attrs = dmm_read,
    .write_with_attrs = dmm_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void dmm_reset(void *opaque)
{
    WL83DMM *s = opaque;

    memset(s->regs, 0, sizeof(s->regs));
}

void wl83_dmm_init(void)
{
    WL83DMM *s = g_new0(WL83DMM, 1);

    memory_region_init_io(&s->iomem, NULL, &dmm_ops, s, "wl83-dmm",
                          DMM_REGS_SIZE);
    memory_region_add_subregion(get_system_memory(), DMM_BASE, &s->iomem);
    qemu_register_reset(dmm_reset, s);
}
