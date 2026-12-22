/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HW_PI32V2_WL83_DMM_H
#define HW_PI32V2_WL83_DMM_H

#define WL83_DMM_DEFAULT_WIDTH 480
#define WL83_DMM_DEFAULT_HEIGHT 800
#define WL83_DMM_DEFAULT_HZ 60
#define WL83_DMM_MAX_DIMENSION 4096

void wl83_dmm_init(CPUState *cpu0, CPUState *cpu1, hwaddr dma_base,
                  uint64_t ram_size, bool display, unsigned width,
                  unsigned height, unsigned refresh_hz, qemu_irq scanout);

#endif
