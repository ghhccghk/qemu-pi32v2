/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_SPITZ_H
#define WL83_SPITZ_H

#include "hw/core/irq.h"

qemu_irq wl83_spitz_init(DeviceState **flash_device);

#endif
