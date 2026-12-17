/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-pwm.h"

#define WL83_MCPWM_BASE 0x00fc3800
#define WL83_MCPWM_SIZE 0xe8

typedef struct WL83PWM {
    MemoryRegion iomem;
    uint8_t regs[WL83_MCPWM_SIZE];
} WL83PWM;

static uint64_t wl83_pwm_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83PWM *s = opaque;
    uint64_t value = 0;

    memcpy(&value, s->regs + addr, size);
    value = le64_to_cpu(value);
    qemu_log_mask(LOG_UNIMP, "wl83-mcpwm: read +0x%" HWADDR_PRIx
                  " size %u = 0x%" PRIx64 " (register storage only)\n",
                  addr, size, value);
    return value;
}

static void wl83_pwm_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    WL83PWM *s = opaque;
    uint64_t little = cpu_to_le64(value);

    memcpy(s->regs + addr, &little, size);
    qemu_log_mask(LOG_UNIMP, "wl83-mcpwm: write +0x%" HWADDR_PRIx
                  " size %u = 0x%" PRIx64 " (register storage only)\n",
                  addr, size, value);
}

static bool wl83_pwm_accepts(void *opaque, hwaddr addr, unsigned size,
                             bool is_write, MemTxAttrs attrs)
{
    /* The test ROM clears bytes; the SDK driver accesses aligned words. */
    return size == 1 || size == 4;
}

static const MemoryRegionOps wl83_pwm_ops = {
    .read = wl83_pwm_read,
    .write = wl83_pwm_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .accepts = wl83_pwm_accepts,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void wl83_pwm_reset(void *opaque)
{
    WL83PWM *s = opaque;

    memset(s->regs, 0, sizeof(s->regs));
}

void wl83_pwm_init(void)
{
    WL83PWM *s = g_new0(WL83PWM, 1);

    memory_region_init_io(&s->iomem, NULL, &wl83_pwm_ops, s,
                          "wl83-mcpwm", sizeof(s->regs));
    memory_region_add_subregion(get_system_memory(), WL83_MCPWM_BASE,
                                &s->iomem);
    qemu_register_reset(wl83_pwm_reset, s);
}
