/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qemu/qemu-print.h"
#include "qapi/error.h"
#include "cpu.h"
#include "decode.h"
#include "accel/tcg/cpu-ldst-common.h"
#include "accel/tcg/cpu-loop.h"
#include "exec/cpu-interrupt.h"
#include "exec/cputlb.h"
#include "exec/helper-proto.h"
#include "exec/page-protection.h"
#include "exec/target_page.h"
#include "fpu/softfloat.h"
#include "gdbstub/helpers.h"
#include "hw/core/sysemu-cpu-ops.h"
#include "qemu/main-loop.h"
#include "system/memory.h"
#include "accel/tcg/cpu-ops.h"

static void pi32v2_set_pc(CPUState *cs, vaddr pc)
{
    CPUArchState *env = cpu_env(cs);

    if (env->pc != pc) {
        env->if_state = 0;
        env->pc = pc;
    }
}

static vaddr pi32v2_get_pc(CPUState *cs)
{
    return cpu_env(cs)->pc;
}

static TCGTBCPUState pi32v2_tb_state(CPUState *cs)
{
    CPUArchState *env = cpu_env(cs);

    return (TCGTBCPUState){ .pc = env->pc, .flags = env->if_state };
}

static void pi32v2_restore_state(CPUState *cs, const TranslationBlock *tb,
                                 const uint64_t *data)
{
    cpu_env(cs)->pc = data[0];
}

static void pi32v2_dump_state(CPUState *cs, FILE *f, int flags)
{
    CPUArchState *env = cpu_env(cs);

    qemu_fprintf(f, "PC=%08x SP=%08x RETS=%08x NZCV=%x\n",
                 env->pc, env->sp, env->rets, env->flags);
    qemu_fprintf(f, "SSP=%08x\nICFG=%08x\n", env->ssp, env->icfg);
    for (int i = 0; i < PI32V2_NUM_REGS; i++) {
        qemu_fprintf(f, "R%-2d=%08x%c", i, env->regs[i],
                     i % 4 == 3 ? '\n' : ' ');
    }
}

static uint32_t *pi32v2_debug_reg(CPUArchState *env, int n)
{
    if (n >= 0 && n < PI32V2_NUM_REGS) {
        return &env->regs[n];
    }
    switch (n) {
    case 16:
        return &env->sp;
    case 17:
        return &env->pc;
    case 18:
        return &env->rets;
    case 19:
        return &env->flags;
    case 20:
        return &env->ssp;
    default:
        return NULL;
    }
}

static int pi32v2_gdb_read(CPUState *cs, GByteArray *buf, int n)
{
    uint32_t *reg = pi32v2_debug_reg(cpu_env(cs), n);

    return reg ? gdb_get_reg32(buf, *reg) : 0;
}

static int pi32v2_gdb_write(CPUState *cs, uint8_t *buf, int n)
{
    CPUArchState *env = cpu_env(cs);
    uint32_t *reg = pi32v2_debug_reg(env, n);

    if (!reg) {
        return 0;
    }
    if (reg == &env->pc) {
        pi32v2_set_pc(cs, ldl_le_p(buf));
    } else {
        *reg = ldl_le_p(buf);
    }
    if (reg == &env->flags) {
        *reg &= PI32V2_FLAGS;
    }
    return sizeof(*reg);
}

static bool pi32v2_has_work(CPUState *cs)
{
    CPUArchState *env = cpu_env(cs);

    return qatomic_read(&PI32V2_CPU(cs)->idle_hold) != PI32V2_IDLE_HOLD_ACTIVE &&
           (cs->interrupt_request & CPU_INTERRUPT_HARD) &&
           (env->icfg & PI32V2_ICFG_GATES) == PI32V2_ICFG_GATES && !env->in_irq;
}

uint32_t HELPER(pi32v2_fp32)(uint32_t op, uint32_t left, uint32_t right)
{
    static const FloatRoundMode signed_rounding[] = {
        [PI32V2_FTOI_EVEN - PI32V2_FTOI_EVEN] = float_round_nearest_even,
        [PI32V2_FTOI_TRUNC - PI32V2_FTOI_EVEN] = float_round_to_zero,
        [PI32V2_FTOI_CEIL - PI32V2_FTOI_EVEN] = float_round_up,
        [PI32V2_FTOI_FLOOR - PI32V2_FTOI_EVEN] = float_round_down,
    };
    float_status status = { 0 };
    float32 result;

    set_float_default_nan_pattern(0x41, &status);
    set_default_nan_mode(true, &status);
    switch (op) {
    case PI32V2_UTOF:
        return uint32_to_float32(left, &status);
    case PI32V2_ITOF:
        return int32_to_float32((int32_t)left, &status);
    case PI32V2_FTOI_EVEN:
    case PI32V2_FTOI_TRUNC:
    case PI32V2_FTOI_CEIL:
    case PI32V2_FTOI_FLOOR:
        /* PI32V2 selects the signed endpoint using the NaN sign bit. */
        if (float32_is_any_nan(left)) {
            return left >> 31 ? INT32_MIN : INT32_MAX;
        }
        return float32_to_int32_scalbn(left,
                                      signed_rounding[op - PI32V2_FTOI_EVEN],
                                      0, &status);
    case PI32V2_FTOU_TRUNC:
        return left >> 31 ? 0 : float32_to_uint32_round_to_zero(left, &status);
    case PI32V2_FTOF_TRUNC:
        set_float_rounding_mode(float_round_to_zero, &status);
        result = float32_round_to_int(left, &status);
        break;
    case PI32V2_FADD:
        result = float32_add(left, right, &status);
        break;
    case PI32V2_FSUB:
        result = float32_sub(left, right, &status);
        break;
    case PI32V2_FMUL:
        result = float32_mul(left, right, &status);
        break;
    case PI32V2_FDIV:
        result = float32_div(left, right, &status);
        break;
    default:
        g_assert_not_reached();
    }
    return float32_is_any_nan(result) ? 0x7f800001 : result;
}

uint32_t HELPER(pi32v2_fp32_branch)(uint32_t op, uint32_t left,
                                  uint32_t right)
{
    float_status status = { 0 };
    FloatRelation relation = float32_compare_quiet(left, right, &status);

    switch (op) {
    case PI32V2_BFEQ_RR:
        return relation == float_relation_equal;
    case PI32V2_BFUNE_RR:
        return relation != float_relation_equal;
    case PI32V2_BFLT_RR:
        return relation == float_relation_less;
    case PI32V2_BFUGE_RR:
        return relation != float_relation_less;
    case PI32V2_BFGE_RR:
        return relation == float_relation_greater ||
               relation == float_relation_equal;
    case PI32V2_BFULT_RR:
        return relation == float_relation_less ||
               relation == float_relation_unordered;
    case PI32V2_BFGT_RR:
        return relation == float_relation_greater;
    case PI32V2_BFULE_RR:
        return relation != float_relation_greater;
    default:
        g_assert_not_reached();
    }
}

void HELPER(pi32v2_idle)(CPUArchState *env)
{
    CPUState *cs = env_cpu(env);
    PI32V2CPU *cpu = PI32V2_CPU(cs);
    bool hold, wake_pending;

    if (cs->singlestep_flags) {
        return;
    }

    bql_lock();
    hold = qatomic_read(&cpu->idle_hold) == PI32V2_IDLE_HOLD_ARMED;
    wake_pending = cpu->idle_wake_pending &&
                   cpu->idle_wake_pending(cpu->irq_opaque);
    if (!hold && (wake_pending || pi32v2_has_work(cs))) {
        bql_unlock();
        return;
    }
    if (hold) {
        qatomic_set(&cpu->idle_hold, PI32V2_IDLE_HOLD_ACTIVE);
    }
    cs->halted = true;
    cs->exception_index = EXCP_HLT;
    bql_unlock();
    cpu_loop_exit(cs);
}

static bool pi32v2_exec_interrupt(CPUState *cs, int interrupt_request)
{
    PI32V2CPU *cpu = PI32V2_CPU(cs);
    CPUArchState *env = cpu_env(cs);
    MemTxResult result;
    uint32_t vector;
    int irq;

    if (!(interrupt_request & CPU_INTERRUPT_HARD) || !pi32v2_has_work(cs) ||
        !cpu->pending_irq || env->if_state) {
        return false;
    }
    irq = cpu->pending_irq(cpu->irq_opaque);
    if (irq < 0) {
        return false;
    }
    vector = address_space_ldl_le(cs->as, cpu->vector_base + irq * 4,
                                  MEMTXATTRS_UNSPECIFIED, &result);
    if (result != MEMTX_OK || !vector || (vector & 1)) {
        cpu_abort(cs, "PI32V2 invalid IRQ %d vector 0x%08" PRIx32, irq, vector);
    }
    env->reti = env->pc;
    if (env->task_stack_active) {
        env->usp = env->sp;
        env->sp = env->ssp;
    }
    env->irq_saved_gates = env->icfg & PI32V2_ICFG_GATES;
    env->icfg &= ~PI32V2_ICFG_GATES;
    env->in_irq = true;
    env->pc = vector;
    return true;
}

void HELPER(pi32v2_rti)(CPUArchState *env)
{
    env->pc = env->reti;
    if (env->in_irq) {
        if (env->task_stack_active) {
            env->sp = env->usp;
        }
        env->icfg = (env->icfg & ~PI32V2_ICFG_GATES) | env->irq_saved_gates;
        env->in_irq = false;
    } else if (env->ssp) {
        /* The SDK starts its first task by loading a frame and executing RTI. */
        env->task_stack_active = true;
    }
}

void HELPER(pi32v2_lockset)(CPUArchState *env)
{
    CPUState *cs = env_cpu(env);
    int *owner = PI32V2_CPU(cs)->lock_owner;
    int id = cs->cpu_index + 1;

    if (owner) {
        int previous = qatomic_cmpxchg(owner, 0, id);

        if (previous && previous != id) {
            cs->exception_index = EXCP_INTERRUPT;
            cpu_loop_exit_restore(cs, GETPC());
        }
    }
}

void HELPER(pi32v2_lockclr)(CPUArchState *env)
{
    CPUState *cs = env_cpu(env);
    int *owner = PI32V2_CPU(cs)->lock_owner;

    if (owner) {
        qatomic_cmpxchg(owner, cs->cpu_index + 1, 0);
    }
}

static bool pi32v2_debug_translate(CPUState *cs, vaddr addr,
                                  TranslateForDebugResult *result)
{
    *result = (TranslateForDebugResult){
        .physaddr = addr,
        .lg_page_size = TARGET_PAGE_BITS,
        .attrs.debug = 1,
    };
    return true;
}

static int pi32v2_mmu_index(CPUState *cs, bool ifetch)
{
    return 0;
}

static bool pi32v2_tlb_fill(CPUState *cs, vaddr addr, int size,
                           MMUAccessType access, int mmu_idx,
                           bool probe, uintptr_t retaddr)
{
    vaddr page = addr & TARGET_PAGE_MASK;

    tlb_set_page(cs, page, page, PAGE_READ | PAGE_WRITE | PAGE_EXEC, mmu_idx,
                 TARGET_PAGE_SIZE);
    return true;
}

static void pi32v2_transaction_failed(CPUState *cs, hwaddr physaddr,
                                      vaddr addr, unsigned size,
                                      MMUAccessType access, int mmu_idx,
                                      MemTxAttrs attrs, MemTxResult response,
                                      uintptr_t retaddr)
{
    static const char *const accesses[] = {
        [MMU_INST_FETCH] = "instruction fetch",
        [MMU_DATA_LOAD] = "load",
        [MMU_DATA_STORE] = "store",
    };

    if (retaddr) {
        cpu_restore_state(cs, retaddr);
    }
    cpu_abort(cs, "PI32V2 %s failed at 0x%08" PRIx64 " (%u bytes)",
              accesses[access], (uint64_t)addr, size);
}

void HELPER(pi32v2_unsupported)(CPUArchState *env, uint32_t first)
{
    cpu_abort(env_cpu(env), "PI32V2 unsupported instruction halfword 0x%04x",
              first);
}

uint32_t HELPER(pi32v2_skip_units)(CPUArchState *env, uint32_t next,
                                  uint32_t count)
{
    MemOpIdx oi = make_memop_idx(MO_LEUW, 0);

    for (unsigned i = 0; i < count; i++) {
        uint16_t first = cpu_ldw_code_mmu(env, next, oi, GETPC());
        unsigned length = pi32v2_insn_length(first);

        if (!length) {
            cpu_abort(env_cpu(env), "PI32V2 cannot skip unknown instruction "
                      "halfword 0x%04x at 0x%08x", first, next);
        }
        next += length;
    }
    return next;
}

static void pi32v2_reset_hold(Object *obj, ResetType type)
{
    PI32V2CPUClass *pc = PI32V2_CPU_GET_CLASS(obj);
    CPUState *cs = CPU(obj);
    CPUArchState *env = cpu_env(cs);

    qatomic_set(&PI32V2_CPU(cs)->idle_hold, PI32V2_IDLE_HOLD_NONE);

    if (pc->parent_phases.hold) {
        pc->parent_phases.hold(obj, type);
    }
    memset(env, 0, sizeof(*env));
    env->cnum = cs->cpu_index;
}

static ObjectClass *pi32v2_class_by_name(const char *model)
{
    g_autofree char *name = g_strdup_printf("%s-" TYPE_PI32V2_CPU, model);

    return object_class_by_name(name);
}

static void pi32v2_realize(DeviceState *dev, Error **errp)
{
    CPUState *cs = CPU(dev);
    PI32V2CPUClass *pc = PI32V2_CPU_GET_CLASS(dev);
    Error *local_err = NULL;

    cpu_common_realize(cs, &local_err);
    if (local_err) {
        error_propagate(errp, local_err);
        return;
    }
    qemu_init_vcpu(cs);
    cpu_reset(cs);
    pc->parent_realize(dev, errp);
}

static const SysemuCPUOps pi32v2_sysemu_ops = {
    .has_work = pi32v2_has_work,
    .translate_for_debug = pi32v2_debug_translate,
};

static const TCGCPUOps pi32v2_tcg_ops = {
    .guest_default_memory_order = TCG_MO_ALL,
    .initialize = pi32v2_tcg_init,
    .translate_code = pi32v2_translate_code,
    .get_tb_cpu_state = pi32v2_tb_state,
    .restore_state_to_opc = pi32v2_restore_state,
    .mmu_index = pi32v2_mmu_index,
    .tlb_fill = pi32v2_tlb_fill,
    .pointer_wrap = cpu_pointer_wrap_uint32,
    .do_transaction_failed = pi32v2_transaction_failed,
    .cpu_exec_interrupt = pi32v2_exec_interrupt,
    .cpu_exec_reset = cpu_reset,
};

static void pi32v2_class_init(ObjectClass *klass, const void *data)
{
    CPUClass *cc = CPU_CLASS(klass);
    PI32V2CPUClass *pc = PI32V2_CPU_CLASS(klass);

    device_class_set_parent_realize(DEVICE_CLASS(klass), pi32v2_realize,
                                    &pc->parent_realize);
    resettable_class_set_parent_phases(RESETTABLE_CLASS(klass), NULL,
                                       pi32v2_reset_hold, NULL,
                                       &pc->parent_phases);
    cc->class_by_name = pi32v2_class_by_name;
    cc->set_pc = pi32v2_set_pc;
    cc->get_pc = pi32v2_get_pc;
    cc->dump_state = pi32v2_dump_state;
    cc->sysemu_ops = &pi32v2_sysemu_ops;
    cc->tcg_ops = &pi32v2_tcg_ops;
    cc->gdb_core_xml_file = "pi32v2-core.xml";
    cc->gdb_read_register = pi32v2_gdb_read;
    cc->gdb_write_register = pi32v2_gdb_write;
}

static const TypeInfo pi32v2_types[] = {
    {
        .name = TYPE_PI32V2_CPU,
        .parent = TYPE_CPU,
        .instance_size = sizeof(PI32V2CPU),
        .instance_align = __alignof(PI32V2CPU),
        .class_size = sizeof(PI32V2CPUClass),
        .class_init = pi32v2_class_init,
        .abstract = true,
    }, {
        .name = TYPE_PI32V2_R3_CPU,
        .parent = TYPE_PI32V2_CPU,
    },
};

DEFINE_TYPES(pi32v2_types)
