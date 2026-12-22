/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "ui/console.h"
#include "hw/display/framebuffer.h"
#include "wl83-core.h"
#include "wl83-dmm.h"
#include "trace/trace-hw_pi32v2.h"

enum {
    DMM_BASE = 0x00f4b000,
    DMM_CON = 0x00,
    DMM_IN_CON1 = 0x04,
    DMM_STRIDE = 0x08,
    DMM_FB = 0x0c,
    DMM_CCM2_CON3 = 0x4c,
    DMM_LUT_R_PTR = 0x50,
    DMM_LUT_R_DAT = 0x54,
    DMM_LUT_G_DAT = 0x5c,
    DMM_LUT_B_DAT = 0x64,
    DMM_TEST_CON = 0x68,
    DMM_OUT_CON4 = 0x6c,
    DMM_REGS_SIZE = 0x70,
    DMM_ENABLE = BIT(0),
    DMM_SFR_IE = BIT(2),
    DMM_FIFO_IE = BIT(3),
    DMM_FIFO_ACK = BIT(8),
    DMM_FIFO_PENDING = BIT(13),
    DMM_CON_CONFIG = 0x073d0000,
};

#define TYPE_WL83_DMM "wl83-dmm"
OBJECT_DECLARE_SIMPLE_TYPE(WL83DMM, WL83_DMM)

struct WL83DMM {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    MemoryRegion dsi[6];
    uint8_t dsi_regs[0x11c];
    uint32_t regs[DMM_REGS_SIZE / 4];
    CPUState *cpus[2];
    hwaddr dma_base;
    uint64_t ram_size;
    bool display;
    uint32_t width, height, refresh_hz;
    QemuConsole *console;
    QEMUTimer *frame_timer;
    qemu_irq scanout;
    MemoryRegionSection fb;
    uint32_t mapped_addr;
    unsigned mapped_stride;
    bool invalidate;
    bool pending;
};

static void dmm_set_pending(WL83DMM *s, bool pending)
{
    s->pending = pending;
    for (unsigned i = 0; i < ARRAY_SIZE(s->cpus); i++) {
        if (s->cpus[i]) {
            wl83_core_set_dmm_irq(s->cpus[i], pending &&
                                (s->regs[DMM_CON / 4] & DMM_FIFO_IE));
        }
    }
}

static void dmm_draw_line(void *opaque, uint8_t *dest, const uint8_t *src,
                          int width, int dest_step)
{
    for (int x = 0; x < width; x++, src += 2, dest += dest_step) {
        uint16_t pixel = lduw_le_p(src);
        unsigned r = pixel >> 11;
        unsigned g = (pixel >> 5) & 63;
        unsigned b = pixel & 31;

        stl_he_p(dest, ((r << 3 | r >> 2) << 16) |
                      ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2));
    }
}

static void dmm_unmap_fb(WL83DMM *s)
{
    if (s->fb.mr) {
        memory_region_set_log(s->fb.mr, false, DIRTY_MEMORY_VGA);
        memory_region_unref(s->fb.mr);
        s->fb = (MemoryRegionSection) { 0 };
    }
    s->mapped_addr = 0;
    s->mapped_stride = 0;
}

static void dmm_blank(WL83DMM *s)
{
    DisplaySurface *surface = qemu_console_surface(s->console);

    dmm_unmap_fb(s);
    memset(surface_data(surface), 0, surface_stride(surface) * s->height);
    qemu_console_update_full(s->console);
}

static unsigned dmm_stride(WL83DMM *s)
{
    return s->regs[DMM_STRIDE / 4] ?: s->width * 2;
}

static bool dmm_update(void *opaque)
{
    WL83DMM *s = opaque;
    uint32_t addr = s->regs[DMM_FB / 4];
    unsigned stride = dmm_stride(s);
    DisplaySurface *surface;
    int first = 0, last;

    if (!(s->regs[DMM_CON / 4] & DMM_ENABLE) || !addr) {
        if (s->mapped_addr) {
            dmm_blank(s);
        }
        return true;
    }
    if (addr != s->mapped_addr || stride != s->mapped_stride) {
        framebuffer_update_memory_section(&s->fb, get_system_memory(), addr,
                                          s->height, stride);
        s->mapped_addr = addr;
        s->mapped_stride = stride;
        s->invalidate = true;
    }
    surface = qemu_console_surface(s->console);
    framebuffer_update_display(surface, &s->fb, s->width, s->height, stride,
                               surface_stride(surface), 4, s->invalidate,
                               dmm_draw_line, NULL, &first, &last);
    s->invalidate = false;
    if (first >= 0) {
        qemu_console_update(s->console, 0, first, s->width, last - first + 1);
    }
    return true;
}

static void dmm_invalidate(void *opaque)
{
    WL83DMM *s = opaque;

    s->invalidate = true;
}

static const GraphicHwOps dmm_gfx_ops = {
    .invalidate = dmm_invalidate,
    .gfx_update = dmm_update,
};

static void dmm_schedule_frame(WL83DMM *s)
{
    timer_mod(s->frame_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                             NANOSECONDS_PER_SECOND / s->refresh_hz);
}

static void dmm_frame(void *opaque)
{
    WL83DMM *s = opaque;

    dmm_update(s);
    if (s->mapped_addr) {
        qemu_irq_raise(s->scanout);
    }
    if (!s->pending) {
        trace_wl83_dmm_frame(s->regs[DMM_FB / 4]);
        dmm_set_pending(s, true);
    }
    dmm_schedule_frame(s);
}

static bool dmm_valid_fb(WL83DMM *s, uint32_t addr, unsigned stride)
{
    uint64_t length = (uint64_t)stride * s->height;

    if (addr && ((addr & 1) || addr < s->dma_base ||
                 length > s->ram_size ||
                 addr - s->dma_base > s->ram_size - length)) {
        qemu_log_mask(LOG_UNIMP, "wl83-dmm: invalid SDRAM DMA frame address "
                      "0x%08x (span 0x%" PRIx64 ")\n", addr, length);
        return false;
    }
    return true;
}

static bool dmm_valid_size(WL83DMM *s, uint32_t dimensions)
{
    if (dimensions != ((s->height << 16) | s->width)) {
        qemu_log_mask(LOG_UNIMP, "wl83-dmm: invalid input dimensions %ux%u "
                      "(expected %ux%u)\n", dimensions & 0xffff,
                      dimensions >> 16, s->width, s->height);
        return false;
    }
    return true;
}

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
    if (offset == DMM_CON && s->pending) {
        *value |= DMM_FIFO_PENDING;
    }
    return MEMTX_OK;
}

static MemTxResult dmm_control(WL83DMM *s, uint32_t value)
{
    uint32_t previous = s->regs[DMM_CON / 4];
    bool enabled = value & DMM_ENABLE;

    if (enabled && !dmm_valid_size(s, s->regs[DMM_IN_CON1 / 4])) {
        return MEMTX_ERROR;
    }
    s->regs[DMM_CON / 4] = value & ~(DMM_FIFO_ACK | DMM_FIFO_PENDING);
    dmm_set_pending(s, enabled && s->pending && !(value & DMM_FIFO_ACK));
    if (enabled && !(previous & DMM_ENABLE)) {
        dmm_schedule_frame(s);
    } else if (!enabled && (previous & DMM_ENABLE)) {
        timer_del(s->frame_timer);
        dmm_blank(s);
    }
    return MEMTX_OK;
}

static MemTxResult dmm_write(void *opaque, hwaddr offset, uint64_t value,
                            unsigned size, MemTxAttrs attrs)
{
    WL83DMM *s = opaque;

    switch (offset) {
    case DMM_CON:
        if (!s->display && (value & DMM_ENABLE)) {
            qemu_log_mask(LOG_UNIMP, "wl83-dmm: scanout enable is unsupported\n");
            return MEMTX_ERROR;
        }
        if (s->display) {
            uint32_t mask = DMM_CON_CONFIG | DMM_ENABLE | DMM_FIFO_IE |
                            DMM_SFR_IE | DMM_FIFO_PENDING | DMM_FIFO_ACK;

            if (!(value & ~mask)) {
                return dmm_control(s, value);
            }
        } else if (!(value & ~(uint64_t)DMM_CON_CONFIG)) {
            s->regs[offset / 4] = value;
            return MEMTX_OK;
        }
        break;
    case DMM_IN_CON1:
        if (s->display && (s->regs[DMM_CON / 4] & DMM_ENABLE) &&
            !dmm_valid_size(s, value)) {
            return MEMTX_ERROR;
        }
        s->regs[offset / 4] = value;
        return MEMTX_OK;
    case DMM_STRIDE:
        if (s->display && value && (value < s->width * 2 || (value & 1))) {
            qemu_log_mask(LOG_UNIMP, "wl83-dmm: invalid RGB565 stride %" PRIu64
                          "\n", value);
            return MEMTX_ERROR;
        }
        if (s->display &&
            !dmm_valid_fb(s, s->regs[DMM_FB / 4], value ?: s->width * 2)) {
            return MEMTX_ERROR;
        }
        s->regs[offset / 4] = value;
        return MEMTX_OK;
    case DMM_FB:
        if (s->display && !dmm_valid_fb(s, value, dmm_stride(s))) {
            return MEMTX_ERROR;
        }
        s->regs[offset / 4] = value;
        if (s->display) {
            trace_wl83_dmm_buffer((uint32_t)value);
        }
        return MEMTX_OK;
    case DMM_OUT_CON4:
        if (s->display) {
            dmm_set_pending(s, false);
        }
        /* fall through */
    case 0x10 ... DMM_CCM2_CON3:
        s->regs[offset / 4] = value;
        return MEMTX_OK;
    case DMM_LUT_R_PTR ... DMM_TEST_CON:
        /* The SDK clears these during initial configuration. */
        if (!value) {
            return MEMTX_OK;
        }
        /*
         * The pinned SDK uploads an identity ramp. Accept its 8-bit data
         * port writes in preview without applying a LUT to the framebuffer.
         */
        if (s->display && value <= UINT8_MAX &&
            (offset == DMM_LUT_R_DAT || offset == DMM_LUT_G_DAT ||
             offset == DMM_LUT_B_DAT)) {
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

/*
 * Register storage for the SDK's DSI initialization only. A zero interrupt
 * status lets the firmware take its measured BTA timeout path. The PLL,
 * lane reset, command headers and FIFO stores have no electrical effects.
 * PHY_CON0 is already owned by wl83-clock.
 */
static uint64_t dsi_read(void *opaque, hwaddr addr, unsigned size)
{
    return ldn_le_p((uint8_t *)opaque + addr, size);
}

static void dsi_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    stn_le_p((uint8_t *)opaque + addr, size, value);
}

static const MemoryRegionOps dsi_ops = {
    .read = dsi_read,
    .write = dsi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void dmm_reset(DeviceState *dev)
{
    WL83DMM *s = WL83_DMM(dev);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->dsi_regs, 0, sizeof(s->dsi_regs));
    if (s->display) {
        timer_del(s->frame_timer);
        dmm_set_pending(s, false);
        dmm_blank(s);
    }
}

static void dmm_realize(DeviceState *dev, Error **errp)
{
    WL83DMM *s = WL83_DMM(dev);
    static const struct {
        unsigned offset, size;
    } dsi_ranges[] = {
        { 0x00, 4 }, { 0x40, 0x30 }, { 0x80, 0x1c },
        { 0xc0, 8 }, { 0xcc, 0x0c }, { 0x100, 0x1c },
    };

    memory_region_init_io(&s->iomem, OBJECT(s), &dmm_ops, s, "wl83-dmm",
                          DMM_REGS_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
    if (!s->display) {
        return;
    }
    s->console = qemu_graphic_console_create(dev, 0, &dmm_gfx_ops, s);
    qemu_console_resize(s->console, s->width, s->height);
    s->frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dmm_frame, s);
    for (unsigned i = 0; i < ARRAY_SIZE(dsi_ranges); i++) {
        unsigned offset = dsi_ranges[i].offset;

        memory_region_init_io(&s->dsi[i], OBJECT(s), &dsi_ops,
                              s->dsi_regs + offset, "wl83-dsi-preview",
                              dsi_ranges[i].size);
        memory_region_add_subregion(get_system_memory(), 0x00f4c800 + offset,
                                    &s->dsi[i]);
    }
}

static const Property dmm_properties[] = {
    DEFINE_PROP_BOOL("dmm-display", WL83DMM, display, false),
    DEFINE_PROP_UINT32("dmm-width", WL83DMM, width, WL83_DMM_DEFAULT_WIDTH),
    DEFINE_PROP_UINT32("dmm-height", WL83DMM, height, WL83_DMM_DEFAULT_HEIGHT),
    DEFINE_PROP_UINT32("dmm-refresh-hz", WL83DMM, refresh_hz, WL83_DMM_DEFAULT_HZ),
};

static void dmm_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->desc = "AC792N DMM preview";
    dc->user_creatable = false;
    dc->realize = dmm_realize;
    device_class_set_props(dc, dmm_properties);
    device_class_set_legacy_reset(dc, dmm_reset);
}

static const TypeInfo dmm_type = {
    .name = TYPE_WL83_DMM,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(WL83DMM),
    .class_init = dmm_class_init,
};

static void dmm_register_types(void)
{
    type_register_static(&dmm_type);
}
type_init(dmm_register_types)

void wl83_dmm_init(CPUState *cpu0, CPUState *cpu1, hwaddr dma_base,
                  uint64_t ram_size, bool display, unsigned width,
                  unsigned height, unsigned refresh_hz, qemu_irq scanout)
{
    DeviceState *dev = qdev_new(TYPE_WL83_DMM);
    WL83DMM *s = WL83_DMM(dev);

    s->cpus[0] = cpu0;
    s->cpus[1] = cpu1;
    s->dma_base = dma_base;
    s->ram_size = ram_size;
    s->scanout = scanout;
    if (display) {
        dev->id = g_strdup_printf("AC792N DMM %ux%u", width, height);
    }
    qdev_prop_set_bit(dev, "dmm-display", display);
    qdev_prop_set_uint32(dev, "dmm-width", width);
    qdev_prop_set_uint32(dev, "dmm-height", height);
    qdev_prop_set_uint32(dev, "dmm-refresh-hz", refresh_hz);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, DMM_BASE);
}
