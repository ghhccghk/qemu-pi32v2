/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_PI32V2_WL83_GPU_H
#define HW_PI32V2_WL83_GPU_H

#include "exec/hwaddr.h"
#include "qemu/typedefs.h"

void wl83_gpu_init(CPUState *cpu, hwaddr ram0_base, hwaddr ram0_size,
                   hwaddr sdram_dma_base, hwaddr sdram_size);

#endif
