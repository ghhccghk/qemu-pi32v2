/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-dma2d.h"

enum {
    DMA2D_BASE = 0x00f40100,
    DMA2D_CON = 0,
    DMA2D_TASK = 4,
    DMA2D_EVA_CON = 0x00fe0b04,
    DMA2D_EVA_CLOCK = BIT(9),
    DMA2D_ENABLE = BIT(0),
    DMA2D_START = BIT(2),
    DMA2D_IRQ_CONFIG = BIT(4) | BIT(5) | BIT(6) | BIT(13) | BIT(17),
    DMA2D_ACK = BIT(8),
    DMA2D_ACK_MASK = BIT(7) | DMA2D_ACK | BIT(9) | BIT(14) | BIT(18),
    DMA2D_DONE = BIT(11),
    DMA2D_CON_CONFIG = DMA2D_ENABLE | DMA2D_IRQ_CONFIG,
    DMA2D_RGB565 = 5,
};

/* Offsets in the SDK's struct dma2d_rcf, expressed in words. */
enum {
    TASK_DIMENSIONS = 0,
    TASK_MODE = 1,
    TASK_FG_CONTROL = 2,
    TASK_FG_COLOR = 3,
    TASK_BG_CONTROL = 10,
    TASK_BG_ORIGIN = 12,
    TASK_BG_STRIDE = 13,
    TASK_BG_ADDRESS = 14,
    TASK_BG_CLUT = 16,
    TASK_OUT_CONTROL = 18,
    TASK_OUT_ADDRESS = 19,
    TASK_NEXT = 20,
    TASK_LINE_PENDING = 21,
    TASK_WORDS = 22,
};

typedef struct WL83DMA2D {
    MemoryRegion iomem;
    CPUState *cpu;
    hwaddr ram0_base, ram0_size;
    hwaddr sdram_dma_base, sdram_size;
    uint32_t con, task;
} WL83DMA2D;

static bool in_range(hwaddr base, hwaddr size, hwaddr addr, hwaddr len)
{
    return addr >= base && len <= size && addr - base <= size - len;
}

static bool dma2d_ram(WL83DMA2D *s, hwaddr addr, hwaddr len)
{
    return in_range(s->ram0_base, s->ram0_size, addr, len) ||
           in_range(s->sdram_dma_base, s->sdram_size, addr, len);
}

static MemTxResult dma2d_transfer(WL83DMA2D *s)
{
    const MemTxAttrs attrs = { .memory = true };
    uint32_t task[TASK_WORDS];
    unsigned width, height, row_size, out_stride, bg_stride;
    hwaddr src, dst, src_span, dst_span;
    g_autofree uint8_t *row = NULL;
    bool fill;
    MemTxResult result;

    if ((s->task & 3) || !dma2d_ram(s, s->task, sizeof(task)) ||
        dma_memory_read(&address_space_memory, s->task, task, sizeof(task),
                        attrs) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-dma2d: invalid task 0x%x\n",
                      s->task);
        return MEMTX_ERROR;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(task); i++) {
        le32_to_cpus(&task[i]);
    }

    fill = task[TASK_MODE] == 0 && task[TASK_FG_CONTROL] == BIT(6);
    if ((task[TASK_OUT_CONTROL] & 0x7fff) != DMA2D_RGB565 ||
        task[TASK_NEXT] || task[TASK_LINE_PENDING] ||
        (!fill && (task[TASK_MODE] != 1 ||
                   task[TASK_BG_CONTROL] != DMA2D_RGB565 ||
                   task[TASK_BG_ORIGIN] || task[TASK_BG_CLUT]))) {
        qemu_log_mask(LOG_UNIMP, "wl83-dma2d: unsupported task at 0x%x\n",
                      s->task);
        return MEMTX_ERROR;
    }
    if (fill && task[TASK_FG_COLOR] > UINT16_MAX) {
        qemu_log_mask(LOG_UNIMP, "wl83-dma2d: unsupported RGB565 paint color "
                      "0x%08" PRIx32 "\n", task[TASK_FG_COLOR]);
        return MEMTX_ERROR;
    }

    width = extract32(task[TASK_DIMENSIONS], 0, 14);
    height = extract32(task[TASK_DIMENSIONS], 16, 14);
    row_size = width * 2;
    out_stride = extract32(task[TASK_OUT_CONTROL], 15, 17);
    dst = task[TASK_OUT_ADDRESS];
    if (!width || !height || out_stride < row_size) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-dma2d: invalid dimensions/stride\n");
        return MEMTX_ERROR;
    }
    dst_span = (height - 1) * (hwaddr)out_stride + row_size;
    if (!dma2d_ram(s, dst, dst_span)) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-dma2d: invalid destination 0x%"
                      HWADDR_PRIx "\n", dst);
        return MEMTX_ERROR;
    }

    src = task[TASK_BG_ADDRESS];
    bg_stride = extract32(task[TASK_BG_STRIDE], 0, 17);
    src_span = (height - 1) * (hwaddr)bg_stride + row_size;
    if (!fill && (bg_stride < row_size || !dma2d_ram(s, src, src_span) ||
                  (src < dst + dst_span && dst < src + src_span))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-dma2d: invalid or overlapping source\n");
        return MEMTX_ERROR;
    }

    row = g_malloc(row_size);
    if (fill) {
        for (unsigned x = 0; x < row_size; x += 2) {
            stw_le_p(row + x, task[TASK_FG_COLOR]);
        }
    }
    for (unsigned y = 0; y < height; y++) {
        if (!fill) {
            result = dma_memory_read(&address_space_memory, src + y * bg_stride,
                                     row, row_size, attrs);
            if (result != MEMTX_OK) {
                return result;
            }
        }
        result = dma_memory_write(&address_space_memory, dst + y * out_stride,
                                  row, row_size, attrs);
        if (result != MEMTX_OK) {
            return result;
        }
    }
    return MEMTX_OK;
}

static uint64_t dma2d_read(void *opaque, hwaddr offset, unsigned size)
{
    WL83DMA2D *s = opaque;

    switch (offset) {
    case DMA2D_CON:
        return s->con;
    case DMA2D_TASK:
        return s->task;
    default:
        g_assert_not_reached();
    }
}

static MemTxResult dma2d_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    WL83DMA2D *s = opaque;
    MemTxResult result;
    uint32_t status = s->con & DMA2D_DONE;
    uint32_t irq_config = value & DMA2D_IRQ_CONFIG;
    const uint32_t valid = DMA2D_CON_CONFIG | DMA2D_START | DMA2D_ACK_MASK |
                           DMA2D_DONE;

    switch (offset) {
    case DMA2D_TASK:
        s->task = value;
        return MEMTX_OK;
    case DMA2D_CON:
        break;
    default:
        g_assert_not_reached();
    }

    if (value & ~((uint64_t)valid)) {
        qemu_log_mask(LOG_UNIMP, "wl83-dma2d: unsupported CON0 write 0x%"
                      PRIx64 "\n", value);
        return MEMTX_ERROR;
    }
    if (value & DMA2D_ACK) {
        status = 0;
    }
    /*
     * The SDK enables all five interrupt sources together. The enable bit
     * for transfer completion in a partial configuration is unknown.
     */
    if (irq_config && irq_config != DMA2D_IRQ_CONFIG &&
        (status || (value & DMA2D_START))) {
        qemu_log_mask(LOG_UNIMP,
                      "wl83-dma2d: partial IRQ configuration is unsupported\n");
        return MEMTX_ERROR;
    }
    if (value & DMA2D_START) {
        uint32_t clock = address_space_ldl_le(&address_space_memory,
                                              DMA2D_EVA_CON,
                                              MEMTXATTRS_UNSPECIFIED, &result);

        if (result != MEMTX_OK || !(clock & DMA2D_EVA_CLOCK) ||
            !(value & DMA2D_ENABLE)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "wl83-dma2d: start while disabled\n");
            return MEMTX_ERROR;
        }
        result = dma2d_transfer(s);
        if (result != MEMTX_OK) {
            return result;
        }
        status = DMA2D_DONE;
    }
    s->con = (value & DMA2D_CON_CONFIG) | status;
    wl83_core_set_dma2d_irq(s->cpu, status && irq_config == DMA2D_IRQ_CONFIG);
    return MEMTX_OK;
}

static const MemoryRegionOps dma2d_ops = {
    .read = dma2d_read,
    .write_with_attrs = dma2d_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void dma2d_reset(void *opaque)
{
    WL83DMA2D *s = opaque;

    s->con = s->task = 0;
    wl83_core_set_dma2d_irq(s->cpu, false);
}

void wl83_dma2d_init(CPUState *cpu, hwaddr ram0_base, hwaddr ram0_size,
                     hwaddr sdram_dma_base, hwaddr sdram_size)
{
    WL83DMA2D *s = g_new0(WL83DMA2D, 1);

    s->cpu = cpu;
    s->ram0_base = ram0_base;
    s->ram0_size = ram0_size;
    s->sdram_dma_base = sdram_dma_base;
    s->sdram_size = sdram_size;
    memory_region_init_io(&s->iomem, NULL, &dma2d_ops, s, "wl83-dma2d", 8);
    memory_region_add_subregion(get_system_memory(), DMA2D_BASE, &s->iomem);
    qemu_register_reset(dma2d_reset, s);
}
