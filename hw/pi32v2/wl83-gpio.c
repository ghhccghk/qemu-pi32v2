/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-gpio.h"

typedef struct WL83GPIORegister {
    MemoryRegion iomem;
    uint32_t words[12];
    qemu_irq flash_cs;
} WL83GPIORegister;

static uint64_t wl83_gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83GPIORegister *reg = opaque;

    return reg->words[addr / sizeof(uint32_t)];
}

static void wl83_gpio_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    WL83GPIORegister *reg = opaque;

    reg->words[addr / sizeof(uint32_t)] = value;
    if (reg->flash_cs && addr <= 4) {
        /* PORTTZ.DIR bit 0 is clear when its OUT bit drives CS. */
        qemu_set_irq(reg->flash_cs, (reg->words[0] | reg->words[1]) & 1);
    }
}

static const MemoryRegionOps wl83_gpio_ops = {
    .read = wl83_gpio_read,
    .write = wl83_gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_gpio_reset(void *opaque)
{
    WL83GPIORegister *reg = opaque;

    memset(reg->words, 0, sizeof(reg->words));
    qemu_irq_raise(reg->flash_cs);
}

void wl83_gpio_init(qemu_irq flash_cs)
{
    static const struct {
        hwaddr address;
        unsigned size;
        const char *name;
    } registers[] = {
        /* WL83.h: OUT through SPL, plus CON for the USB banks. */
        { 0x00fc7104, 0x2c, "wl83-porta" },
        { 0x00fc7204, 0x2c, "wl83-portb" },
        { 0x00fc7304, 0x2c, "wl83-portc" },
        { 0x00fc7404, 0x2c, "wl83-portd" },
        { 0x00fc7504, 0x2c, "wl83-porte" },
        { 0x00fe0228, 0x2c, "wl83-portf" },
        { 0x00fc7c04, 0x30, "wl83-portfusb" },
        { 0x00fc7d04, 0x30, "wl83-porthusb" },
        { 0x00fc6818, 4, "wl83-omap.pa6" },
        { 0x00fc68bc, 4, "wl83-omap.pd1" },
        { 0x00fc6c84, 4, "wl83-imap.uart1-rx" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(registers); i++) {
        WL83GPIORegister *reg = g_new0(WL83GPIORegister, 1);

        if (registers[i].address == 0x00fe0228) {
            reg->flash_cs = flash_cs;
        }
        memory_region_init_io(&reg->iomem, NULL, &wl83_gpio_ops, reg,
                              registers[i].name, registers[i].size);
        memory_region_add_subregion(get_system_memory(), registers[i].address,
                                    &reg->iomem);
        qemu_register_reset(wl83_gpio_reset, reg);
    }
}
