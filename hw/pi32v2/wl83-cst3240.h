/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_PI32V2_WL83_CST3240_H
#define HW_PI32V2_WL83_CST3240_H

#include "hw/core/irq.h"

qemu_irq wl83_cst3240_init(DeviceState *iic, qemu_irq pa03, unsigned width,
                          unsigned height, bool swap_xy, bool x_mirror,
                          bool y_mirror, const char *script);

#endif
