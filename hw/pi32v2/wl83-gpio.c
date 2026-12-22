/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "hw/i2c/bitbang_i2c.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "wl83-core.h"
#include "wl83-gpio.h"
#include "trace/trace-hw_pi32v2.h"

typedef struct WL83GPIOIICBus {
    bitbang_i2c_interface bitbang;
    hwaddr port;
    uint32_t scl, sda;
} WL83GPIOIICBus;

typedef struct WL83GPIORegister {
    MemoryRegion iomem;
    uint32_t words[12];
    qemu_irq flash_cs;
    uint32_t cs_mask;
    WL83GPIOIICBus *iic;
} WL83GPIORegister;

typedef struct WL83GPIOInput {
    MemoryRegion iomem;
    uint32_t levels;
    WL83GPIOIICBus *iic;
} WL83GPIOInput;

#define WL83_GP_ICH_COUNT 12
#define WL83_ICH_IOMC1 0x00fc7030
#define WL83_ICH_IOMC3 0x00fc7038
#define WL83_GP_ICH0 0x00fc6c00
#define WL83_WAKEUP_BASE 0x00fc7000
#define WL83_WAKEUP_PA03 BIT(16)
#define WL83_PA03 BIT(3)

struct WL83GPIOInputs {
    WL83GPIOInput porta, portb, portc;
    WL83GPIOInput portd, porte;
    WL83GPIOIICBus iic;
    MemoryRegion pfi_iomem, iomc1_iomem, iomc3_iomem;
    MemoryRegion pd7_out_iomem, sdc_iomc_iomem;
    qemu_irq timer5_cap, gpcnt_cap;
    uint32_t pfi[WL83_GP_ICH_COUNT];
    uint32_t iomc1, iomc3;
    uint32_t pd7_out, sdc_iomc0;
    uint32_t pd7_out_initial, sdc_iomc0_initial;
    MemoryRegion wakeup_iomem;
    CPUState *exti_cpus[2];
    uint32_t wakeup[2];
    uint32_t exti_pending;
};

static uint64_t wl83_gpio_input_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83GPIOInput *input = opaque;
    WL83GPIOIICBus *iic = input->iic;
    uint32_t levels = input->levels;

    if (iic) {
        levels &= ~(iic->scl | iic->sda);
        if (iic->bitbang.last_clock) {
            levels |= iic->scl;
        }
        if (iic->bitbang.last_data && iic->bitbang.device_out) {
            levels |= iic->sda;
        }
    }
    return levels;
}

static bool wl83_gpio_input_accepts(void *opaque, hwaddr addr, unsigned size,
                                    bool is_write, MemTxAttrs attrs)
{
    return !is_write;
}

static const MemoryRegionOps wl83_gpio_input_ops = {
    .read = wl83_gpio_input_read,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
        .accepts = wl83_gpio_input_accepts,
    },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_gpio_input_init(WL83GPIOInput *input, hwaddr address,
                                 const char *name, uint32_t levels)
{
    input->levels = levels;
    memory_region_init_io(&input->iomem, NULL, &wl83_gpio_input_ops, input,
                          name, sizeof(input->levels));
    memory_region_add_subregion(get_system_memory(), address, &input->iomem);
}

void wl83_gpio_porte_init(WL83GPIOInputs *s, uint32_t levels)
{
    wl83_gpio_input_init(&s->porte, 0x00fc7500, "wl83-porte.in", levels);
}

static uint64_t wl83_gpio_route_read(void *opaque, hwaddr addr, unsigned size)
{
    const uint32_t *regs = opaque;

    return regs[addr / 4];
}

static void wl83_gpio_route_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size)
{
    uint32_t *regs = opaque;

    regs[addr / 4] = value;
}

static const MemoryRegionOps wl83_gpio_route_ops = {
    .read = wl83_gpio_route_read,
    .write = wl83_gpio_route_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_gpio_sd0a_reset(void *opaque)
{
    WL83GPIOInputs *s = opaque;

    s->pd7_out = s->pd7_out_initial;
    s->sdc_iomc0 = s->sdc_iomc0_initial;
}

void wl83_gpio_sd0a_init(WL83GPIOInputs *s, uint32_t pd7_out, uint32_t sdc_iomc0,
                       uint32_t portd)
{
    MemoryRegion *memory = get_system_memory();

    s->pd7_out_initial = pd7_out;
    s->sdc_iomc0_initial = sdc_iomc0;
    wl83_gpio_sd0a_reset(s);
    memory_region_init_io(&s->pd7_out_iomem, NULL, &wl83_gpio_route_ops,
                          &s->pd7_out, "wl83-omap.pd7", 4);
    memory_region_add_subregion(memory, 0x00fc68d4, &s->pd7_out_iomem);
    memory_region_init_io(&s->sdc_iomc_iomem, NULL, &wl83_gpio_route_ops,
                          &s->sdc_iomc0, "wl83-sdc-iomc0", 4);
    memory_region_add_subregion(memory, 0x00fc7018, &s->sdc_iomc_iomem);
    wl83_gpio_input_init(&s->portd, 0x00fc7400, "wl83-portd.in", portd);
    qemu_register_reset(wl83_gpio_sd0a_reset, s);
}

static void wl83_gpio_route_reset(void *opaque)
{
    WL83GPIOInputs *s = opaque;

    s->iomc1 = 0;
    s->iomc3 = 0;
    memset(s->pfi, 0, sizeof(s->pfi));
}

WL83GPIOInputs *wl83_gpio_inputs_init(qemu_irq timer5_cap, qemu_irq gpcnt_cap,
                                     bool configured,
                                     uint32_t porta, uint32_t portc,
                                     DeviceState *iic, WL83GPIOIIC gpio_iic)
{
    WL83GPIOInputs *s = g_new0(WL83GPIOInputs, 1);
    MemoryRegion *memory = get_system_memory();

    s->timer5_cap = timer5_cap;
    s->gpcnt_cap = gpcnt_cap;
    memory_region_init_io(&s->pfi_iomem, NULL, &wl83_gpio_route_ops, s->pfi,
                          "wl83-gp-ich", sizeof(s->pfi));
    memory_region_add_subregion(memory, WL83_GP_ICH0, &s->pfi_iomem);
    memory_region_init_io(&s->iomc1_iomem, NULL, &wl83_gpio_route_ops, &s->iomc1,
                          "wl83-ich-iomc1", sizeof(s->iomc1));
    memory_region_add_subregion(memory, WL83_ICH_IOMC1, &s->iomc1_iomem);
    memory_region_init_io(&s->iomc3_iomem, NULL, &wl83_gpio_route_ops, &s->iomc3,
                          "wl83-ich.iomc3", sizeof(s->iomc3));
    memory_region_add_subregion(memory, WL83_ICH_IOMC3, &s->iomc3_iomem);
    qemu_register_reset(wl83_gpio_route_reset, s);

    if (configured || gpio_iic == WL83_GPIO_IIC_PA06_PA07) {
        wl83_gpio_input_init(&s->porta, 0x00fc7100, "wl83-porta.in", porta);
    }
    if (configured) {
        wl83_gpio_input_init(&s->portc, 0x00fc7300, "wl83-portc.in", portc);
    }
    switch (gpio_iic) {
    case WL83_GPIO_IIC_PA06_PA07:
        s->iic.port = 0x00fc7100;
        s->iic.scl = BIT(6);
        s->iic.sda = BIT(7);
        s->porta.iic = &s->iic;
        break;
    case WL83_GPIO_IIC_PB04_PB02:
        wl83_gpio_input_init(&s->portb, 0x00fc7200, "wl83-portb.in", 0);
        s->iic.port = 0x00fc7200;
        s->iic.scl = BIT(4);
        s->iic.sda = BIT(2);
        s->portb.iic = &s->iic;
        break;
    case WL83_GPIO_IIC_OFF:
        return s;
    }
    bitbang_i2c_init(&s->iic.bitbang, i2c_init_bus(iic, "wl83-gpio-iic"));
    return s;
}

static void wl83_gpio_capture_edge(WL83GPIOInputs *s, unsigned channel,
                                   uint32_t changes, qemu_irq capture)
{
    unsigned pin;

    if (channel >= ARRAY_SIZE(s->pfi)) {
        return;
    }
    pin = s->pfi[channel];
    /* The SDK's GPIO input map assigns selectors 1 through 16 to PORTA. */
    if (pin >= 1 && pin <= 16 && (changes & BIT(pin - 1))) {
        qemu_set_irq(capture, !!(s->porta.levels & BIT(pin - 1)));
    }
}

void wl83_gpio_inputs_set(WL83GPIOInputs *s, uint32_t porta, uint32_t portc)
{
    if (s->exti_cpus[0]) {
        porta = (porta & ~WL83_PA03) | (s->porta.levels & WL83_PA03);
    }
    uint32_t changes = s->porta.levels ^ porta;

    s->porta.levels = porta;
    s->portc.levels = portc;
    wl83_gpio_capture_edge(s, extract32(s->iomc1, 25, 5), changes, s->timer5_cap);
    wl83_gpio_capture_edge(s, extract32(s->iomc3, 20, 5), changes, s->gpcnt_cap);
}

static void wl83_gpio_exti_pending(WL83GPIOInputs *s, uint32_t pending)
{
    s->exti_pending = pending;
    for (unsigned i = 0; i < ARRAY_SIZE(s->exti_cpus); i++) {
        if (s->exti_cpus[i]) {
            wl83_core_set_exti_irq(s->exti_cpus[i], pending != 0);
        }
    }
}

static void wl83_gpio_pa03(void *opaque, int n, int level)
{
    WL83GPIOInputs *s = opaque;
    bool high = s->porta.levels & WL83_PA03;
    uint32_t porta = (s->porta.levels & ~WL83_PA03) |
                    (level ? WL83_PA03 : 0);
    uint32_t changes = porta ^ s->porta.levels;

    s->porta.levels = porta;
    wl83_gpio_capture_edge(s, extract32(s->iomc1, 25, 5), changes, s->timer5_cap);
    wl83_gpio_capture_edge(s, extract32(s->iomc3, 20, 5), changes, s->gpcnt_cap);
    if (changes) {
        trace_wl83_pa03(level);
    }
    if (high && !level && s->pfi[0] == 4 &&
        (s->wakeup[0] & s->wakeup[1] & WL83_WAKEUP_PA03)) {
        wl83_gpio_exti_pending(s, WL83_WAKEUP_PA03);
    } else if (level && s->exti_pending) {
        wl83_gpio_exti_pending(s, 0);
    }
}

static uint64_t wl83_wakeup_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83GPIOInputs *s = opaque;

    if (addr < 8) {
        return s->wakeup[addr / 4];
    }
    return addr == 12 ? s->exti_pending : 0;
}

static void wl83_wakeup_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    WL83GPIOInputs *s = opaque;

    if (addr < 8) {
        s->wakeup[addr / 4] = value;
        wl83_gpio_exti_pending(s, s->exti_pending & s->wakeup[0]);
    } else if (addr == 8) {
        wl83_gpio_exti_pending(s, s->exti_pending & ~value);
    }
}

static const MemoryRegionOps wl83_wakeup_ops = {
    .read = wl83_wakeup_read,
    .write = wl83_wakeup_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void wl83_gpio_exti_reset(void *opaque)
{
    WL83GPIOInputs *s = opaque;

    memset(s->wakeup, 0, sizeof(s->wakeup));
    wl83_gpio_exti_pending(s, 0);
    s->porta.levels |= WL83_PA03;
}

qemu_irq wl83_gpio_preview_exti_init(WL83GPIOInputs *s, CPUState *cpu0,
                                    CPUState *cpu1)
{
    s->exti_cpus[0] = cpu0;
    s->exti_cpus[1] = cpu1;
    if (!memory_region_size(&s->porta.iomem)) {
        wl83_gpio_input_init(&s->porta, 0x00fc7100, "wl83-porta.in",
                             s->porta.levels);
    }
    memory_region_init_io(&s->wakeup_iomem, NULL, &wl83_wakeup_ops, s,
                          "wl83-wakeup-preview", 16);
    memory_region_add_subregion(get_system_memory(), WL83_WAKEUP_BASE,
                                &s->wakeup_iomem);
    qemu_register_reset(wl83_gpio_exti_reset, s);
    wl83_gpio_exti_reset(s);
    return qemu_allocate_irq(wl83_gpio_pa03, s, 0);
}

static uint64_t wl83_gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    WL83GPIORegister *reg = opaque;

    return reg->words[addr / sizeof(uint32_t)];
}

static void wl83_gpio_iic_update(WL83GPIOIICBus *iic, uint32_t levels)
{
    bitbang_i2c_interface *bb = &iic->bitbang;
    int scl = !!(levels & iic->scl);
    int sda = !!(levels & iic->sda);

    /* Apply a falling clock before data, and a rising clock after data. */
    if (!scl && bb->last_clock) {
        bitbang_i2c_set(bb, BITBANG_I2C_SCL, 0);
    }
    if (sda != bb->last_data) {
        bitbang_i2c_set(bb, BITBANG_I2C_SDA, sda);
    }
    if (scl && !bb->last_clock) {
        bitbang_i2c_set(bb, BITBANG_I2C_SCL, 1);
    }
}

static void wl83_gpio_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    WL83GPIORegister *reg = opaque;

    reg->words[addr / sizeof(uint32_t)] = value;
    if (reg->flash_cs && addr <= 4) {
        /* DIR is clear when the corresponding OUT bit drives CS. */
        qemu_set_irq(reg->flash_cs,
                     !!((reg->words[0] | reg->words[1]) & reg->cs_mask));
    }
    if (reg->iic && addr <= 4) {
        /* A pin configured as an input is released to the bus pull-up. */
        wl83_gpio_iic_update(reg->iic, reg->words[0] | reg->words[1]);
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
    if (reg->iic) {
        bitbang_i2c_interface *bb = &reg->iic->bitbang;
        I2CBus *bus = bb->bus;

        i2c_end_transfer(bus);
        *bb = (bitbang_i2c_interface) { .current_addr = -1 };
        bitbang_i2c_init(bb, bus);
        /* Release both pins on the opt-in bus. */
        reg->words[1] = reg->iic->scl | reg->iic->sda;
    }
}

void wl83_gpio_init(WL83GPIOInputs *inputs, qemu_irq flash_cs, qemu_irq spi1_cs,
                    unsigned spi1_cs_pin, bool spi2_enabled)
{
    static const struct {
        hwaddr address;
        unsigned size;
        const char *name;
        unsigned spi_port;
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
        { 0x00fc6804, 4, "wl83-omap.pa1" },
        { 0x00fc6808, 4, "wl83-omap.pa2" },
        { 0x00fc6818, 4, "wl83-omap.pa6" },
        { 0x00fc6820, 4, "wl83-omap.pa8" },
        { 0x00fc6828, 4, "wl83-omap.pa10" },
        { 0x00fc6884, 4, "wl83-omap.pc1" },
        { 0x00fc6888, 4, "wl83-omap.pc2" },
        { 0x00fc68bc, 4, "wl83-omap.pd1" },
        { 0x00fc6c30, 4, "wl83-imap.can-rx" },
        { 0x00fc6c68, 4, "wl83-imap.iic0-scl" },
        { 0x00fc6c6c, 4, "wl83-imap.iic0-sda" },
        { 0x00fc6c70, 4, "wl83-imap.iic1-scl" },
        { 0x00fc6c74, 4, "wl83-imap.iic1-sda" },
        { 0x00fc6c78, 4, "wl83-imap.iic2-scl" },
        { 0x00fc6c7c, 4, "wl83-imap.iic2-sda" },
        { 0x00fc6c84, 4, "wl83-imap.uart1-rx" },
        { 0x00fc6c88, 4, "wl83-imap.uart2-rx" },
        { 0x00fc6810, 4, "wl83-omap.pa4" },
        { 0x00fc6814, 4, "wl83-omap.pa5" },
        { 0x00fc6914, 4, "wl83-omap.pe7" },
        { 0x00fc6918, 4, "wl83-omap.pe8" },
        { 0x00fc692c, 4, "wl83-omap.pe13" },
        { 0x00fc6930, 4, "wl83-omap.pe14" },
        { 0x00fc6c48, 4, "wl83-imap.spi1-clk", 1 },
        { 0x00fc6c4c, 4, "wl83-imap.spi1-da0", 1 },
        { 0x00fc6c50, 4, "wl83-imap.spi1-da1", 1 },
        { 0x00fc6c5c, 4, "wl83-imap.spi2-clk", 2 },
        { 0x00fc6c60, 4, "wl83-imap.spi2-da0", 2 },
        { 0x00fc6c64, 4, "wl83-imap.spi2-da1", 2 },
    };

    for (size_t i = 0; i < ARRAY_SIZE(registers); i++) {
        WL83GPIORegister *reg;

        if ((registers[i].spi_port == 1 && !spi1_cs) ||
            (registers[i].spi_port == 2 && !spi2_enabled)) {
            continue;
        }
        reg = g_new0(WL83GPIORegister, 1);

        if (registers[i].address == 0x00fe0228) {
            reg->flash_cs = flash_cs;
            reg->cs_mask = BIT(0);
        } else if (registers[i].address == 0x00fc7104) {
            reg->flash_cs = spi1_cs;
            reg->cs_mask = BIT(spi1_cs_pin);
        }
        if (registers[i].address == inputs->iic.port + 4) {
            reg->iic = &inputs->iic;
        }
        memory_region_init_io(&reg->iomem, NULL, &wl83_gpio_ops, reg,
                              registers[i].name, registers[i].size);
        memory_region_add_subregion(get_system_memory(), registers[i].address,
                                    &reg->iomem);
        qemu_register_reset(wl83_gpio_reset, reg);
    }
}
