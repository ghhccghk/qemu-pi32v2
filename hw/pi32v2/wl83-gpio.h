/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_GPIO_H
#define WL83_GPIO_H

#include "hw/core/irq.h"

void wl83_gpio_init(qemu_irq flash_cs);

#endif
