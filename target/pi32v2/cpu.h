/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PI32V2_CPU_H
#define PI32V2_CPU_H

#include "hw/core/cpu.h"

#define TYPE_PI32V2_CPU "pi32v2-cpu"
#define TYPE_PI32V2_R3_CPU "r3-" TYPE_PI32V2_CPU
#define CPU_RESOLVING_TYPE TYPE_PI32V2_CPU
OBJECT_DECLARE_CPU_TYPE(PI32V2CPU, PI32V2CPUClass, PI32V2_CPU)

enum {
    PI32V2_NUM_REGS = 16,
    PI32V2_FLAG_V = 1,
    PI32V2_FLAG_C = 2,
    PI32V2_FLAG_Z = 4,
    PI32V2_FLAG_N = 8,
    PI32V2_FLAGS = 15,
    PI32V2_ICFG_IRQ_ENABLE = 1 << 9,
    PI32V2_ICFG_GATES = 3 << 8,
    PI32V2_IF_ELSE_BITS = 2,
};

typedef enum PI32V2IdleHold {
    PI32V2_IDLE_HOLD_NONE,
    PI32V2_IDLE_HOLD_ARMED,
    PI32V2_IDLE_HOLD_ACTIVE,
} PI32V2IdleHold;

struct CPUArchState {
    uint32_t regs[PI32V2_NUM_REGS];
    uint32_t sp;
    uint32_t pc;
    uint32_t rets;
    uint32_t flags;
    uint32_t ssp;
    uint32_t usp;
    uint32_t icfg;
    uint32_t cnum;
    uint32_t if_state;  /* Remaining then units above the two else-count bits. */
    uint32_t reti;
    uint32_t irq_saved_gates;
    bool in_irq;
    bool task_stack_active;
};

struct ArchCPU {
    CPUState parent_obj;
    CPUArchState env;
    int (*pending_irq)(void *opaque);
    bool (*idle_wake_pending)(void *opaque);
    void *irq_opaque;
    uint32_t vector_base;
    int *lock_owner;
    PI32V2IdleHold idle_hold;
};

struct PI32V2CPUClass {
    CPUClass parent_class;
    DeviceRealize parent_realize;
    ResettablePhases parent_phases;
};

void pi32v2_tcg_init(void);
void pi32v2_translate_code(CPUState *cs, TranslationBlock *tb,
                           int *max_insns, vaddr pc, void *host_pc);

#endif
