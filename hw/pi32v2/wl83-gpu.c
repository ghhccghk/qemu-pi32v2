/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-gpu.h"

enum {
    GPU_BASE = 0x00f40300,
    GPU_PND_CON = 0x04,
    GPU_PND_CLR = 0x08,
    GPU_PND_IE = 0x0c,
    GPU_STA_CON = 0x20,
    GPU_WIN_CON = 0x24,
    GPU_WIN_BASE = 0x28,
    GPU_WIN_STRIDE = 0x2c,
    GPU_WIN_X = 0x30,
    GPU_WIN_Y = 0x34,
    GPU_INST_BASE = 0x38,
    GPU_PAD_COLOR = 0x3c,
    GPU_PLUT_PTR = 0x40,
    GPU_REGS_SIZE = 0x44,
    GPU_VDOCK_CON = 0x00fe0b0c,
    GPU_CLOCK_ENABLE = BIT(9),
    GPU_START = BIT(0),
    GPU_WINDOW_DONE = BIT(3),
    GPU_EVENTS = 0x1f,
    GPU_RGB565_CLEAR = 5 | BIT(5) | BIT(12) | BIT(15),
    GPU_BEZ_DIV_MASK = 7 << 6,
    GPU_COORD_MASK = 0x0fff0fff,
    GPU_STRIDE_MASK = 0x000fffff,
};

typedef struct WL83GPU {
    MemoryRegion iomem;
    CPUState *cpu;
    hwaddr ram0_base, ram0_size;
    hwaddr sdram_dma_base, sdram_size;
    uint32_t regs[GPU_REGS_SIZE / 4];
} WL83GPU;

static void gpu_update_irq(WL83GPU *s)
{
    wl83_core_set_gpu_irq(s->cpu, s->regs[GPU_PND_CON / 4] &
                         s->regs[GPU_PND_IE / 4] & GPU_WINDOW_DONE);
}

static bool gpu_in_range(hwaddr base, hwaddr size, hwaddr dst, hwaddr len)
{
    return dst >= base && len <= size && dst - base <= size - len;
}

static MemTxResult gpu_clear_window(WL83GPU *s)
{
    const MemTxAttrs attrs = { .memory = true };
    uint32_t control = s->regs[GPU_WIN_CON / 4];
    uint32_t color = s->regs[GPU_PAD_COLOR / 4];
    uint32_t x = s->regs[GPU_WIN_X / 4], y = s->regs[GPU_WIN_Y / 4];
    uint32_t stride = s->regs[GPU_WIN_STRIDE / 4];
    unsigned x_min = extract32(x, 0, 12), x_max = extract32(x, 16, 12);
    unsigned y_min = extract32(y, 0, 12), y_max = extract32(y, 16, 12);
    hwaddr dst = s->regs[GPU_WIN_BASE / 4], span;
    unsigned row_size, height;
    g_autofree uint8_t *row = NULL;
    uint16_t pixel;
    MemTxResult result;
    uint32_t clock = address_space_ldl_le(&address_space_memory, GPU_VDOCK_CON,
                                          MEMTXATTRS_UNSPECIFIED, &result);

    if (result != MEMTX_OK || !(clock & GPU_CLOCK_ENABLE)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-gpu: start while clock disabled\n");
        return MEMTX_ERROR;
    }
    if ((control & ~GPU_BEZ_DIV_MASK) != GPU_RGB565_CLEAR ||
        s->regs[GPU_INST_BASE / 4] || (color >> 24) != 0xff) {
        qemu_log_mask(LOG_UNIMP, "wl83-gpu: unsupported window clear "
                      "(con=0x%x inst=0x%x color=0x%x)\n",
                      control, s->regs[GPU_INST_BASE / 4], color);
        return MEMTX_ERROR;
    }
    if (((x | y) & ~GPU_COORD_MASK) || x_max <= x_min || y_max <= y_min ||
        (stride & ~GPU_STRIDE_MASK) || (dst & 1) || (stride & 1) ||
        stride < (x_max - x_min) * 2) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-gpu: invalid window or stride\n");
        return MEMTX_ERROR;
    }
    row_size = (x_max - x_min) * 2;
    height = y_max - y_min;
    /* The SDK offsets WIN_BASE before passing the absolute window bounds. */
    span = (height - 1) * (hwaddr)stride + row_size;
    if (!gpu_in_range(s->ram0_base, s->ram0_size, dst, span) &&
        !gpu_in_range(s->sdram_dma_base, s->sdram_size, dst, span)) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-gpu: invalid destination 0x%"
                      HWADDR_PRIx "\n", dst);
        return MEMTX_ERROR;
    }
    pixel = (extract32(color, 19, 5) << 11) |
            (extract32(color, 10, 6) << 5) | extract32(color, 3, 5);
    row = g_malloc(row_size);
    for (unsigned offset = 0; offset < row_size; offset += 2) {
        stw_le_p(row + offset, pixel);
    }
    for (unsigned line = 0; line < height; line++) {
        result = dma_memory_write(&address_space_memory,
                                  dst + line * stride, row, row_size, attrs);
        if (result != MEMTX_OK) {
            return result;
        }
    }
    s->regs[GPU_PND_CON / 4] |= GPU_WINDOW_DONE;
    gpu_update_irq(s);
    return MEMTX_OK;
}

static MemTxResult gpu_read(void *opaque, hwaddr offset, uint64_t *value,
                            unsigned size, MemTxAttrs attrs)
{
    WL83GPU *s = opaque;

    switch (offset) {
    case GPU_STA_CON:
    case GPU_PND_CLR:
        /* Idle at MMIO boundaries. The write-only clear command reads zero. */
        *value = 0;
        return MEMTX_OK;
    case GPU_PND_CON:
    case GPU_PND_IE:
    case GPU_WIN_CON ... GPU_PLUT_PTR:
        *value = s->regs[offset / 4];
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-gpu: unsupported read at 0x%"
                  HWADDR_PRIx "\n", GPU_BASE + offset);
    return MEMTX_ERROR;
}

static MemTxResult gpu_write(void *opaque, hwaddr offset, uint64_t value,
                             unsigned size, MemTxAttrs attrs)
{
    WL83GPU *s = opaque;

    switch (offset) {
    case GPU_STA_CON:
        if (value == GPU_START) {
            return gpu_clear_window(s);
        }
        if (!value) {
            return MEMTX_OK;
        }
        break;
    case GPU_PND_CLR:
    case GPU_PND_IE:
        if (value & ~(uint64_t)GPU_EVENTS) {
            break;
        }
        if (offset == GPU_PND_CLR) {
            s->regs[GPU_PND_CON / 4] &= ~value;
        } else {
            s->regs[GPU_PND_IE / 4] = value;
        }
        gpu_update_irq(s);
        return MEMTX_OK;
    case GPU_PLUT_PTR:
        if (value > 0x7ff) {
            break;
        }
        /* Indexed LUT data accesses remain unimplemented. */
        /* fall through */
    case GPU_WIN_CON ... GPU_PAD_COLOR:
        s->regs[offset / 4] = value;
        return MEMTX_OK;
    }
    qemu_log_mask(LOG_UNIMP, "wl83-gpu: unsupported write at 0x%"
                  HWADDR_PRIx " value 0x%" PRIx64 "\n", GPU_BASE + offset,
                  value);
    return MEMTX_ERROR;
}

static const MemoryRegionOps gpu_ops = {
    .read_with_attrs = gpu_read,
    .write_with_attrs = gpu_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void gpu_reset(void *opaque)
{
    WL83GPU *s = opaque;

    memset(s->regs, 0, sizeof(s->regs));
    gpu_update_irq(s);
}

void wl83_gpu_init(CPUState *cpu, hwaddr ram0_base, hwaddr ram0_size,
                   hwaddr sdram_dma_base, hwaddr sdram_size)
{
    WL83GPU *s = g_new0(WL83GPU, 1);

    s->cpu = cpu;
    s->ram0_base = ram0_base;
    s->ram0_size = ram0_size;
    s->sdram_dma_base = sdram_dma_base;
    s->sdram_size = sdram_size;
    memory_region_init_io(&s->iomem, NULL, &gpu_ops, s, "wl83-gpu",
                          GPU_REGS_SIZE);
    memory_region_add_subregion(get_system_memory(), GPU_BASE, &s->iomem);
    qemu_register_reset(gpu_reset, s);
}
