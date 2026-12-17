/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_GPIO_H
#define WL83_GPIO_H

#include "hw/core/irq.h"

void wl83_gpio_init(qemu_irq flash_cs, qemu_irq spi1_cs, unsigned spi1_cs_pin,
                    bool spi2_enabled);
typedef struct WL83GPIOInputs WL83GPIOInputs;

WL83GPIOInputs *wl83_gpio_inputs_init(qemu_irq timer5_cap, bool configured,
                                    uint32_t porta, uint32_t portc);
void wl83_gpio_inputs_set(WL83GPIOInputs *s, uint32_t porta, uint32_t portc);

#endif
