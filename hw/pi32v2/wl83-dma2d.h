/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_PI32V2_WL83_DMA2D_H
#define HW_PI32V2_WL83_DMA2D_H

#include "system/memory.h"

void wl83_dma2d_init(CPUState *cpu, hwaddr ram0_base, hwaddr ram0_size,
                     hwaddr sdram_dma_base, hwaddr sdram_size);

#endif
