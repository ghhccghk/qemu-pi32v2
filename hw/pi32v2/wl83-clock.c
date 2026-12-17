/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-clock.h"

enum {
    SFC_CLK_CON = 0x00fe0218,
    CLOCK_BASE = 0x00fe0404,
    CLOCK_PWR_CON = 0x00,
    CLOCK_SYS_CON1 = 0x08,
    CLOCK_HSB_DIV = 0x0c,
    CLOCK_HSB_SEL = 0x10,
    CLOCK_LSB_SEL = 0x14,
    CLOCK_STD_CON0 = 0x18,
    CLOCK_REF_CON0 = 0x20,
    CLOCK_PRP_CON0 = 0x24,
    CLOCK_PRP_CON2 = 0x2c,
    CLOCK_SIZE = 0x38,
    PLL0_BASE = 0x00fe0500,
    PLL0_CON0 = 0x00,
    PLL0_NR = 0x0c,
    PLL0_SIZE = 0x10,
    DMC_BASE = 0x00fe0600,
    DMC_SDR_CON0 = 0x00,
    DMC_PLL_CON = 0x34,
    DMC_PLL_NR = 0x3c,
    DMC_SIZE = 0x40,
    VDOCK_BASE = 0x00fe0b00,
    VDOCK_DPI_WORD = 2,
    VDOCK_WORDS = 4,
    VDOCK_CONFIG_MASK = 0xff | BIT(9) | BIT(10),
    DSI_PHY_CON0 = 0x00f4c8c8,
    DSI_PHY_STARTUP_MASK = 0x0003ffff,
    DSI_PHY_TRIM_DEFAULT = 0x00020530,
    LRCT_BASE = 0x00fc3400,
    LRCT_NUM = 4,
    LRCT_ENABLE = BIT(0),
    LRCT_SOURCE = 0x0e,
    LRCT_DONE = BIT(7),
    LRC_NOMINAL_HZ = 200000,
};

typedef struct WL83Clock {
    MemoryRegion iomem;
    MemoryRegion sfc_iomem;
    MemoryRegion pll0_iomem;
    MemoryRegion dmc_iomem;
    MemoryRegion vdock_iomem;
    MemoryRegion dsi_phy_iomem;
    MemoryRegion lrct_iomem;
    uint32_t sys_con1;
    uint32_t pwr_con;
    uint32_t hsb_div;
    uint32_t hsb_sel;
    uint32_t lsb_sel;
    uint32_t sfc_clk_con;
    uint32_t std_con0;
    uint32_t ref_con0;
    uint32_t prp_con0;
    uint32_t prp_con2;
    uint32_t pll0_con0;
    uint32_t pll0_nr;
    uint32_t dmc_sdr_con0;
    uint32_t dmc_pll_con;
    uint32_t dmc_pll_nr;
    uint32_t vdock_config[VDOCK_WORDS];
    bool vdock_written[VDOCK_WORDS];
    uint32_t dsi_phy_con0;
    uint32_t lrct_con;
    uint32_t lrct_num;
} WL83Clock;

static uint64_t wl83_sfc_clock_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Clock *s = opaque;

    return s->sfc_clk_con;
}

static void wl83_sfc_clock_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned size)
{
    WL83Clock *s = opaque;

    s->sfc_clk_con = value;
}

static const MemoryRegionOps wl83_sfc_clock_ops = {
    .read = wl83_sfc_clock_read,
    .write = wl83_sfc_clock_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static MemTxResult wl83_clock_read(void *opaque, hwaddr addr, uint64_t *value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    switch (addr) {
    case CLOCK_PWR_CON:
        *value = s->pwr_con;
        return MEMTX_OK;
    case CLOCK_SYS_CON1:
        *value = s->sys_con1;
        return MEMTX_OK;
    case CLOCK_HSB_DIV:
        *value = s->hsb_div;
        return MEMTX_OK;
    case CLOCK_HSB_SEL:
        *value = s->hsb_sel;
        return MEMTX_OK;
    case CLOCK_LSB_SEL:
        *value = s->lsb_sel;
        return MEMTX_OK;
    case CLOCK_STD_CON0:
        *value = s->std_con0;
        return MEMTX_OK;
    case CLOCK_REF_CON0:
        *value = s->ref_con0;
        return MEMTX_OK;
    case CLOCK_PRP_CON0:
        *value = s->prp_con0;
        return MEMTX_OK;
    case CLOCK_PRP_CON2:
        *value = s->prp_con2;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-clock: unsupported read at %#"
                      HWADDR_PRIx "\n", addr + CLOCK_BASE);
        return MEMTX_ERROR;
    }
}

static MemTxResult wl83_clock_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    switch (addr) {
    case CLOCK_PWR_CON:
        s->pwr_con = value;
        return MEMTX_OK;
    case CLOCK_SYS_CON1:
        s->sys_con1 = value;
        return MEMTX_OK;
    case CLOCK_HSB_DIV:
        s->hsb_div = value;
        return MEMTX_OK;
    case CLOCK_HSB_SEL:
        s->hsb_sel = value;
        return MEMTX_OK;
    case CLOCK_LSB_SEL:
        s->lsb_sel = value;
        return MEMTX_OK;
    case CLOCK_STD_CON0:
        s->std_con0 = value;
        return MEMTX_OK;
    case CLOCK_REF_CON0:
        s->ref_con0 = value;
        return MEMTX_OK;
    case CLOCK_PRP_CON0:
        s->prp_con0 = value;
        return MEMTX_OK;
    case CLOCK_PRP_CON2:
        s->prp_con2 = value;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-clock: unsupported write at %#"
                      HWADDR_PRIx "\n", addr + CLOCK_BASE);
        return MEMTX_ERROR;
    }
}

static const MemoryRegionOps wl83_clock_ops = {
    .read_with_attrs = wl83_clock_read,
    .write_with_attrs = wl83_clock_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static MemTxResult wl83_pll0_read(void *opaque, hwaddr addr, uint64_t *value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    switch (addr) {
    case PLL0_CON0:
        *value = s->pll0_con0;
        return MEMTX_OK;
    case PLL0_NR:
        *value = s->pll0_nr;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-pll0: unsupported read at %#"
                      HWADDR_PRIx "\n", addr + PLL0_BASE);
        return MEMTX_ERROR;
    }
}

static MemTxResult wl83_pll0_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    switch (addr) {
    case PLL0_CON0:
        s->pll0_con0 = value;
        return MEMTX_OK;
    case PLL0_NR:
        s->pll0_nr = value;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-pll0: unsupported write at %#"
                      HWADDR_PRIx "\n", addr + PLL0_BASE);
        return MEMTX_ERROR;
    }
}

static const MemoryRegionOps wl83_pll0_ops = {
    .read_with_attrs = wl83_pll0_read,
    .write_with_attrs = wl83_pll0_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static MemTxResult wl83_dmc_read(void *opaque, hwaddr addr, uint64_t *value,
                                unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    switch (addr) {
    case DMC_SDR_CON0:
        *value = s->dmc_sdr_con0;
        return MEMTX_OK;
    case DMC_PLL_CON:
        *value = s->dmc_pll_con;
        return MEMTX_OK;
    case DMC_PLL_NR:
        *value = s->dmc_pll_nr;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-dmc: unsupported read at %#"
                      HWADDR_PRIx "\n", addr + DMC_BASE);
        return MEMTX_ERROR;
    }
}

static MemTxResult wl83_dmc_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    switch (addr) {
    case DMC_SDR_CON0:
        s->dmc_sdr_con0 = value;
        return MEMTX_OK;
    case DMC_PLL_CON:
        s->dmc_pll_con = value;
        return MEMTX_OK;
    case DMC_PLL_NR:
        s->dmc_pll_nr = value;
        return MEMTX_OK;
    default:
        qemu_log_mask(LOG_UNIMP, "wl83-dmc: unsupported write at %#"
                      HWADDR_PRIx "\n", addr + DMC_BASE);
        return MEMTX_ERROR;
    }
}

static const MemoryRegionOps wl83_dmc_ops = {
    .read_with_attrs = wl83_dmc_read,
    .write_with_attrs = wl83_dmc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static MemTxResult wl83_vdock_read(void *opaque, hwaddr addr, uint64_t *value,
                                   unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;
    unsigned index = addr / sizeof(s->vdock_config[0]);

    if (!s->vdock_written[index]) {
        qemu_log_mask(LOG_UNIMP, "wl83-vdock: unknown initial value at %#"
                      HWADDR_PRIx "\n", VDOCK_BASE + addr);
        return MEMTX_ERROR;
    }
    *value = s->vdock_config[index];
    return MEMTX_OK;
}

static MemTxResult wl83_vdock_write(void *opaque, hwaddr addr, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;
    unsigned index = addr / sizeof(s->vdock_config[0]);

    if (index == VDOCK_DPI_WORD) {
        qemu_log_mask(LOG_UNIMP, "wl83-vdock: unsupported DPI configuration\n");
        return MEMTX_ERROR;
    }
    if (value & ~((uint64_t)VDOCK_CONFIG_MASK)) {
        qemu_log_mask(LOG_UNIMP, "wl83-vdock: unsupported control bits %#"
                      PRIx64 " at %#" HWADDR_PRIx "\n", value,
                      VDOCK_BASE + addr);
        return MEMTX_ERROR;
    }
    /*
     * The SDK first clears PUB_CON, EVA_CON and GPU_CON, then updates the source,
     * divider and bits 9 and 10 with read-modify-write operations. Keep
     * that configuration available for readback. Clock outputs are pending
     * hardware evidence.
     */
    s->vdock_config[index] = value;
    s->vdock_written[index] = true;
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_vdock_ops = {
    .read_with_attrs = wl83_vdock_read,
    .write_with_attrs = wl83_vdock_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_dsi_phy_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Clock *s = opaque;

    return s->dsi_phy_con0;
}

static MemTxResult wl83_dsi_phy_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;

    if (value & ~((uint64_t)DSI_PHY_STARTUP_MASK)) {
        qemu_log_mask(LOG_UNIMP, "wl83-dsi-phy: unsupported CON0 bits 0x%"
                      PRIx64 "\n", value);
        return MEMTX_ERROR;
    }
    s->dsi_phy_con0 = value;
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_dsi_phy_ops = {
    .read = wl83_dsi_phy_read,
    .write_with_attrs = wl83_dsi_phy_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static uint64_t wl83_lrct_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83Clock *s = opaque;

    return addr == LRCT_NUM ? s->lrct_num : s->lrct_con;
}

static MemTxResult wl83_lrct_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size, MemTxAttrs attrs)
{
    WL83Clock *s = opaque;
    unsigned source = value & LRCT_SOURCE;

    if (addr == LRCT_NUM) {
        s->lrct_num = value;
        return MEMTX_OK;
    }
    if ((value & LRCT_ENABLE) && source != 0 && source != 6) {
        qemu_log_mask(LOG_UNIMP, "wl83-lrct: unsupported source %#x\n", source);
        return MEMTX_ERROR;
    }
    s->lrct_con = value & ~(LRCT_DONE | BIT(6));
    if (value & LRCT_ENABLE) {
        /* Match __hw_lrc_cnt_to_freq at the SDK's nominal 200 kHz. */
        s->lrct_num = (source == 6 ? 6144000000ULL : 768000000ULL) /
                      LRC_NOMINAL_HZ;
        s->lrct_con |= LRCT_DONE;
    }
    return MEMTX_OK;
}

static const MemoryRegionOps wl83_lrct_ops = {
    .read = wl83_lrct_read,
    .write_with_attrs = wl83_lrct_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_clock_reset(void *opaque)
{
    WL83Clock *s = opaque;

    /* Register storage for ELF direct boot, which has no uboot handoff. */
    s->sys_con1 = 0;
    s->pwr_con = 0;
    s->hsb_div = 0;
    s->hsb_sel = 0;
    s->lsb_sel = 0;
    s->sfc_clk_con = 0;
    s->std_con0 = 0;
    s->ref_con0 = 0;
    s->prp_con0 = 0;
    s->prp_con2 = 0;
    s->pll0_con0 = 0;
    s->pll0_nr = 0;
    s->dmc_sdr_con0 = 0;
    s->dmc_pll_con = 0;
    s->dmc_pll_nr = 0;
    memset(s->vdock_written, 0, sizeof(s->vdock_written));
    /* SDK trim defaults with the four analog supplies disabled. */
    s->dsi_phy_con0 = DSI_PHY_TRIM_DEFAULT;
    s->lrct_con = 0;
    s->lrct_num = 0;
}

void wl83_clock_init(void)
{
    WL83Clock *s = g_new0(WL83Clock, 1);

    memory_region_init_io(&s->iomem, NULL, &wl83_clock_ops, s, "wl83-clock",
                          CLOCK_SIZE);
    memory_region_add_subregion(get_system_memory(), CLOCK_BASE, &s->iomem);
    memory_region_init_io(&s->sfc_iomem, NULL, &wl83_sfc_clock_ops, s,
                          "wl83-sfc-clock", 4);
    memory_region_add_subregion(get_system_memory(), SFC_CLK_CON, &s->sfc_iomem);
    memory_region_init_io(&s->pll0_iomem, NULL, &wl83_pll0_ops, s,
                          "wl83-pll0", PLL0_SIZE);
    memory_region_add_subregion(get_system_memory(), PLL0_BASE, &s->pll0_iomem);
    memory_region_init_io(&s->dmc_iomem, NULL, &wl83_dmc_ops, s,
                          "wl83-dmc", DMC_SIZE);
    memory_region_add_subregion(get_system_memory(), DMC_BASE, &s->dmc_iomem);
    memory_region_init_io(&s->vdock_iomem, NULL, &wl83_vdock_ops, s, "wl83-vdock",
                          sizeof(s->vdock_config));
    memory_region_add_subregion(get_system_memory(), VDOCK_BASE, &s->vdock_iomem);
    memory_region_init_io(&s->dsi_phy_iomem, NULL, &wl83_dsi_phy_ops, s,
                          "wl83-dsi-phy-con0", sizeof(s->dsi_phy_con0));
    memory_region_add_subregion(get_system_memory(), DSI_PHY_CON0,
                                &s->dsi_phy_iomem);
    memory_region_init_io(&s->lrct_iomem, NULL, &wl83_lrct_ops, s,
                          "wl83-lrct", 8);
    memory_region_add_subregion(get_system_memory(), LRCT_BASE, &s->lrct_iomem);
    qemu_register_reset(wl83_clock_reset, s);
}
