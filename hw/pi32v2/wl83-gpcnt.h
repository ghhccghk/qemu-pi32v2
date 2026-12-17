/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_GPCNT_H
#define WL83_GPCNT_H

#include "hw/core/irq.h"

qemu_irq wl83_gpcnt_init(CPUState *cpu);

#endif
