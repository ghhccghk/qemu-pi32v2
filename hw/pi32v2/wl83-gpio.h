/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_GPIO_H
#define WL83_GPIO_H

#include "hw/core/irq.h"

typedef struct WL83GPIOInputs WL83GPIOInputs;

typedef enum WL83GPIOIIC {
    WL83_GPIO_IIC_OFF,
    WL83_GPIO_IIC_PA06_PA07,
    WL83_GPIO_IIC_PB04_PB02,
} WL83GPIOIIC;

void wl83_gpio_init(WL83GPIOInputs *inputs, qemu_irq flash_cs, qemu_irq spi1_cs,
                    unsigned spi1_cs_pin, bool spi2_enabled);
WL83GPIOInputs *wl83_gpio_inputs_init(qemu_irq timer5_cap, qemu_irq gpcnt_cap,
                                     bool configured,
                                     uint32_t porta, uint32_t portc,
                                     DeviceState *iic, WL83GPIOIIC gpio_iic);
void wl83_gpio_porte_init(WL83GPIOInputs *s, uint32_t levels);
void wl83_gpio_inputs_set(WL83GPIOInputs *s, uint32_t porta, uint32_t portc);
qemu_irq wl83_gpio_preview_exti_init(WL83GPIOInputs *s, CPUState *cpu0,
                                    CPUState *cpu1);
void wl83_gpio_sd0a_init(WL83GPIOInputs *s, uint32_t pd7_out, uint32_t sdc_iomc0,
                       uint32_t portd);

#endif
