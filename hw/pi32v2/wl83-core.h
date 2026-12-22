/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef WL83_CORE_H
#define WL83_CORE_H

void wl83_core_init(CPUState *cpu);
void wl83_sdram_protection_storage_init(void);
qemu_irq wl83_timer5_init(CPUState *cpu0, CPUState *cpu1);
void wl83_core_set_saradc_irq(CPUState *cpu, bool level);
void wl83_core_set_gpcnt_irq(CPUState *cpu, bool level);
void wl83_core_set_pmu_soft_irq(CPUState *cpu, bool level);
void wl83_core_set_uart_irq(CPUState *cpu, unsigned port, bool level);
void wl83_core_set_spi1_irq(CPUState *cpu, bool level);
void wl83_core_set_spi2_irq(CPUState *cpu, bool level);
void wl83_core_set_can_irq(CPUState *cpu, bool level);
void wl83_core_set_ledc_irq(CPUState *cpu, bool level);
void wl83_core_set_dcp_irq(CPUState *cpu, bool level);
void wl83_core_set_dma2d_irq(CPUState *cpu, bool level);
void wl83_core_set_gpu_irq(CPUState *cpu, bool level);
void wl83_core_set_exti_irq(CPUState *cpu, bool level);
void wl83_core_set_dmm_irq(CPUState *cpu, bool level);

#endif
