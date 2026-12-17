/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_SPI1_H
#define WL83_SPI1_H

#include "hw/core/irq.h"
#include "system/memory.h"

qemu_irq wl83_spi1_init(CPUState *cpu, hwaddr ram_base, hwaddr ram_size,
                        hwaddr sdram_base, hwaddr sdram_size,
                        Chardev *peer, bool peer_no_cs);

#endif
