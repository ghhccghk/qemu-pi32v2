/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-dcp.h"

enum {
    DCP_BASE = 0x00fe0e00,
    DCP_CON = 0,
    DCP_ADR = 4,
    DCP_DATL = 8,
    DCP_DATH = 12,
    DCP_ENABLE = 1 << 0,
    DCP_SDK_IRQ_MODE = (1 << 1) | (1 << 2),
    DCP_IRQ_ENABLE = 1 << 4,
    DCP_ACK = 1 << 6,
    DCP_DONE = 1 << 7,
    DCP_START = 1 << 8,
};

typedef struct WL83DCP {
    MemoryRegion iomem;
    CPUState *irq_cpu;
    hwaddr ram_base, ram_size;
    hwaddr code_base, code_size;
    hwaddr video_base, video_size;
    hwaddr sdram_base, sdram_dma_base, sdram_size;
    uint32_t con, adr, datl, dath;
} WL83DCP;

static bool dcp_in_range(hwaddr base, hwaddr size, hwaddr address, hwaddr len)
{
    return address >= base && len <= size && address - base <= size - len;
}

static MemTxResult dcp_copy(WL83DCP *s, uint32_t src, uint32_t dst,
                            uint32_t len, MemTxAttrs attrs)
{
    g_autofree uint8_t *buffer = NULL;
    MemTxResult result;

    /* SDRAM-linked startup reads the application payload at its load address. */
    if (!dcp_in_range(s->code_base, s->code_size, src, len) &&
        !dcp_in_range(s->ram_base, s->ram_size, src, len) &&
        !dcp_in_range(s->sdram_base, s->sdram_size, src, len)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-dcp: invalid copy source %#x + %#x\n", src, len);
        return MEMTX_ERROR;
    }
    buffer = g_malloc(len);
    result = dma_memory_read(&address_space_memory, src, buffer, len, attrs);
    if (result != MEMTX_OK) {
        return result;
    }
    return dma_memory_write(&address_space_memory, dst, buffer, len, attrs);
}

static MemTxResult dcp_transfer(WL83DCP *s)
{
    const MemTxAttrs attrs = { .memory = true };
    uint32_t words[4], len, src, mode, dst;
    uint8_t fill = s->datl;
    uint32_t pattern = UINT32_C(0x01010101) * fill;

    /* The SDK startup and single-copy routines use one RAM0 descriptor. */
    if ((s->adr & 3) ||
        !dcp_in_range(s->ram_base, s->ram_size, s->adr, sizeof(words)) ||
        dma_memory_read(&address_space_memory, s->adr, words, sizeof(words),
                        attrs) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "wl83-dcp: invalid descriptor %#x\n", s->adr);
        return MEMTX_ERROR;
    }
    len = le32_to_cpu(words[0]);
    src = le32_to_cpu(words[1]);
    mode = le32_to_cpu(words[2]);
    dst = le32_to_cpu(words[3]);
    if (!len ||
        (!dcp_in_range(s->ram_base, s->ram_size, dst, len) &&
         !dcp_in_range(s->video_base, s->video_size, dst, len) &&
         !dcp_in_range(s->sdram_dma_base, s->sdram_size, dst, len))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "wl83-dcp: invalid destination range %#x + %#x\n", dst, len);
        return MEMTX_ERROR;
    }
    if (mode == 0) {
        return dcp_copy(s, src, dst, len, attrs);
    }
    if (mode != 1 || src || s->datl != pattern || s->dath != pattern) {
        qemu_log_mask(LOG_UNIMP, "wl83-dcp: unsupported DMA mode or fill pattern\n");
        return MEMTX_ERROR;
    }
    return dma_memory_set(&address_space_memory, dst, fill, len, attrs);
}

static uint64_t dcp_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83DCP *s = opaque;

    switch (addr) {
    case DCP_CON:
        return s->con;
    case DCP_ADR:
        return s->adr;
    case DCP_DATL:
        return s->datl;
    case DCP_DATH:
        return s->dath;
    default:
        g_assert_not_reached();
    }
}

static MemTxResult dcp_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size, MemTxAttrs attrs)
{
    const uint32_t irq_mode = DCP_SDK_IRQ_MODE | DCP_IRQ_ENABLE;
    const uint32_t control = DCP_ENABLE | irq_mode;
    WL83DCP *s = opaque;

    switch (addr) {
    case DCP_CON:
        if (value & ~(control | DCP_ACK | DCP_DONE | DCP_START)) {
            qemu_log_mask(LOG_UNIMP, "wl83-dcp: unsupported CON write %#" PRIx64 "\n",
                          value);
            return MEMTX_ERROR;
        }
        if (value & DCP_START) {
            MemTxResult result;

            /* The SDK sets both mode bits before starting an IRQ transfer. */
            if ((value & DCP_SDK_IRQ_MODE) && (value & irq_mode) != irq_mode) {
                qemu_log_mask(LOG_UNIMP, "wl83-dcp: unsupported IRQ mode\n");
                return MEMTX_ERROR;
            }
            if (!(value & DCP_ENABLE)) {
                qemu_log_mask(LOG_GUEST_ERROR, "wl83-dcp: start while disabled\n");
                return MEMTX_ERROR;
            }
            result = dcp_transfer(s);
            if (result != MEMTX_OK) {
                return result;
            }
            s->con = (value & control) | DCP_DONE;
        } else {
            uint32_t status = s->con & DCP_DONE;

            s->con = value & control;
            if ((s->con & DCP_ENABLE) && !(value & DCP_ACK)) {
                s->con |= status;
            }
        }
        wl83_core_set_dcp_irq(s->irq_cpu,
                             (s->con & (irq_mode | DCP_DONE)) ==
                             (irq_mode | DCP_DONE));
        break;
    case DCP_ADR:
        s->adr = value;
        break;
    case DCP_DATL:
        s->datl = value;
        break;
    case DCP_DATH:
        s->dath = value;
        break;
    default:
        g_assert_not_reached();
    }
    return MEMTX_OK;
}

static const MemoryRegionOps dcp_ops = {
    .read = dcp_read,
    .write_with_attrs = dcp_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void dcp_reset(void *opaque)
{
    WL83DCP *s = opaque;

    s->con = s->adr = s->datl = s->dath = 0;
    wl83_core_set_dcp_irq(s->irq_cpu, false);
}

void wl83_dcp_init(CPUState *irq_cpu, hwaddr ram_base, hwaddr ram_size,
                   hwaddr code_base, hwaddr code_size,
                   hwaddr video_base, hwaddr video_size,
                   hwaddr sdram_base, hwaddr sdram_dma_base,
                   hwaddr sdram_size)
{
    WL83DCP *s = g_new0(WL83DCP, 1);

    s->irq_cpu = irq_cpu;
    s->ram_base = ram_base;
    s->ram_size = ram_size;
    s->code_base = code_base;
    s->code_size = code_size;
    s->video_base = video_base;
    s->video_size = video_size;
    s->sdram_base = sdram_base;
    s->sdram_dma_base = sdram_dma_base;
    s->sdram_size = sdram_size;
    memory_region_init_io(&s->iomem, NULL, &dcp_ops, s, "wl83-dcp", 16);
    memory_region_add_subregion(get_system_memory(), DCP_BASE, &s->iomem);
    qemu_register_reset(dcp_reset, s);
}
