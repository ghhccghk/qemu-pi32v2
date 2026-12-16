/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_DCP_H
#define WL83_DCP_H

#include "system/memory.h"

void wl83_dcp_init(CPUState *irq_cpu, hwaddr ram_base, hwaddr ram_size,
                   hwaddr code_base, hwaddr code_size,
                   hwaddr video_base, hwaddr video_size,
                   hwaddr sdram_base, hwaddr sdram_dma_base,
                   hwaddr sdram_size);

#endif
