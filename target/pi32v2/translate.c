/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "cpu.h"
#include "decode.h"
#include "tcg/tcg-op.h"
#include "exec/helper-proto.h"
#include "exec/helper-gen.h"
#include "exec/translation-block.h"
#include "exec/translator.h"

#define HELPER_H "helper.h"
#include "exec/helper-info.c.inc"
#undef HELPER_H

static TCGv_i32 regs[PI32V2_NUM_REGS];
static TCGv_i32 pc, rets, reti, flags, sp, ssp, usp, icfg, cnum, if_state;

static TCGv_i32 gen_nz(TCGv_i32 result)
{
    TCGv_i32 nz = tcg_temp_new_i32();
    TCGv_i32 z = tcg_temp_new_i32();

    tcg_gen_shri_i32(nz, result, 31);
    tcg_gen_shli_i32(nz, nz, 3);
    tcg_gen_setcondi_i32(TCG_COND_EQ, z, result, 0);
    tcg_gen_shli_i32(z, z, 2);
    tcg_gen_or_i32(nz, nz, z);
    return nz;
}

static void gen_logic(TCGv_i32 dst, TCGv_i32 lhs, TCGv_i32 rhs,
                      unsigned selector)
{
    switch (selector) {
    case 0:
        tcg_gen_or_i32(dst, lhs, rhs);
        break;
    case 1:
        tcg_gen_xor_i32(dst, lhs, rhs);
        break;
    case 2:
        tcg_gen_and_i32(dst, lhs, rhs);
        break;
    case 3:
        tcg_gen_andc_i32(dst, lhs, rhs);
        break;
    default:
        g_assert_not_reached();
    }
}

static void gen_add_sub_carry(TCGv_i32 dst, TCGv_i32 lhs, TCGv_i32 rhs,
                              bool sub, bool use_carry)
{
    TCGv_i32 result = tcg_temp_new_i32();
    TCGv_i32 carry = tcg_temp_new_i32();
    TCGv_i32 overflow = tcg_temp_new_i32();
    TCGv_i32 sign_diff = tcg_temp_new_i32();

    if (use_carry) {
        TCGv_i32 carry_in = tcg_temp_new_i32();
        TCGv_i64 left = tcg_temp_new_i64();
        TCGv_i64 right = tcg_temp_new_i64();
        TCGv_i64 extended_carry = tcg_temp_new_i64();

        tcg_gen_extract_i32(carry_in, flags, 1, 1);
        tcg_gen_extu_i32_i64(left, lhs);
        tcg_gen_extu_i32_i64(right, rhs);
        if (sub) {
            tcg_gen_xori_i32(carry_in, carry_in, 1);
        }
        tcg_gen_extu_i32_i64(extended_carry, carry_in);
        tcg_gen_add_i64(right, right, extended_carry);
        if (sub) {
            tcg_gen_sub_i64(left, left, right);
        } else {
            tcg_gen_add_i64(left, left, right);
        }
        tcg_gen_extr_i64_i32(result, carry, left);
        tcg_gen_andi_i32(carry, carry, 1);
        if (sub) {
            tcg_gen_xori_i32(carry, carry, 1);
        }
    } else if (sub) {
        tcg_gen_sub_i32(result, lhs, rhs);
        tcg_gen_setcond_i32(TCG_COND_GEU, carry, lhs, rhs);
    } else {
        tcg_gen_add_i32(result, lhs, rhs);
        tcg_gen_setcond_i32(TCG_COND_LTU, carry, result, lhs);
    }
    tcg_gen_shli_i32(carry, carry, 1);
    tcg_gen_xor_i32(overflow, lhs, result);
    tcg_gen_xor_i32(sign_diff, lhs, rhs);
    if (sub) {
        tcg_gen_and_i32(overflow, overflow, sign_diff);
    } else {
        tcg_gen_andc_i32(overflow, overflow, sign_diff);
    }
    tcg_gen_shri_i32(overflow, overflow, 31);
    tcg_gen_or_i32(flags, gen_nz(result), carry);
    tcg_gen_or_i32(flags, flags, overflow);
    tcg_gen_mov_i32(dst, result);
}

static void gen_add_sub(TCGv_i32 dst, TCGv_i32 lhs, TCGv_i32 rhs, bool sub)
{
    gen_add_sub_carry(dst, lhs, rhs, sub, false);
}

static void gen_add(TCGv_i32 dst, TCGv_i32 lhs, TCGv_i32 rhs)
{
    gen_add_sub(dst, lhs, rhs, false);
}

static TCGv_i32 gen_address(PI32V2Insn insn)
{
    TCGv_i32 addr = tcg_temp_new_i32();

    tcg_gen_addi_i32(addr, regs[insn.rs], insn.imm);
    return addr;
}

static void gen_load_post(PI32V2Insn insn, MemOp op)
{
    tcg_gen_qemu_ld_i32(regs[insn.rd], regs[insn.rs], 0, op);
    if (insn.rd != insn.rs) {
        tcg_gen_addi_i32(regs[insn.rs], regs[insn.rs], insn.imm);
    }
}

static void gen_rep_copy_post(PI32V2Insn load, PI32V2Insn store,
                              unsigned count, MemOp size)
{
    TCGv_i32 base = regs[store.rs];

    for (unsigned i = 0; i < count; i++) {
        gen_load_post(load, size);
        tcg_gen_qemu_st_i32(regs[store.rd], base, 0, size);
        tcg_gen_addi_i32(base, base, store.imm);
    }
}

static void gen_load_pre(PI32V2Insn insn, TCGv_i32 addr, MemOp op)
{
    tcg_gen_qemu_ld_i32(regs[insn.rd], addr, 0, op);
    if (insn.rd != insn.rs) {
        tcg_gen_mov_i32(regs[insn.rs], addr);
    }
}

static TCGv_i32 gen_stack_address(unsigned offset)
{
    TCGv_i32 addr = tcg_temp_new_i32();

    tcg_gen_addi_i32(addr, sp, offset);
    return addr;
}

static void gen_push(unsigned first, unsigned end, bool save_rets)
{
    TCGv_i32 addr = tcg_temp_new_i32();

    tcg_gen_mov_i32(addr, sp);
    if (save_rets) {
        tcg_gen_subi_i32(addr, addr, 4);
        tcg_gen_qemu_st_i32(rets, addr, 0, MO_LEUL);
    }
    for (unsigned reg = end; reg > first;) {
        tcg_gen_subi_i32(addr, addr, 4);
        tcg_gen_qemu_st_i32(regs[--reg], addr, 0, MO_LEUL);
    }
    tcg_gen_mov_i32(sp, addr);
}

static void gen_pop_return(uint32_t mask, TCGv_i32 destination)
{
    TCGv_i32 loaded[PI32V2_NUM_REGS];
    TCGv_i32 target = tcg_temp_new_i32();
    TCGv_i32 addr = tcg_temp_new_i32();

    tcg_gen_mov_i32(addr, sp);
    for (unsigned reg = 0; reg < PI32V2_NUM_REGS; reg++) {
        if (mask & BIT(reg)) {
            loaded[reg] = tcg_temp_new_i32();
            tcg_gen_qemu_ld_i32(loaded[reg], addr, 0, MO_LEUL);
            tcg_gen_addi_i32(addr, addr, 4);
        }
    }
    tcg_gen_qemu_ld_i32(target, addr, 0, MO_LEUL);
    for (unsigned reg = 0; reg < PI32V2_NUM_REGS; reg++) {
        if (mask & BIT(reg)) {
            tcg_gen_mov_i32(regs[reg], loaded[reg]);
        }
    }
    tcg_gen_addi_i32(sp, addr, 4);
    tcg_gen_mov_i32(destination, target);
}

static void gen_shift(PI32V2Insn insn)
{
    TCGv_i32 src = regs[insn.rs];
    TCGv_i32 dst = regs[insn.rd];
    TCGv_i32 carry = tcg_temp_new_i32();
    bool saturate = insn.op == PI32V2_SAT_LSL;
    bool left = saturate || insn.op == PI32V2_LSL;

    tcg_gen_extract_i32(carry, src, left ? 32 - insn.imm : insn.imm - 1, 1);
    tcg_gen_shli_i32(carry, carry, 1);
    if (saturate) {
        TCGv_i64 wide = tcg_temp_new_i64();

        tcg_gen_ext_i32_i64(wide, src);
        tcg_gen_shli_i64(wide, wide, insn.imm);
        tcg_gen_smin_i64(wide, wide, tcg_constant_i64(INT32_MAX));
        tcg_gen_smax_i64(wide, wide, tcg_constant_i64(INT32_MIN));
        tcg_gen_extrl_i64_i32(dst, wide);
    } else if (insn.op == PI32V2_ASR) {
        unsigned count = MIN(insn.imm, 31);

        tcg_gen_sari_i32(dst, src, count);
    } else if (insn.imm == 32) {
        tcg_gen_movi_i32(dst, 0);
    } else if (left) {
        tcg_gen_shli_i32(dst, src, insn.imm);
    } else {
        tcg_gen_shri_i32(dst, src, insn.imm);
    }
    tcg_gen_andi_i32(flags, flags, PI32V2_FLAG_V);
    tcg_gen_or_i32(flags, flags, carry);
    tcg_gen_or_i32(flags, flags, gen_nz(dst));
}

static void gen_madd_pair(PI32V2Insn insn, bool signed_product)
{
    TCGv_i64 accumulator = tcg_temp_new_i64();
    TCGv_i64 lhs = tcg_temp_new_i64();
    TCGv_i64 rhs = tcg_temp_new_i64();
    TCGv_i64 product = tcg_temp_new_i64();
    TCGv_i64 result = tcg_temp_new_i64();
    TCGv_i64 carry = tcg_temp_new_i64();
    TCGv_i32 carry32 = tcg_temp_new_i32();

    tcg_gen_concat_i32_i64(accumulator, regs[insn.rd], regs[insn.rd + 1]);
    if (signed_product) {
        tcg_gen_ext_i32_i64(lhs, regs[insn.rs]);
        tcg_gen_ext_i32_i64(rhs, regs[insn.extra]);
    } else {
        tcg_gen_extu_i32_i64(lhs, regs[insn.rs]);
        tcg_gen_extu_i32_i64(rhs, regs[insn.extra]);
    }
    tcg_gen_mul_i64(product, lhs, rhs);
    tcg_gen_add_i64(result, accumulator, product);
    tcg_gen_setcond_i64(TCG_COND_LTU, carry, result, accumulator);
    tcg_gen_extrl_i64_i32(carry32, carry);
    tcg_gen_deposit_i32(flags, flags, carry32, 1, 1);
    tcg_gen_extr_i64_i32(regs[insn.rd], regs[insn.rd + 1], result);
}

static void gen_pair_shift(PI32V2Insn insn, TCGv_i32 count)
{
    TCGv_i64 pair = tcg_temp_new_i64();
    TCGv_i64 result = tcg_temp_new_i64();
    TCGv_i64 wide_count = tcg_temp_new_i64();
    TCGv_i64 shift = tcg_temp_new_i64();
    TCGv_i64 carry_index = tcg_temp_new_i64();
    TCGv_i64 carry_word = tcg_temp_new_i64();
    TCGv_i32 carry = tcg_temp_new_i32();
    TCGv_i32 old_carry = tcg_temp_new_i32();
    PI32V2PairShift kind = insn.rs;
    bool left = kind == PI32V2_PAIR_LSL || kind == PI32V2_PAIR_SAT_LSL;

    tcg_gen_concat_i32_i64(pair, regs[insn.rd], regs[insn.rd + 1]);
    tcg_gen_extu_i32_i64(wide_count, count);
    tcg_gen_umin_i64(shift, wide_count, tcg_constant_i64(63));
    if (kind == PI32V2_PAIR_ASR) {
        tcg_gen_sar_i64(result, pair, shift);
    } else {
        if (left) {
            tcg_gen_shl_i64(result, pair, shift);
        } else {
            tcg_gen_shr_i64(result, pair, shift);
        }
        tcg_gen_movcond_i64(TCG_COND_EQ, result, wide_count,
                            tcg_constant_i64(64), tcg_constant_i64(0), result);
    }
    if (kind == PI32V2_PAIR_SAT_LSL) {
        TCGv_i64 restored = tcg_temp_new_i64();
        TCGv_i64 limit = tcg_temp_new_i64();

        /* A signed right shift recovers the source iff it fit. */
        tcg_gen_sar_i64(restored, result, shift);
        tcg_gen_sari_i64(limit, pair, 63);
        tcg_gen_xori_i64(limit, limit, INT64_MAX);
        tcg_gen_movcond_i64(TCG_COND_NE, result, restored, pair, limit, result);
    }
    /* For count zero, the carry index is immaterial. Keep the old carry. */
    if (left) {
        tcg_gen_neg_i64(carry_index, wide_count);
    } else {
        tcg_gen_subi_i64(carry_index, wide_count, 1);
    }
    tcg_gen_andi_i64(carry_index, carry_index, 63);
    tcg_gen_shr_i64(carry_word, pair, carry_index);
    tcg_gen_extrl_i64_i32(carry, carry_word);
    tcg_gen_andi_i32(carry, carry, 1);
    tcg_gen_shli_i32(carry, carry, 1);
    tcg_gen_andi_i32(old_carry, flags, PI32V2_FLAG_C);
    tcg_gen_movcond_i32(TCG_COND_EQ, carry, count, tcg_constant_i32(0),
                        old_carry, carry);
    tcg_gen_extr_i64_i32(regs[insn.rd], regs[insn.rd + 1], result);
    tcg_gen_andi_i32(flags, flags, ~PI32V2_FLAG_C);
    tcg_gen_or_i32(flags, flags, carry);
}

static void gen_shift_rrr(PI32V2Insn insn)
{
    TCGv_i32 count = tcg_temp_new_i32();
    TCGv_i32 carry = tcg_temp_new_i32();
    TCGv_i32 old_carry = tcg_temp_new_i32();
    TCGv_i32 dst = regs[insn.rd];
    TCGv_i64 wide = tcg_temp_new_i64();
    TCGv_i64 shift = tcg_temp_new_i64();
    bool saturate = insn.op == PI32V2_SAT_LSL_RRR;
    bool arithmetic = insn.op == PI32V2_ASR_RRR;

    tcg_gen_andi_i32(count, regs[insn.extra], 0xff);
    tcg_gen_umin_i32(count, count, tcg_constant_i32(32));
    tcg_gen_extu_i32_i64(shift, count);
    if (saturate || arithmetic) {
        tcg_gen_ext_i32_i64(wide, regs[insn.rs]);
    } else {
        tcg_gen_extu_i32_i64(wide, regs[insn.rs]);
    }
    if (insn.op == PI32V2_LSL_RRR || saturate) {
        tcg_gen_shl_i64(wide, wide, shift);
        if (saturate) {
            tcg_gen_extrh_i64_i32(carry, wide);
            tcg_gen_smin_i64(wide, wide, tcg_constant_i64(INT32_MAX));
            tcg_gen_smax_i64(wide, wide, tcg_constant_i64(INT32_MIN));
            tcg_gen_extrl_i64_i32(dst, wide);
        } else {
            tcg_gen_extr_i64_i32(dst, carry, wide);
        }
    } else {
        /* Keep the shifted-out bit below the 32-bit result. */
        tcg_gen_shli_i64(wide, wide, 1);
        if (arithmetic) {
            tcg_gen_sar_i64(wide, wide, shift);
        } else {
            tcg_gen_shr_i64(wide, wide, shift);
        }
        tcg_gen_extrl_i64_i32(carry, wide);
        tcg_gen_shri_i64(wide, wide, 1);
        tcg_gen_extrl_i64_i32(dst, wide);
    }
    tcg_gen_andi_i32(carry, carry, 1);
    tcg_gen_shli_i32(carry, carry, 1);
    tcg_gen_andi_i32(old_carry, flags, PI32V2_FLAG_C);
    tcg_gen_movcond_i32(TCG_COND_EQ, carry, count, tcg_constant_i32(0),
                        old_carry, carry);
    tcg_gen_andi_i32(flags, flags, PI32V2_FLAG_V);
    tcg_gen_or_i32(flags, flags, carry);
    tcg_gen_or_i32(flags, flags, gen_nz(dst));
}

static void pi32v2_tr_noop(DisasContextBase *db, CPUState *cs)
{
}

static void pi32v2_tr_insn_start(DisasContextBase *db, CPUState *cs)
{
    tcg_gen_insn_start(db->pc_next, 0, 0);
}

static void gen_finish_if(unsigned remaining, unsigned else_count,
                          uint32_t fallthrough)
{
    TCGLabel *done = gen_new_label();

    tcg_gen_movi_i32(if_state, 0);
    tcg_gen_brcondi_i32(TCG_COND_NE, pc, fallthrough, done);
    if (remaining == 1) {
        gen_helper_pi32v2_skip_units(pc, tcg_env, pc,
                                   tcg_constant_i32(else_count));
    } else {
        tcg_gen_movi_i32(if_state, ((remaining - 1) << PI32V2_IF_ELSE_BITS) |
                        else_count);
    }
    gen_set_label(done);
}

static void pi32v2_tr_insn(DisasContextBase *db, CPUState *cs)
{
    CPUArchState *env = cpu_env(cs);
    uint32_t start = db->pc_next;
    uint16_t words[5] = { translator_lduw_end(env, db, start, MO_LE) };
    unsigned length = pi32v2_insn_length(words[0]);
    uint32_t next = start + length;
    unsigned remaining = db->tb->flags >> PI32V2_IF_ELSE_BITS;
    unsigned else_mask = (1U << PI32V2_IF_ELSE_BITS) - 1;
    unsigned else_count = db->tb->flags & else_mask;
    PI32V2Insn insn;
    TCGv_i32 nz;

    for (unsigned i = 1; i < length / 2; i++) {
        words[i] = translator_lduw_end(env, db, (uint32_t)(start + i * 2),
                                       MO_LE);
    }
    insn = pi32v2_decode(words);
    db->pc_next += length ? length : 2;
    switch (insn.op) {
    case PI32V2_IF_NE_IMM:
    case PI32V2_IF_NE_S12:
    case PI32V2_IF_EQ_IMM:
    case PI32V2_IF_NE_RR:
    case PI32V2_IF_EQ_RR:
    case PI32V2_IF_LE_U12:
    case PI32V2_IF_LT_U12:
    case PI32V2_IF_LE_MODIMM:
    case PI32V2_IF_GE_U12:
    case PI32V2_IF_GE_MODIMM:
    case PI32V2_IFS_LE_S12:
    case PI32V2_IFS_LE_MODIMM:
    case PI32V2_IFS_GT_S12:
    case PI32V2_IFS_LT_S12:
    case PI32V2_IFS_LT_MODIMM:
    case PI32V2_IF_GE_RR:
    case PI32V2_IFF_UGE_RR:
    case PI32V2_IFF_ULE_RR:
    case PI32V2_IFF_EQ_RR:
    case PI32V2_IFF_UNE_RR:
    case PI32V2_IFF_GT_RR:
    case PI32V2_IFF_LT_RR:
    case PI32V2_IFS_GE_RR:
    case PI32V2_IFS_LT_RR:
    case PI32V2_IFS_GT_RR:
    case PI32V2_IFS_LE_RR:
    case PI32V2_IF_LT_RR:
    case PI32V2_IF_GT_RR:
    case PI32V2_IF_LE_RR:
    case PI32V2_IF_GT_MODIMM:
    case PI32V2_IF_GT_U12:
    case PI32V2_IF_EQ_AND_RR:
    case PI32V2_IF_NE_AND_RR:
    case PI32V2_IF_NE_AND_IMM:
    case PI32V2_IF_EQ_AND_IMM:
    case PI32V2_IFS_GE_S12: {
        TCGLabel *execute = gen_new_label();
        TCGLabel *done = gen_new_label();
        bool has_else_field = insn.op != PI32V2_IF_NE_IMM;
        unsigned then_units = has_else_field ?
                              (insn.extra >> PI32V2_IF_ELSE_BITS) + 1 : insn.extra;
        unsigned else_units = has_else_field ? insn.extra & else_mask : 0;
        TCGCond cond = (insn.op == PI32V2_IFS_GE_S12 ||
                        insn.op == PI32V2_IFS_GE_RR) ? TCG_COND_GE :
                       (insn.op == PI32V2_IFS_LE_S12 ||
                        insn.op == PI32V2_IFS_LE_MODIMM ||
                        insn.op == PI32V2_IFS_LE_RR) ? TCG_COND_LE :
                       (insn.op == PI32V2_IFS_GT_RR ||
                        insn.op == PI32V2_IFS_GT_S12) ? TCG_COND_GT :
                       (insn.op == PI32V2_IFS_LT_RR ||
                        insn.op == PI32V2_IFS_LT_S12 ||
                        insn.op == PI32V2_IFS_LT_MODIMM) ? TCG_COND_LT :
                       (insn.op == PI32V2_IF_LE_U12 ||
                        insn.op == PI32V2_IF_LE_MODIMM ||
                        insn.op == PI32V2_IF_LE_RR) ? TCG_COND_LEU :
                       (insn.op == PI32V2_IF_GE_RR ||
                        insn.op == PI32V2_IF_GE_U12 ||
                        insn.op == PI32V2_IF_GE_MODIMM) ? TCG_COND_GEU :
                       (insn.op == PI32V2_IF_LT_RR ||
                        insn.op == PI32V2_IF_LT_U12) ? TCG_COND_LTU :
                       (insn.op == PI32V2_IF_GT_RR ||
                        insn.op == PI32V2_IF_GT_U12 ||
                        insn.op == PI32V2_IF_GT_MODIMM) ? TCG_COND_GTU :
                       (insn.op == PI32V2_IF_NE_IMM ||
                        insn.op == PI32V2_IF_NE_S12 ||
                        insn.op == PI32V2_IF_NE_RR ||
                        insn.op == PI32V2_IF_NE_AND_IMM ||
                        insn.op == PI32V2_IF_NE_AND_RR) ? TCG_COND_NE : TCG_COND_EQ;
        TCGv_i32 value = regs[insn.rs];
        TCGv_i32 compare = tcg_constant_i32(insn.imm);

        if (remaining) {
            goto unsupported;
        }
        if (insn.op == PI32V2_IFF_UGE_RR || insn.op == PI32V2_IFF_ULE_RR ||
            insn.op == PI32V2_IFF_EQ_RR || insn.op == PI32V2_IFF_UNE_RR ||
            insn.op == PI32V2_IFF_GT_RR || insn.op == PI32V2_IFF_LT_RR) {
            PI32V2Opcode predicate;

            switch (insn.op) {
            case PI32V2_IFF_UGE_RR:
                predicate = PI32V2_BFUGE_RR;
                break;
            case PI32V2_IFF_ULE_RR:
                predicate = PI32V2_BFULE_RR;
                break;
            case PI32V2_IFF_EQ_RR:
                predicate = PI32V2_BFEQ_RR;
                break;
            case PI32V2_IFF_UNE_RR:
                predicate = PI32V2_BFUNE_RR;
                break;
            case PI32V2_IFF_GT_RR:
                predicate = PI32V2_BFGT_RR;
                break;
            case PI32V2_IFF_LT_RR:
                predicate = PI32V2_BFLT_RR;
                break;
            default:
                g_assert_not_reached();
            }
            value = tcg_temp_new_i32();
            gen_helper_pi32v2_fp32_branch(value, tcg_constant_i32(predicate),
                                         regs[insn.rs], regs[insn.rd]);
            cond = TCG_COND_NE;
        } else if (insn.op == PI32V2_IF_GE_RR || insn.op == PI32V2_IFS_GE_RR ||
            insn.op == PI32V2_IF_LT_RR || insn.op == PI32V2_IFS_GT_RR ||
            insn.op == PI32V2_IF_GT_RR || insn.op == PI32V2_IF_NE_RR ||
            insn.op == PI32V2_IF_EQ_RR || insn.op == PI32V2_IF_LE_RR ||
            insn.op == PI32V2_IFS_LE_RR || insn.op == PI32V2_IFS_LT_RR) {
            compare = regs[insn.rd];
        } else if (insn.op == PI32V2_IF_EQ_AND_RR || insn.op == PI32V2_IF_NE_AND_RR) {
            value = tcg_temp_new_i32();
            tcg_gen_and_i32(value, regs[insn.rs], regs[insn.rd]);
        } else if (insn.op == PI32V2_IF_NE_AND_IMM || insn.op == PI32V2_IF_EQ_AND_IMM) {
            value = tcg_temp_new_i32();
            tcg_gen_andi_i32(value, regs[insn.rs], insn.imm);
            compare = tcg_constant_i32(0);
        }

        tcg_gen_brcond_i32(cond, value, compare, execute);
        gen_helper_pi32v2_skip_units(pc, tcg_env, tcg_constant_i32(next),
                                   tcg_constant_i32(then_units));
        tcg_gen_br(done);
        gen_set_label(execute);
        tcg_gen_movi_i32(pc, next);
        if (else_units) {
            tcg_gen_movi_i32(if_state, (then_units << PI32V2_IF_ELSE_BITS) |
                            else_units);
        }
        gen_set_label(done);
        return;
    }
    case PI32V2_MOV_RR:
        tcg_gen_mov_i32(regs[insn.rd], regs[insn.rs]);
        break;
    case PI32V2_MOV_RETS:
        tcg_gen_mov_i32(regs[insn.rd], rets);
        break;
    case PI32V2_MOV_CNUM:
        tcg_gen_mov_i32(regs[insn.rd], cnum);
        break;
    case PI32V2_MOV_ICFG:
        tcg_gen_mov_i32(regs[insn.rd], icfg);
        break;
    case PI32V2_SET_ICFG:
        /* Only the two interrupt gates are modeled. */
        tcg_gen_andi_i32(icfg, regs[insn.rs], PI32V2_ICFG_GATES);
        break;
    case PI32V2_CLI:
        tcg_gen_andi_i32(icfg, icfg, ~PI32V2_ICFG_IRQ_ENABLE);
        break;
    case PI32V2_STI:
        tcg_gen_ori_i32(icfg, icfg, PI32V2_ICFG_IRQ_ENABLE);
        break;
    case PI32V2_ADD_SP:
        tcg_gen_addi_i32(sp, sp, insn.imm);
        break;
    case PI32V2_SET_SP:
        tcg_gen_mov_i32(sp, regs[insn.rs]);
        break;
    case PI32V2_MOV_SP:
        tcg_gen_mov_i32(regs[insn.rd], sp);
        break;
    case PI32V2_MOV_PSR:
        tcg_gen_mov_i32(regs[insn.rd], flags);
        break;
    case PI32V2_MOVE_STACK:
        if (insn.extra == 2) {
            tcg_gen_mov_i32(usp, sp);
        } else {
            tcg_gen_mov_i32(sp, insn.extra == 1 ? ssp : usp);
        }
        break;
    case PI32V2_ADD_R_SP:
        tcg_gen_addi_i32(regs[insn.rd], sp, insn.imm);
        break;
    case PI32V2_MOV_LD_PAR:
    case PI32V2_ZERO_LD_PAR: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 moved = tcg_temp_new_i32();
        bool post = load.op == PI32V2_LD_W_POST ||
                    load.op == PI32V2_LD_BU_POST;
        TCGv_i32 addr = load.op == PI32V2_LD_W_SP ?
                        gen_stack_address(load.imm) :
                        post ? regs[load.rs] : gen_address(load);
        MemOp op = (load.op == PI32V2_LD_BU ||
                    load.op == PI32V2_LD_BU_POST) ? MO_UB :
                   load.op == PI32V2_LD_HU ? MO_LEUW : MO_LEUL;

        /* Both operations read old registers, then the move wins a tie. */
        tcg_gen_mov_i32(moved, insn.op == PI32V2_ZERO_LD_PAR ?
                        tcg_constant_i32(0) : regs[insn.rs]);
        tcg_gen_qemu_ld_i32(regs[load.rd], addr, 0, op);
        if (post) {
            tcg_gen_addi_i32(addr, addr, load.imm);
        }
        tcg_gen_mov_i32(regs[insn.rd], moved);
        break;
    }
    case PI32V2_MOV_ST_W_PAR:
    case PI32V2_MOV_SP_ST_W_PAR:
    case PI32V2_MOV_ST_B_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        bool post = store.op == PI32V2_ST_B_POST;
        MemOp op = insn.op == PI32V2_MOV_ST_B_PAR ? MO_UB :
                   store.op == PI32V2_ST_H ? MO_LEUW : MO_LEUL;
        TCGv_i32 moved = tcg_temp_new_i32();
        TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                        gen_stack_address(store.imm) :
                        post ? regs[store.rs] : gen_address(store);

        /* The store reads the registers before the paired writeback. */
        tcg_gen_mov_i32(moved, insn.op == PI32V2_MOV_SP_ST_W_PAR ?
                        sp : regs[insn.rs]);
        tcg_gen_qemu_st_i32(regs[store.rd], addr, 0, op);
        if (post) {
            tcg_gen_addi_i32(addr, addr, store.imm);
        }
        tcg_gen_mov_i32(regs[insn.rd], moved);
        break;
    }
    case PI32V2_LI_S16_MEM_PAR:
    case PI32V2_LI_MODIMM_MEM_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = mem.op == PI32V2_ST_W_SP || mem.op == PI32V2_LD_W_SP ?
                        gen_stack_address(mem.imm) : gen_address(mem);

        if (mem.op == PI32V2_LD_W || mem.op == PI32V2_LD_W_SP) {
            tcg_gen_qemu_ld_i32(regs[mem.rd], addr, 0, MO_LEUL);
        } else if (mem.op == PI32V2_LD_HU) {
            tcg_gen_qemu_ld_i32(regs[mem.rd], addr, 0, MO_LEUW);
        } else if (mem.op == PI32V2_LD_BU) {
            tcg_gen_qemu_ld_i32(regs[mem.rd], addr, 0, MO_UB);
        } else {
            MemOp op = mem.op == PI32V2_ST_B ? MO_UB :
                       mem.op == PI32V2_ST_H ? MO_LEUW : MO_LEUL;

            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, op);
        }
        tcg_gen_movi_i32(regs[insn.rd], insn.imm);
        break;
    }
    case PI32V2_MOV_PAIR: {
        TCGv_i32 loaded = NULL;
        unsigned load_reg = insn.rd;

        if (length == 4) {
            PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
            bool stack_word = mem.op == PI32V2_ST_W_SP ||
                              mem.op == PI32V2_LD_W_SP;
            TCGv_i32 addr = stack_word ? gen_stack_address(mem.imm) :
                                        gen_address(mem);

            /* Use the old memory operands and write back after the access. */
            if (mem.op == PI32V2_ST_W || mem.op == PI32V2_ST_W_SP) {
                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            } else {
                MemOp width = mem.op == PI32V2_LD_BU ? MO_UB :
                              mem.op == PI32V2_LD_HU ? MO_LEUW : MO_LEUL;

                loaded = tcg_temp_new_i32();
                load_reg = mem.rd;
                tcg_gen_qemu_ld_i32(loaded, addr, 0, width);
            }
        }
        tcg_gen_mov_i32(regs[insn.rd], regs[insn.rs]);
        tcg_gen_mov_i32(regs[insn.rd + 1], regs[insn.rs + 1]);
        if (loaded && (load_reg & ~1) != insn.rd) {
            tcg_gen_mov_i32(regs[load_reg], loaded);
        }
        break;
    }
    case PI32V2_ZERO_PAIR_LD_W_PAR: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 value = tcg_temp_new_i32();
        TCGv_i32 addr = load.op == PI32V2_LD_W_SP ?
                        gen_stack_address(load.imm) : gen_address(load);

        tcg_gen_qemu_ld_i32(value, addr, 0, MO_LEUL);
        tcg_gen_movi_i32(regs[insn.rd], 0);
        tcg_gen_movi_i32(regs[insn.rd + 1], 0);
        if ((load.rd & ~1) != insn.rd) {
            tcg_gen_mov_i32(regs[load.rd], value);
        }
        break;
    }
    case PI32V2_ZERO_ST_W_PAR:
    case PI32V2_ZERO_PAIR_ST_W_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                        gen_stack_address(store.imm) : gen_address(store);

        tcg_gen_qemu_st_i32(regs[store.rd], addr, 0, MO_LEUL);
        tcg_gen_movi_i32(regs[insn.rd], 0);
        if (insn.op == PI32V2_ZERO_PAIR_ST_W_PAR) {
            tcg_gen_movi_i32(regs[insn.rd + 1], 0);
        }
        break;
    }
    case PI32V2_CSYNC:
        tcg_gen_mb(TCG_MO_ALL | TCG_BAR_SC);
        break;
    case PI32V2_NOP:
        break;
    case PI32V2_LOCKSET:
        gen_helper_pi32v2_lockset(tcg_env);
        break;
    case PI32V2_LOCKCLR:
        gen_helper_pi32v2_lockclr(tcg_env);
        break;
    case PI32V2_SEVL:
    case PI32V2_SEVG:
    case PI32V2_WFE:
        /* Single-core application execution follows the observed fallthrough. */
        break;
    case PI32V2_TESTSET_B: {
        TCGv_i32 old = tcg_temp_new_i32();

        tcg_gen_atomic_xchg_i32(old, regs[insn.rs], tcg_constant_i32(0xff),
                               0, MO_UB);
        tcg_gen_andi_i32(flags, old, PI32V2_FLAGS);
        break;
    }
    case PI32V2_BEQ_FLAGS: {
        TCGv_i32 z = tcg_temp_new_i32();

        tcg_gen_andi_i32(z, flags, PI32V2_FLAG_Z);
        tcg_gen_movcond_i32(TCG_COND_NE, pc, z, tcg_constant_i32(0),
                            tcg_constant_i32(next + insn.imm),
                            tcg_constant_i32(next));
        goto finish;
    }
    case PI32V2_PUSH_RETS:
    case PI32V2_PUSH_REGS:
        gen_push(insn.rd, insn.rs + 1, insn.op == PI32V2_PUSH_RETS);
        break;
    case PI32V2_PUSH_RETS_ONLY:
        gen_push(0, 0, true);
        break;
    case PI32V2_ZERO_PAIR:
        tcg_gen_movi_i32(regs[insn.rd], 0);
        tcg_gen_movi_i32(regs[insn.rd + 1], 0);
        break;
    case PI32V2_POP_PC:
        gen_pop_return(MAKE_64BIT_MASK(insn.rd, insn.rs + 1 - insn.rd), pc);
        goto finish;
    case PI32V2_POP_PC_ONLY:
        gen_pop_return(0, pc);
        goto finish;
    case PI32V2_POP_RETS_REGS:
        gen_pop_return(MAKE_64BIT_MASK(insn.rd, insn.rs + 1 - insn.rd), rets);
        break;
    case PI32V2_POP_RETS_ONLY:
        /* The ELF debugging model keeps the full flash address in RETS. */
        tcg_gen_qemu_ld_i32(rets, sp, 0, MO_LEUL);
        tcg_gen_addi_i32(sp, sp, 4);
        break;
    case PI32V2_PUSH_SPECIAL:
    case PI32V2_POP_SPECIAL: {
        const TCGv_i32 special[] = { reti, NULL, NULL, rets, NULL, flags };
        unsigned offset = 0;

        if (insn.op == PI32V2_PUSH_SPECIAL) {
            tcg_gen_subi_i32(sp, sp, ctpop32(insn.extra) * 4);
        }
        for (unsigned reg = 0; reg < ARRAY_SIZE(special); reg++) {
            if (insn.extra & BIT(reg)) {
                if (insn.op == PI32V2_PUSH_SPECIAL) {
                    tcg_gen_qemu_st_i32(special[reg], gen_stack_address(offset),
                                        0, MO_LEUL);
                } else {
                    tcg_gen_qemu_ld_i32(special[reg], gen_stack_address(offset),
                                        0, MO_LEUL);
                }
                offset += 4;
            }
        }
        if (insn.extra & BIT(5)) {
            if (insn.op == PI32V2_PUSH_SPECIAL) {
                tcg_gen_movi_i32(flags, 0);
            } else {
                tcg_gen_andi_i32(flags, flags, PI32V2_FLAGS);
            }
        }
        if (insn.op == PI32V2_POP_SPECIAL) {
            tcg_gen_addi_i32(sp, sp, offset);
        }
        break;
    }
    case PI32V2_PUSH_REGMASK: {
        TCGv_i32 addr = tcg_temp_new_i32();

        tcg_gen_mov_i32(addr, sp);
        if (insn.imm) {
            tcg_gen_subi_i32(addr, addr, 4);
            tcg_gen_qemu_st_i32(rets, addr, 0, MO_LEUL);
        }
        for (unsigned reg = PI32V2_NUM_REGS; reg-- > 0;) {
            if (insn.extra & BIT(reg)) {
                tcg_gen_subi_i32(addr, addr, 4);
                tcg_gen_qemu_st_i32(regs[reg], addr, 0, MO_LEUL);
            }
        }
        tcg_gen_mov_i32(sp, addr);
        break;
    }
    case PI32V2_POP_REGMASK: {
        unsigned offset = 0;

        if (insn.imm) {
            gen_pop_return(insn.extra, pc);
            goto finish;
        }
        for (unsigned reg = 0; reg < PI32V2_NUM_REGS; reg++) {
            if (insn.extra & BIT(reg)) {
                tcg_gen_qemu_ld_i32(regs[reg], gen_stack_address(offset),
                                    0, MO_LEUL);
                offset += 4;
            }
        }
        tcg_gen_addi_i32(sp, sp, offset);
        break;
    }
    case PI32V2_LSR:
    case PI32V2_LSL:
    case PI32V2_ASR:
    case PI32V2_SAT_LSL:
        gen_shift(insn);
        break;
    case PI32V2_ROR_IMM:
        tcg_gen_rotri_i32(regs[insn.rd], regs[insn.rs], insn.imm & 31);
        goto set_nz;
    case PI32V2_CYCC_IMM: {
        TCGv_i32 carry = tcg_temp_new_i32();
        TCGv_i64 bits = tcg_temp_new_i64();
        TCGv_i64 wrapped = tcg_temp_new_i64();

        /* Rotate the 33-bit value C:rs, with C in bit 32. */
        tcg_gen_extract_i32(carry, flags, 1, 1);
        tcg_gen_concat_i32_i64(bits, regs[insn.rs], carry);
        tcg_gen_shli_i64(wrapped, bits, 33 - insn.imm);
        tcg_gen_shri_i64(bits, bits, insn.imm);
        tcg_gen_or_i64(bits, bits, wrapped);
        tcg_gen_extr_i64_i32(regs[insn.rd], carry, bits);
        tcg_gen_andi_i32(carry, carry, 1);
        tcg_gen_shli_i32(carry, carry, 1);
        tcg_gen_andi_i32(flags, flags, ~PI32V2_FLAG_C);
        tcg_gen_or_i32(flags, flags, carry);
        goto set_nz;
    }
    case PI32V2_SHIFT_PAIR_IMM:
        gen_pair_shift(insn, tcg_constant_i32(insn.imm));
        break;
    case PI32V2_SHIFT_PAIR_REG: {
        TCGv_i32 count = tcg_temp_new_i32();

        tcg_gen_andi_i32(count, regs[insn.extra], 0xff);
        tcg_gen_umin_i32(count, count, tcg_constant_i32(64));
        gen_pair_shift(insn, count);
        break;
    }
    case PI32V2_SHIFT_PAIR_IMM_MEM_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = mem.op == PI32V2_ST_W_SP ?
                        gen_stack_address(mem.imm) : gen_address(mem);

        /* Use the old address and store data before the shift writes back. */
        if (mem.op == PI32V2_ST_W || mem.op == PI32V2_ST_W_SP ||
            mem.op == PI32V2_ST_B) {
            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0,
                                mem.op == PI32V2_ST_B ? MO_UB : MO_LEUL);
        } else {
            TCGv_i32 loaded = tcg_temp_new_i32();
            MemOp width = mem.op == PI32V2_LD_BU ? MO_UB :
                          mem.op == PI32V2_LD_HU ? MO_LEUW : MO_LEUL;

            tcg_gen_qemu_ld_i32(loaded, addr, 0, width);
            if (mem.rd != insn.rd) {
                tcg_gen_mov_i32(regs[mem.rd], loaded);
            }
        }
        gen_pair_shift(insn, tcg_constant_i32(insn.imm));
        break;
    }
    case PI32V2_LSR_IMM_ST_B_PAR:
    case PI32V2_LSR_IMM_LD_BU_PAR:
    case PI32V2_SHIFT_IMM_W_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ (uint16_t)insn.extra });
        TCGv_i32 addr = mem.op == PI32V2_ST_W_SP || mem.op == PI32V2_LD_W_SP ?
                        gen_stack_address(mem.imm) : gen_address(mem);
        TCGv_i32 loaded = NULL;

        insn.op = insn.op == PI32V2_SHIFT_IMM_W_PAR ? insn.extra >> 16 : PI32V2_LSR;
        /* Issue the memory access using the register state before writeback. */
        if (mem.op == PI32V2_LD_W || mem.op == PI32V2_LD_W_SP ||
            mem.op == PI32V2_LD_BU) {
            loaded = tcg_temp_new_i32();
            tcg_gen_qemu_ld_i32(loaded, addr, 0,
                                mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
        } else {
            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0,
                                mem.op == PI32V2_ST_B ? MO_UB : MO_LEUL);
        }
        gen_shift(insn);
        if (loaded && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        break;
    }
    case PI32V2_CLZ:
        tcg_gen_clzi_i32(regs[insn.rd], regs[insn.rs], 32);
        goto set_nz;
    case PI32V2_REV8:
        tcg_gen_bswap32_i32(regs[insn.rd], regs[insn.rs]);
        goto set_nz;
    case PI32V2_SAT16_U:
        tcg_gen_umin_i32(regs[insn.rd], regs[insn.rs],
                        tcg_constant_i32(UINT16_MAX));
        goto set_nz;
    case PI32V2_SAT16_S:
        tcg_gen_smax_i32(regs[insn.rd], regs[insn.rs],
                        tcg_constant_i32(INT16_MIN));
        tcg_gen_smin_i32(regs[insn.rd], regs[insn.rd],
                        tcg_constant_i32(INT16_MAX));
        goto set_nz;
    case PI32V2_LSR_RRR:
    case PI32V2_LSL_RRR:
    case PI32V2_ASR_RRR:
    case PI32V2_SAT_LSL_RRR:
        gen_shift_rrr(insn);
        break;
    case PI32V2_SHIFT_RRR_MEM_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ (uint16_t)insn.extra });
        TCGv_i32 addr = gen_address(mem);
        TCGv_i32 loaded = NULL;

        /* Use the original base and store value before the shift writes back. */
        if (mem.op == PI32V2_LD_W || mem.op == PI32V2_LD_BU) {
            loaded = tcg_temp_new_i32();
            tcg_gen_qemu_ld_i32(loaded, addr, 0,
                                mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
        } else {
            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
        }
        insn.op = insn.extra >> 16;
        insn.extra = insn.imm;
        gen_shift_rrr(insn);
        if (loaded && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        break;
    }
    case PI32V2_INSERT:
    case PI32V2_INSERT_LD_W_PAR:
    case PI32V2_INSERT_ST_W_PAR:
    case PI32V2_INSERT_LD_BU_PAR: {
        TCGv_i32 dst = regs[insn.rd];
        unsigned width = MIN(insn.extra & 31, 32 - insn.imm);
        TCGv_i32 loaded = NULL;
        PI32V2Insn mem;

        if (insn.op != PI32V2_INSERT) {
            TCGv_i32 addr;

            mem = pi32v2_decode((uint16_t[3]){ insn.extra >> 16 });
            addr = mem.op == PI32V2_LD_W_SP ?
                   gen_stack_address(mem.imm) : gen_address(mem);
            if (mem.op == PI32V2_ST_W) {
                /* Store with the original base and data before INSERT. */
                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            } else {
                loaded = tcg_temp_new_i32();
                tcg_gen_qemu_ld_i32(loaded, addr, 0,
                                    mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
            }
        }
        if (width) {
            tcg_gen_deposit_i32(dst, dst, regs[insn.rs], insn.imm, width);
        }
        if (loaded && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        tcg_gen_andi_i32(flags, flags, PI32V2_FLAG_C | PI32V2_FLAG_V);
        tcg_gen_or_i32(flags, flags, gen_nz(dst));
        break;
    }
    case PI32V2_ST_W_IMM:
        tcg_gen_qemu_st_i32(tcg_constant_i32(insn.extra), gen_address(insn),
                            0, MO_LEUL);
        break;
    case PI32V2_LOGIC_W_R:
    case PI32V2_LOGIC_W_BIT_R: {
        TCGv_i32 addr = gen_address(insn);
        TCGv_i32 value = tcg_temp_new_i32();
        TCGv_i32 mask = regs[insn.rd];

        if (insn.op == PI32V2_LOGIC_W_BIT_R) {
            mask = tcg_temp_new_i32();
            tcg_gen_andi_i32(mask, regs[insn.rd], 31);
            tcg_gen_shl_i32(mask, tcg_constant_i32(1), mask);
        }
        tcg_gen_qemu_ld_i32(value, addr, 0, MO_LEUL);
        switch (insn.extra) {
        case 0:
            tcg_gen_or_i32(value, value, mask);
            break;
        case 1:
            tcg_gen_xor_i32(value, value, mask);
            break;
        case 2:
            tcg_gen_and_i32(value, value, mask);
            break;
        case 3:
            tcg_gen_andc_i32(value, value, mask);
            break;
        }
        tcg_gen_qemu_st_i32(value, addr, 0, MO_LEUL);
        break;
    }
    case PI32V2_OR_W_IMM:
    case PI32V2_XOR_W_IMM:
    case PI32V2_AND_W_IMM:
    case PI32V2_ADD_W_R:
    case PI32V2_SUB_W_R:
    case PI32V2_ADD_W_IMM: {
        TCGv_i32 addr = gen_address(insn);
        TCGv_i32 value = tcg_temp_new_i32();

        tcg_gen_qemu_ld_i32(value, addr, 0, MO_LEUL);
        if (insn.op == PI32V2_OR_W_IMM) {
            tcg_gen_ori_i32(value, value, insn.extra);
        } else if (insn.op == PI32V2_XOR_W_IMM) {
            tcg_gen_xori_i32(value, value, insn.extra);
        } else if (insn.op == PI32V2_ADD_W_IMM) {
            tcg_gen_addi_i32(value, value, insn.extra);
        } else if (insn.op == PI32V2_ADD_W_R) {
            tcg_gen_add_i32(value, value, regs[insn.rd]);
        } else if (insn.op == PI32V2_SUB_W_R) {
            tcg_gen_sub_i32(value, value, regs[insn.rd]);
        } else {
            tcg_gen_andi_i32(value, value, insn.extra);
        }
        tcg_gen_qemu_st_i32(value, addr, 0, MO_LEUL);
        break;
    }
    case PI32V2_LD_BU:
        tcg_gen_qemu_ld_i32(regs[insn.rd], gen_address(insn), 0, MO_UB);
        break;
    case PI32V2_LD_BU_POST:
        gen_load_post(insn, MO_UB);
        break;
    case PI32V2_LD_BS:
        tcg_gen_qemu_ld_i32(regs[insn.rd], gen_address(insn), 0, MO_SB);
        break;
    case PI32V2_LD_BS_POST:
        gen_load_post(insn, MO_SB);
        break;
    case PI32V2_LD_BU_PRE:
    case PI32V2_LD_BS_PRE:
        gen_load_pre(insn, gen_address(insn),
                     insn.op == PI32V2_LD_BS_PRE ? MO_SB : MO_UB);
        break;
    case PI32V2_LD_BU_PRE_REG:
    case PI32V2_LD_BS_PRE_REG:
    case PI32V2_ST_B_PRE_REG: {
        TCGv_i32 addr = tcg_temp_new_i32();

        tcg_gen_add_i32(addr, regs[insn.rs], regs[insn.extra]);
        if (insn.op == PI32V2_ST_B_PRE_REG) {
            tcg_gen_qemu_st_i32(regs[insn.rd], addr, 0, MO_UB);
            tcg_gen_mov_i32(regs[insn.rs], addr);
        } else {
            gen_load_pre(insn, addr,
                         insn.op == PI32V2_LD_BS_PRE_REG ? MO_SB : MO_UB);
        }
        break;
    }
    case PI32V2_LD_HU_POST:
        gen_load_post(insn, MO_LEUW);
        break;
    case PI32V2_LD_HS_POST:
        gen_load_post(insn, MO_LESW);
        break;
    case PI32V2_LD_BU_POST_REG:
    case PI32V2_LD_HU_POST_REG:
    case PI32V2_LD_HS_POST_REG: {
        TCGv_i32 base = regs[insn.rs];
        TCGv_i32 dest = regs[insn.rd];
        TCGv_i32 updated = NULL;
        MemOp op = MO_UB;

        if (insn.op != PI32V2_LD_BU_POST_REG) {
            op = insn.op == PI32V2_LD_HS_POST_REG ? MO_LESW : MO_LEUW;
        }

        if (insn.rd != insn.rs) {
            updated = tcg_temp_new_i32();
            tcg_gen_add_i32(updated, base, regs[insn.extra]);
        }
        tcg_gen_qemu_ld_i32(dest, base, 0, op);
        if (updated) {
            tcg_gen_mov_i32(base, updated);
        }
        break;
    }
    case PI32V2_LD_W_POST:
        gen_load_post(insn, MO_LEUL);
        break;
    case PI32V2_REP_COPY_POST:
    case PI32V2_REP_COPY_POST_LONG_STORE: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });
        PI32V2Insn store = insn.op == PI32V2_REP_COPY_POST ?
            pi32v2_decode((uint16_t[3]) { insn.extra >> 16 }) :
            (PI32V2Insn){ .rd = insn.rd, .rs = insn.rs,
                          .imm = (int16_t)(insn.extra >> 16) };
        MemOp size;

        switch (load.op) {
        case PI32V2_LD_BU_POST:
            size = MO_UB;
            break;
        case PI32V2_LD_HU_POST:
            size = MO_LEUW;
            break;
        case PI32V2_LD_W_POST:
            size = MO_LEUL;
            break;
        default:
            g_assert_not_reached();
        }

        gen_rep_copy_post(load, store, insn.imm, size);
        break;
    }
    case PI32V2_REP_COPY_POST_LONG_LOAD: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra & 0xffff });
        MemOp size = store.op == PI32V2_ST_W_POST ? MO_LEUL : MO_UB;

        gen_rep_copy_post(insn, store, insn.extra >> 16, size);
        break;
    }
    case PI32V2_REP_COPY_POST_LONG_BYTE: {
        PI32V2Insn store = {
            .rd = insn.rd,
            .rs = (insn.extra >> 16) & 15,
            .imm = (int16_t)insn.extra,
        };

        gen_rep_copy_post(insn, store, insn.extra >> 24, MO_UB);
        break;
    }
    case PI32V2_REP_ADD_ST_W: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 counter = regs[insn.extra >> 16];
        TCGLabel *done = gen_new_label();

        if (remaining) {
            goto unsupported;
        }
        tcg_gen_movi_i32(pc, next);
        tcg_gen_brcondi_i32(TCG_COND_EQ, counter, 0, done);
        tcg_gen_qemu_st_i32(regs[store.rd], gen_address(store), 0, MO_LEUL);
        gen_add(regs[insn.rd], regs[insn.rs], tcg_constant_i32(insn.imm));
        tcg_gen_subi_i32(counter, counter, 1);
        /* Yield at the TB boundary between iterations of a guest loop. */
        tcg_gen_movcond_i32(TCG_COND_NE, pc, counter, tcg_constant_i32(0),
                            tcg_constant_i32(start), pc);
        gen_set_label(done);
        goto finish;
    }
    case PI32V2_ST_B:
        tcg_gen_qemu_st_i32(regs[insn.rd], gen_address(insn), 0, MO_UB);
        break;
    case PI32V2_LD_HU:
        tcg_gen_qemu_ld_i32(regs[insn.rd], gen_address(insn), 0, MO_LEUW);
        break;
    case PI32V2_LD_HS:
        tcg_gen_qemu_ld_i32(regs[insn.rd], gen_address(insn), 0, MO_LESW);
        break;
    case PI32V2_ST_H:
        tcg_gen_qemu_st_i32(regs[insn.rd], gen_address(insn), 0, MO_LEUW);
        break;
    case PI32V2_ST_H_HI:
    case PI32V2_ST_H_HI_POST: {
        bool post = insn.op == PI32V2_ST_H_HI_POST;
        TCGv_i32 base = regs[insn.rs];
        TCGv_i32 value = tcg_temp_new_i32();

        tcg_gen_shri_i32(value, regs[insn.rd], 16);
        tcg_gen_qemu_st_i32(value, post ? base : gen_address(insn), 0, MO_LEUW);
        if (post) {
            tcg_gen_addi_i32(base, base, insn.imm);
        }
        break;
    }
    case PI32V2_LD_W:
        tcg_gen_qemu_ld_i32(regs[insn.rd], gen_address(insn), 0, MO_LEUL);
        break;
    case PI32V2_ST_W:
        tcg_gen_qemu_st_i32(regs[insn.rd], gen_address(insn), 0, MO_LEUL);
        break;
    case PI32V2_LD_W_PRE:
    case PI32V2_LD_HU_PRE:
    case PI32V2_ST_W_PRE:
    case PI32V2_ST_H_PRE:
    case PI32V2_ST_B_PRE:
    case PI32V2_LD_W_PRE_REG:
    case PI32V2_ST_W_PRE_REG: {
        TCGv_i32 addr = tcg_temp_new_i32();
        MemOp op = MO_LEUL;

        if (insn.op == PI32V2_LD_W_PRE_REG || insn.op == PI32V2_ST_W_PRE_REG) {
            tcg_gen_add_i32(addr, regs[insn.rs], regs[insn.extra]);
        } else {
            tcg_gen_addi_i32(addr, regs[insn.rs], insn.imm);
        }
        if (insn.op == PI32V2_LD_W_PRE_REG || insn.op == PI32V2_LD_W_PRE ||
            insn.op == PI32V2_LD_HU_PRE) {
            gen_load_pre(insn, addr, insn.op == PI32V2_LD_HU_PRE ? MO_LEUW : MO_LEUL);
            break;
        }
        if (insn.op == PI32V2_ST_H_PRE) {
            op = MO_LEUW;
        } else if (insn.op == PI32V2_ST_B_PRE) {
            op = MO_UB;
        }
        tcg_gen_qemu_st_i32(regs[insn.rd], addr, 0, op);
        tcg_gen_mov_i32(regs[insn.rs], addr);
        break;
    }
    case PI32V2_LOAD_MULTIPLE:
    case PI32V2_LOAD_MULTIPLE_PRE:
    case PI32V2_STORE_MULTIPLE: {
        TCGv_i32 addr = tcg_temp_new_i32();
        TCGv_i32 base = regs[insn.rs];
        bool load = insn.op != PI32V2_STORE_MULTIPLE;
        unsigned offset = 0;

        if (insn.op == PI32V2_LOAD_MULTIPLE_PRE) {
            base = tcg_temp_new_i32();
            /* A listed base register receives its loaded value. */
            tcg_gen_subi_i32(base, regs[insn.rs], ctpop16(insn.extra) * 4);
        } else if (load && (insn.extra & BIT(insn.rs))) {
            /* Keep the input address for loads after the base is overwritten. */
            base = tcg_temp_new_i32();
            tcg_gen_mov_i32(base, regs[insn.rs]);
        }
        for (unsigned reg = 0; reg < PI32V2_NUM_REGS; reg++) {
            if (insn.extra & BIT(reg)) {
                tcg_gen_addi_i32(addr, base, offset);
                if (load) {
                    tcg_gen_qemu_ld_i32(regs[reg], addr, 0, MO_LEUL);
                } else {
                    tcg_gen_qemu_st_i32(regs[reg], addr, 0, MO_LEUL);
                }
                offset += 4;
            }
        }
        break;
    }
    case PI32V2_LD_W_INDEX:
    case PI32V2_LD_BU_INDEX:
    case PI32V2_LD_BS_INDEX:
    case PI32V2_LD_HU_INDEX:
    case PI32V2_LD_HS_INDEX:
    case PI32V2_ST_B_INDEX:
    case PI32V2_ST_H_INDEX:
    case PI32V2_ST_H_HI_INDEX:
    case PI32V2_ST_W_INDEX: {
        TCGv_i32 addr = tcg_temp_new_i32();

        tcg_gen_shli_i32(addr, regs[insn.extra], insn.imm);
        tcg_gen_add_i32(addr, regs[insn.rs], addr);
        if (insn.op == PI32V2_LD_W_INDEX || insn.op == PI32V2_LD_BU_INDEX ||
            insn.op == PI32V2_LD_BS_INDEX || insn.op == PI32V2_LD_HU_INDEX ||
            insn.op == PI32V2_LD_HS_INDEX) {
            MemOp op = insn.op == PI32V2_LD_BU_INDEX ? MO_UB :
                       insn.op == PI32V2_LD_BS_INDEX ? MO_SB :
                       insn.op == PI32V2_LD_HU_INDEX ? MO_LEUW :
                       insn.op == PI32V2_LD_HS_INDEX ? MO_LESW : MO_LEUL;

            tcg_gen_qemu_ld_i32(regs[insn.rd], addr, 0, op);
        } else if (insn.op == PI32V2_ST_H_HI_INDEX) {
            TCGv_i32 high = tcg_temp_new_i32();

            tcg_gen_shri_i32(high, regs[insn.rd], 16);
            tcg_gen_qemu_st_i32(high, addr, 0, MO_LEUW);
        } else {
            MemOp op = insn.op == PI32V2_ST_B_INDEX ? MO_UB :
                       insn.op == PI32V2_ST_H_INDEX ? MO_LEUW : MO_LEUL;

            tcg_gen_qemu_st_i32(regs[insn.rd], addr, 0, op);
        }
        break;
    }
    case PI32V2_ST_W_POST:
    case PI32V2_ST_B_POST:
    case PI32V2_ST_H_POST:
    case PI32V2_REP_ST_B_POST:
    case PI32V2_REP_ST_H_POST:
    case PI32V2_REP_ST_W_POST: {
        unsigned count = insn.extra ? insn.extra : 1;
        MemOp op = (insn.op == PI32V2_ST_B_POST ||
                    insn.op == PI32V2_REP_ST_B_POST) ? MO_UB :
                   (insn.op == PI32V2_ST_H_POST ||
                    insn.op == PI32V2_REP_ST_H_POST) ? MO_LEUW : MO_LEUL;
        TCGv_i32 base = regs[insn.rs];

        for (unsigned i = 0; i < count; i++) {
            tcg_gen_qemu_st_i32(regs[insn.rd], base, 0, op);
            tcg_gen_addi_i32(base, base, insn.imm);
        }
        break;
    }
    case PI32V2_LD_HU_PRE_REG:
    case PI32V2_LD_HS_PRE_REG:
    case PI32V2_ST_H_PRE_REG: {
        TCGv_i32 addr = tcg_temp_new_i32();

        tcg_gen_add_i32(addr, regs[insn.rs], regs[insn.extra]);
        if (insn.op == PI32V2_ST_H_PRE_REG) {
            tcg_gen_qemu_st_i32(regs[insn.rd], addr, 0, MO_LEUW);
            tcg_gen_mov_i32(regs[insn.rs], addr);
        } else {
            gen_load_pre(insn, addr,
                         insn.op == PI32V2_LD_HS_PRE_REG ? MO_LESW : MO_LEUW);
        }
        break;
    }
    case PI32V2_ST_H_POST_REG:
    case PI32V2_ST_H_HI_POST_REG: {
        TCGv_i32 value = regs[insn.rd];

        if (insn.op == PI32V2_ST_H_HI_POST_REG) {
            value = tcg_temp_new_i32();
            tcg_gen_shri_i32(value, regs[insn.rd], 16);
        }
        tcg_gen_qemu_st_i32(value, regs[insn.rs], 0, MO_LEUW);
        tcg_gen_add_i32(regs[insn.rs], regs[insn.rs], regs[insn.extra]);
        break;
    }
    case PI32V2_ST_W_SP:
    case PI32V2_ST_B_SP:
    case PI32V2_ST_H_SP:
        tcg_gen_qemu_st_i32(regs[insn.rd], gen_stack_address(insn.imm),
                            0, insn.op == PI32V2_ST_B_SP ? MO_UB :
                               insn.op == PI32V2_ST_H_SP ? MO_LEUW : MO_LEUL);
        break;
    case PI32V2_LD_W_SP:
    case PI32V2_LD_BU_SP:
    case PI32V2_LD_HU_SP:
    case PI32V2_LD_HS_SP: {
        MemOp op = insn.op == PI32V2_LD_BU_SP ? MO_UB :
                   insn.op == PI32V2_LD_HU_SP ? MO_LEUW :
                   insn.op == PI32V2_LD_HS_SP ? MO_LESW : MO_LEUL;

        tcg_gen_qemu_ld_i32(regs[insn.rd], gen_stack_address(insn.imm),
                            0, op);
        break;
    }
    case PI32V2_ST_D_POST: {
        TCGv_i64 pair = tcg_temp_new_i64();
        TCGv_i32 base = regs[insn.rs];
        TCGv_i32 next = tcg_temp_new_i32();

        tcg_gen_addi_i32(next, base, insn.imm);
        /* The high source word sees writeback when it aliases the base. */
        tcg_gen_concat_i32_i64(pair, regs[insn.rd],
                               insn.rs == insn.rd + 1 ? next
                                                      : regs[insn.rd + 1]);
        tcg_gen_qemu_st_i64(pair, base, 0, MO_LEUQ);
        tcg_gen_mov_i32(base, next);
        break;
    }
    case PI32V2_LD_D_PRE_REG: {
        TCGv_i32 addr = tcg_temp_new_i32();
        TCGv_i64 pair = tcg_temp_new_i64();

        tcg_gen_add_i32(addr, regs[insn.rs], regs[insn.extra]);
        tcg_gen_qemu_ld_i64(pair, addr, 0, MO_LEUQ);
        if (insn.rs != insn.rd && insn.rs != insn.rd + 1) {
            tcg_gen_mov_i32(regs[insn.rs], addr);
        }
        tcg_gen_extr_i64_i32(regs[insn.rd], regs[insn.rd + 1], pair);
        break;
    }
    case PI32V2_LD_D:
    case PI32V2_LD_D_SP:
    case PI32V2_ST_D:
    case PI32V2_ST_D_SP: {
        TCGv_i64 pair = tcg_temp_new_i64();
        TCGv_i32 addr = (insn.op == PI32V2_ST_D_SP || insn.op == PI32V2_LD_D_SP) ?
                        gen_stack_address(insn.imm) : gen_address(insn);

        if (insn.op == PI32V2_LD_D || insn.op == PI32V2_LD_D_SP) {
            tcg_gen_qemu_ld_i64(pair, addr, 0, MO_LEUQ);
            tcg_gen_extr_i64_i32(regs[insn.rd], regs[insn.rd + 1], pair);
        } else {
            tcg_gen_concat_i32_i64(pair, regs[insn.rd], regs[insn.rd + 1]);
            tcg_gen_qemu_st_i64(pair, addr, 0, MO_LEUQ);
        }
        break;
    }
    case PI32V2_ADD_S14_ST_W_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        bool post = store.op == PI32V2_ST_B_POST;
        TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                        gen_stack_address(store.imm) :
                        post ? regs[store.rs] : gen_address(store);

        /* The store samples its address and data before ADD writes back. */
        tcg_gen_qemu_st_i32(regs[store.rd], addr, 0,
                            (post || store.op == PI32V2_ST_B) ? MO_UB :
                            store.op == PI32V2_ST_H ? MO_LEUW : MO_LEUL);
        if (post) {
            tcg_gen_addi_i32(addr, addr, store.imm);
        }
        gen_add(regs[insn.rd], regs[insn.rs], tcg_constant_i32(insn.imm));
        break;
    }
    case PI32V2_ADD_S14_LD_SP_PAR:
    case PI32V2_ADD_S14_LD_PAR:
    case PI32V2_ADD_MODIMM_LD_W_PAR:
    case PI32V2_ADD_S14_LD_W_POST_PAR: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 value = tcg_temp_new_i32();
        TCGv_i32 lhs = tcg_temp_new_i32();

        tcg_gen_mov_i32(lhs, regs[insn.rs]);
        if (load.op == PI32V2_LD_W_POST || load.op == PI32V2_LD_BU_POST) {
            tcg_gen_qemu_ld_i32(value, regs[load.rs], 0,
                                load.op == PI32V2_LD_BU_POST ? MO_UB : MO_LEUL);
            tcg_gen_addi_i32(regs[load.rs], regs[load.rs], load.imm);
        } else if (load.op != PI32V2_LD_W_SP) {
            MemOp op = load.op == PI32V2_LD_BU ? MO_UB :
                       load.op == PI32V2_LD_HU ? MO_LEUW : MO_LEUL;

            tcg_gen_qemu_ld_i32(value, gen_address(load), 0, op);
        } else {
            tcg_gen_qemu_ld_i32(value, gen_stack_address(load.imm), 0, MO_LEUL);
        }
        gen_add(regs[insn.rd], lhs, tcg_constant_i32(insn.imm));
        if (load.rd != insn.rd) {
            tcg_gen_mov_i32(regs[load.rd], value);
        }
        break;
    }
    case PI32V2_ADD_RRI:
    case PI32V2_ADD_S14_RRI:
    case PI32V2_ADD_MODIMM:
    case PI32V2_ADD_NEG7:
    case PI32V2_ADD_COMPACT_U7:
        gen_add(regs[insn.rd], regs[insn.rs], tcg_constant_i32(insn.imm));
        break;
    case PI32V2_RSUB_MODIMM:
        gen_add_sub(regs[insn.rd], tcg_constant_i32(insn.imm), regs[insn.rs], true);
        break;
    case PI32V2_RSUB_MODIMM_MEM_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = mem.op == PI32V2_LD_W ? gen_address(mem) :
                        gen_stack_address(mem.imm);
        TCGv_i32 value = NULL;

        if (mem.op == PI32V2_ST_W_SP) {
            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
        } else {
            value = tcg_temp_new_i32();
            tcg_gen_qemu_ld_i32(value, addr, 0, MO_LEUL);
        }
        gen_add_sub(regs[insn.rd], tcg_constant_i32(insn.imm), regs[insn.rs],
                    true);
        if (value && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], value);
        }
        break;
    }
    case PI32V2_SUB_MODIMM:
        gen_add_sub(regs[insn.rd], regs[insn.rs], tcg_constant_i32(insn.imm), true);
        break;
    case PI32V2_ADD_RR:
        gen_add(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
        break;
    case PI32V2_ADD_RRR:
    case PI32V2_SUB_RRR:
        gen_add_sub(regs[insn.rd], regs[insn.rs], regs[insn.extra],
                    insn.op == PI32V2_SUB_RRR);
        break;
    case PI32V2_ADD_RRR_LD_BU_POST_PAR: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });

        gen_load_post(load, MO_UB);
        gen_add(regs[insn.rd], regs[insn.rs], regs[insn.imm]);
        break;
    }
    case PI32V2_ADD_RRR_LD_W_PAR:
    case PI32V2_ADD_RRR_LD_BU_PAR:
    case PI32V2_SUB_RRR_LD_W_PAR:
    case PI32V2_ADD_RR_LD_W_PAR:
    case PI32V2_ADD_RR_LD_BU_PAR:
    case PI32V2_ADD_RR_LD_HU_PAR: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 value = tcg_temp_new_i32();
        TCGv_i32 addr = load.op == PI32V2_LD_W_SP ?
                        gen_stack_address(load.imm) : gen_address(load);
        MemOp op = MO_LEUL;

        if (load.op == PI32V2_LD_BU) {
            op = MO_UB;
        } else if (load.op == PI32V2_LD_HU) {
            op = MO_LEUW;
        }
        tcg_gen_qemu_ld_i32(value, addr, 0, op);
        gen_add_sub(regs[insn.rd], regs[insn.rs], regs[insn.imm],
                    insn.op == PI32V2_SUB_RRR_LD_W_PAR);
        if (load.rd != insn.rd) {
            tcg_gen_mov_i32(regs[load.rd], value);
        }
        break;
    }
    case PI32V2_ADD_RRR_ST_W_PAR:
    case PI32V2_ADD_RRR_ST_B_PAR:
    case PI32V2_ADD_RRR_ST_H_PAR:
    case PI32V2_SUB_RRR_ST_W_PAR:
    case PI32V2_SUB_RRR_ST_B_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                        gen_stack_address(store.imm) : gen_address(store);
        MemOp size = store.op == PI32V2_ST_H ? MO_LEUW :
                     store.op == PI32V2_ST_B ? MO_UB : MO_LEUL;

        /* The store uses the base and data from before arithmetic writeback. */
        tcg_gen_qemu_st_i32(regs[store.rd], addr, 0, size);
        gen_add_sub(regs[insn.rd], regs[insn.rs], regs[insn.imm],
                    insn.op == PI32V2_SUB_RRR_ST_W_PAR ||
                    insn.op == PI32V2_SUB_RRR_ST_B_PAR);
        break;
    }
    case PI32V2_ADD_RR_ST_W_PAR:
    case PI32V2_ADD_MODIMM_ST_W_PAR:
    case PI32V2_ADD_MODIMM_ST_B_PAR:
    case PI32V2_MUL_IMM_ST_W_PAR:
    case PI32V2_OR_IMM_ST_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                        gen_stack_address(store.imm) : gen_address(store);
        MemOp size = store.op == PI32V2_ST_H ? MO_LEUW :
                     store.op == PI32V2_ST_B ? MO_UB : MO_LEUL;

        tcg_gen_qemu_st_i32(regs[store.rd], addr, 0, size);
        if (insn.op == PI32V2_ADD_RR_ST_W_PAR) {
            gen_add(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
            break;
        }
        if (insn.op == PI32V2_ADD_MODIMM_ST_W_PAR ||
            insn.op == PI32V2_ADD_MODIMM_ST_B_PAR) {
            gen_add(regs[insn.rd], regs[insn.rs], tcg_constant_i32(insn.imm));
            break;
        }
        if (insn.op == PI32V2_MUL_IMM_ST_W_PAR) {
            tcg_gen_muli_i32(regs[insn.rd], regs[insn.rs], insn.imm);
            goto set_nz;
        }
        tcg_gen_ori_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        goto set_nz;
    }
    case PI32V2_XOR_RR_ST_W_SP_PAR:
    case PI32V2_XOR_IMM_ST_W_SP_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });

        tcg_gen_qemu_st_i32(regs[store.rd], gen_stack_address(store.imm), 0,
                            MO_LEUL);
        if (insn.op == PI32V2_XOR_RR_ST_W_SP_PAR) {
            tcg_gen_xor_i32(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
        } else {
            tcg_gen_xori_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        }
        goto set_nz;
    }
    case PI32V2_DIV_S_RRR:
    case PI32V2_DIV_U_RRR:
    case PI32V2_DIV_S_LD_SP_PAR:
    case PI32V2_DIV_U_LD_W_PAR:
    case PI32V2_DIV_U_LD_BU_PAR:
    case PI32V2_DIV_S_LD_BU_PAR:
    case PI32V2_DIV_U_ST_W_PAR:
    case PI32V2_DIV_S_MEM_W_PAR: {
        TCGv_i32 loaded = NULL;
        PI32V2Insn mem;
        TCGv_i32 divisor = regs[insn.extra];
        TCGv_i32 safe_divisor = tcg_temp_new_i32();
        TCGv_i32 quotient = tcg_temp_new_i32();
        TCGv_i32 zero = tcg_constant_i32(0);

        if (insn.op != PI32V2_DIV_S_RRR && insn.op != PI32V2_DIV_U_RRR) {
            mem = pi32v2_decode((uint16_t[3]){ insn.imm });
            if (mem.op == PI32V2_ST_W || mem.op == PI32V2_ST_W_SP) {
                TCGv_i32 addr = mem.op == PI32V2_ST_W_SP ?
                                gen_stack_address(mem.imm) : gen_address(mem);

                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            } else {
                TCGv_i32 addr = mem.op == PI32V2_LD_W_SP ?
                                gen_stack_address(mem.imm) : gen_address(mem);

                loaded = tcg_temp_new_i32();
                tcg_gen_qemu_ld_i32(loaded, addr, 0,
                                    mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
            }
        }
        tcg_gen_movcond_i32(TCG_COND_EQ, safe_divisor, divisor, zero,
                            tcg_constant_i32(1), divisor);
        if (insn.op == PI32V2_DIV_S_RRR || insn.op == PI32V2_DIV_S_LD_SP_PAR ||
            insn.op == PI32V2_DIV_S_MEM_W_PAR || insn.op == PI32V2_DIV_S_LD_BU_PAR) {
            TCGv_i64 dividend = tcg_temp_new_i64();
            TCGv_i64 divisor64 = tcg_temp_new_i64();

            /* Widen so INT32_MIN / -1 wraps at writeback. */
            tcg_gen_ext_i32_i64(dividend, regs[insn.rs]);
            tcg_gen_ext_i32_i64(divisor64, safe_divisor);
            tcg_gen_div_i64(dividend, dividend, divisor64);
            tcg_gen_extrl_i64_i32(quotient, dividend);
        } else {
            tcg_gen_divu_i32(quotient, regs[insn.rs], safe_divisor);
        }
        tcg_gen_movcond_i32(TCG_COND_EQ, regs[insn.rd], divisor, zero,
                            zero, quotient);
        if (loaded && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        goto set_nz;
    }
    case PI32V2_AND_IMM_ST_SP_PAR:
    case PI32V2_EXT_B_U_ST_SP_PAR:
    case PI32V2_EXT_B_S_ST_PAR:
    case PI32V2_EXT_L_U_ST_SP_PAR:
    case PI32V2_OR_RR_ST_SP_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                        gen_stack_address(store.imm) : gen_address(store);

        tcg_gen_qemu_st_i32(regs[store.rd], addr, 0,
                            store.op == PI32V2_ST_B ? MO_UB :
                            store.op == PI32V2_ST_H ? MO_LEUW : MO_LEUL);
        if (insn.op == PI32V2_AND_IMM_ST_SP_PAR) {
            tcg_gen_andi_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        } else if (insn.op == PI32V2_OR_RR_ST_SP_PAR) {
            tcg_gen_or_i32(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
        } else if (insn.op == PI32V2_EXT_L_U_ST_SP_PAR) {
            tcg_gen_ext16u_i32(regs[insn.rd], regs[insn.rs]);
        } else if (insn.op == PI32V2_EXT_B_S_ST_PAR) {
            tcg_gen_ext8s_i32(regs[insn.rd], regs[insn.rs]);
        } else {
            tcg_gen_ext8u_i32(regs[insn.rd], regs[insn.rs]);
        }
        goto set_nz;
    }
    case PI32V2_AND_IMM_LD_BU_PAR:
    case PI32V2_AND_IMM_LD_HU_PAR:
    case PI32V2_AND_IMM_LD_W_PAR:
    case PI32V2_OR_IMM_LD_BU_PAR:
    case PI32V2_OR_IMM_LD_W_PAR:
    case PI32V2_XOR_IMM_LD_PAR:
    case PI32V2_OR_RR_LD_BU_PAR:
    case PI32V2_OR_RR_LD_HU_PAR:
    case PI32V2_OR_RR_LD_W_PAR:
    case PI32V2_OR_RR_LD_W_SP_PAR:
    case PI32V2_XOR_RR_LD_W_PAR:
    case PI32V2_EXT_L_U_LD_PAR:
    case PI32V2_EXT_L_S_LD_W_SP_PAR:
    case PI32V2_EXT_L_S_LD_HU_PAR:
    case PI32V2_EXT_B_U_LD_HU_PAR:
    case PI32V2_EXT_B_U_LD_BU_PAR:
    case PI32V2_EXT_B_U_LD_W_PAR:
    case PI32V2_EXT_B_U_LD_W_SP_PAR: {
        PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 extended = tcg_temp_new_i32();
        bool stack_load = load.op == PI32V2_LD_W_SP;

        if (insn.op == PI32V2_AND_IMM_LD_BU_PAR ||
            insn.op == PI32V2_AND_IMM_LD_HU_PAR ||
            insn.op == PI32V2_AND_IMM_LD_W_PAR) {
            tcg_gen_andi_i32(extended, regs[insn.rs], insn.imm);
        } else if (insn.op == PI32V2_OR_IMM_LD_BU_PAR ||
                   insn.op == PI32V2_OR_IMM_LD_W_PAR) {
            tcg_gen_ori_i32(extended, regs[insn.rs], insn.imm);
        } else if (insn.op == PI32V2_XOR_IMM_LD_PAR) {
            tcg_gen_xori_i32(extended, regs[insn.rs], insn.imm);
        } else if (insn.op == PI32V2_OR_RR_LD_BU_PAR ||
                   insn.op == PI32V2_OR_RR_LD_HU_PAR ||
                   insn.op == PI32V2_OR_RR_LD_W_PAR ||
                   insn.op == PI32V2_OR_RR_LD_W_SP_PAR) {
            tcg_gen_or_i32(extended, regs[insn.rd], regs[insn.rs]);
        } else if (insn.op == PI32V2_XOR_RR_LD_W_PAR) {
            tcg_gen_xor_i32(extended, regs[insn.rd], regs[insn.rs]);
        } else if (insn.op == PI32V2_EXT_L_U_LD_PAR) {
            tcg_gen_ext16u_i32(extended, regs[insn.rs]);
        } else if (insn.op == PI32V2_EXT_L_S_LD_W_SP_PAR ||
                   insn.op == PI32V2_EXT_L_S_LD_HU_PAR) {
            tcg_gen_ext16s_i32(extended, regs[insn.rs]);
        } else {
            tcg_gen_ext8u_i32(extended, regs[insn.rs]);
        }
        tcg_gen_qemu_ld_i32(regs[load.rd], stack_load ?
                            gen_stack_address(load.imm) : gen_address(load), 0,
                            stack_load || load.op == PI32V2_LD_W ? MO_LEUL :
                            load.op == PI32V2_LD_HU ? MO_LEUW : MO_UB);
        tcg_gen_mov_i32(regs[insn.rd], extended);
        goto set_nz;
    }
    case PI32V2_MUL_RR:
        tcg_gen_mul_i32(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
        goto set_nz;
    case PI32V2_MUL_IMM:
        tcg_gen_muli_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        goto set_nz;
    case PI32V2_MUL_RRR:
        tcg_gen_mul_i32(regs[insn.rd], regs[insn.rs], regs[insn.extra]);
        goto set_nz;
    case PI32V2_MUL_RRR_MEM_W_PAR:
    case PI32V2_MUL_RRR_ST_B_PAR:
    case PI32V2_MUL_RRR_ST_W_SP_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.imm });
        TCGv_i32 loaded = NULL;

        if (mem.op == PI32V2_LD_W || mem.op == PI32V2_LD_W_SP) {
            TCGv_i32 addr = mem.op == PI32V2_LD_W_SP ?
                            gen_stack_address(mem.imm) : gen_address(mem);

            loaded = tcg_temp_new_i32();
            tcg_gen_qemu_ld_i32(loaded, addr, 0, MO_LEUL);
        } else {
            TCGv_i32 addr = mem.op == PI32V2_ST_W_SP ?
                            gen_stack_address(mem.imm) : gen_address(mem);

            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0,
                                mem.op == PI32V2_ST_B ? MO_UB : MO_LEUL);
        }
        tcg_gen_mul_i32(regs[insn.rd], regs[insn.rs], regs[insn.extra]);
        if (loaded && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        goto set_nz;
    }
    case PI32V2_DIV_S_PAIR:
    case PI32V2_DIV_U_PAIR: {
        TCGv_i64 dividend = tcg_temp_new_i64();
        TCGv_i64 divisor = tcg_temp_new_i64();
        TCGv_i64 safe_divisor = tcg_temp_new_i64();
        TCGv_i64 quotient = tcg_temp_new_i64();
        TCGv_i64 zero = tcg_constant_i64(0);
        TCGv_i64 one = tcg_constant_i64(1);
        bool is_signed = insn.op == PI32V2_DIV_S_PAIR;

        tcg_gen_concat_i32_i64(dividend, regs[insn.rs], regs[insn.rs + 1]);
        if (is_signed) {
            tcg_gen_ext_i32_i64(divisor, regs[insn.extra]);
        } else {
            tcg_gen_extu_i32_i64(divisor, regs[insn.extra]);
        }
        tcg_gen_movcond_i64(TCG_COND_EQ, safe_divisor, divisor, zero,
                            one, divisor);
        if (is_signed) {
            TCGv_i64 min_divisor = tcg_temp_new_i64();

            /* INT64_MIN / -1 wraps to INT64_MIN on the guest. */
            tcg_gen_movcond_i64(TCG_COND_EQ, min_divisor, divisor,
                                tcg_constant_i64(-1), one, safe_divisor);
            tcg_gen_movcond_i64(TCG_COND_EQ, safe_divisor, dividend,
                                tcg_constant_i64(INT64_MIN), min_divisor,
                                safe_divisor);
            tcg_gen_div_i64(quotient, dividend, safe_divisor);
        } else {
            tcg_gen_divu_i64(quotient, dividend, safe_divisor);
        }
        tcg_gen_movcond_i64(TCG_COND_EQ, quotient, divisor, zero, zero, quotient);
        tcg_gen_extr_i64_i32(regs[insn.rd], regs[insn.rd + 1], quotient);
        break;
    }
    case PI32V2_MUL_U_PAIR_MEM_W_PAR:
    case PI32V2_MUL_S_PAIR_MEM_W_PAR:
    case PI32V2_MADD_U_PAIR_MEM_W_PAR:
    case PI32V2_MADD_S_PAIR_MEM_W_PAR:
    case PI32V2_MUL_PAIR:
    case PI32V2_MADD_PAIR: {
        bool paired = length == 6;
        bool signed_product = paired ? insn.op == PI32V2_MUL_S_PAIR_MEM_W_PAR ||
                                       insn.op == PI32V2_MADD_S_PAIR_MEM_W_PAR :
                                       insn.imm;
        bool accumulate = insn.op == PI32V2_MADD_PAIR ||
                          insn.op == PI32V2_MADD_U_PAIR_MEM_W_PAR ||
                          insn.op == PI32V2_MADD_S_PAIR_MEM_W_PAR;
        TCGv_i32 loaded = NULL;
        unsigned load_reg = 0;

        if (paired) {
            PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.imm });
            TCGv_i32 addr = gen_address(mem);

            /* Use the old registers and finish the access before writeback. */
            if (mem.op == PI32V2_LD_W) {
                loaded = tcg_temp_new_i32();
                load_reg = mem.rd;
                tcg_gen_qemu_ld_i32(loaded, addr, 0, MO_LEUL);
            } else {
                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            }
        }
        if (accumulate) {
            gen_madd_pair(insn, signed_product);
        } else if (signed_product) {
            tcg_gen_muls2_i32(regs[insn.rd], regs[insn.rd + 1],
                              regs[insn.rs], regs[insn.extra]);
        } else {
            tcg_gen_mulu2_i32(regs[insn.rd], regs[insn.rd + 1],
                              regs[insn.rs], regs[insn.extra]);
        }
        if (loaded && load_reg != insn.rd) {
            tcg_gen_mov_i32(regs[load_reg], loaded);
        }
        break;
    }
    case PI32V2_ADDC_RRR:
    case PI32V2_SUBC_RRR:
        gen_add_sub_carry(regs[insn.rd], regs[insn.rs], regs[insn.extra],
                          insn.op == PI32V2_SUBC_RRR, true);
        break;
    case PI32V2_SMAX_RRR:
    case PI32V2_UMAX_RRR:
    case PI32V2_UMIN_RRR:
    case PI32V2_SMIN_RRR: {
        TCGv_i32 result = regs[insn.rd];
        TCGv_i32 lhs = regs[insn.rs];
        TCGv_i32 rhs = regs[insn.extra];
        TCGv_i32 loaded = NULL;
        unsigned load_reg = insn.rd;

        if (length == 6) {
            PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.imm });
            bool stack = mem.op == PI32V2_LD_W_SP || mem.op == PI32V2_ST_W_SP;
            TCGv_i32 addr = stack ? gen_stack_address(mem.imm) : gen_address(mem);

            /* Access memory using the old registers, before either writeback. */
            if (mem.op == PI32V2_ST_W || mem.op == PI32V2_ST_W_SP) {
                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            } else {
                loaded = tcg_temp_new_i32();
                load_reg = mem.rd;
                tcg_gen_qemu_ld_i32(loaded, addr, 0, MO_LEUL);
            }
        }
        switch (insn.op) {
        case PI32V2_SMAX_RRR:
            tcg_gen_smax_i32(result, lhs, rhs);
            break;
        case PI32V2_UMAX_RRR:
            tcg_gen_umax_i32(result, lhs, rhs);
            break;
        case PI32V2_UMIN_RRR:
            tcg_gen_umin_i32(result, lhs, rhs);
            break;
        case PI32V2_SMIN_RRR:
            tcg_gen_smin_i32(result, lhs, rhs);
            break;
        default:
            g_assert_not_reached();
        }
        if (loaded && load_reg != insn.rd) {
            tcg_gen_mov_i32(regs[load_reg], loaded);
        }
        break;
    }
    case PI32V2_ABS_RR: {
        TCGv_i32 loaded = NULL;
        unsigned load_reg = 0;

        if (length == 6) {
            PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
            TCGv_i32 addr = mem.op == PI32V2_ST_W_SP ?
                            gen_stack_address(mem.imm) : gen_address(mem);

            if (mem.op == PI32V2_LD_W) {
                loaded = tcg_temp_new_i32();
                load_reg = mem.rd;
                tcg_gen_qemu_ld_i32(loaded, addr, 0, MO_LEUL);
            } else {
                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            }
        }
        tcg_gen_abs_i32(regs[insn.rd], regs[insn.rs]);
        /* Clamp the magnitude of INT32_MIN to the signed positive range. */
        tcg_gen_umin_i32(regs[insn.rd], regs[insn.rd], tcg_constant_i32(INT32_MAX));
        if (loaded) {
            tcg_gen_mov_i32(regs[load_reg], loaded);
        }
        break;
    }
    case PI32V2_AND_RR_ST_W_PAR: {
        PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.imm });

        tcg_gen_qemu_st_i32(regs[store.rd], gen_address(store), 0, MO_LEUL);
        tcg_gen_and_i32(regs[insn.rd], regs[insn.rs], regs[insn.extra]);
        goto set_nz;
    }
    case PI32V2_AND_RR_MEM_PAR:
    case PI32V2_AND_RRR_LD_SP_PAR:
    case PI32V2_LOGIC_RRR_W_PAR: {
        uint16_t suffix = insn.imm;
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ suffix });
        TCGv_i32 loaded = NULL;
        unsigned selector = insn.op == PI32V2_AND_RR_MEM_PAR ?
                            2 : insn.imm >> 16;

        /* Both operations read the original registers. Commit after access. */
        if (mem.op == PI32V2_ST_W || mem.op == PI32V2_ST_W_SP) {
            TCGv_i32 addr = mem.op == PI32V2_ST_W_SP ?
                            gen_stack_address(mem.imm) : gen_address(mem);

            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
        } else {
            TCGv_i32 addr = mem.op == PI32V2_LD_W_SP ?
                            gen_stack_address(mem.imm) : gen_address(mem);

            loaded = tcg_temp_new_i32();
            tcg_gen_qemu_ld_i32(loaded, addr, 0,
                               mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
        }
        gen_logic(regs[insn.rd], regs[insn.rs], regs[insn.extra], selector);
        if (loaded && insn.rd != mem.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        goto set_nz;
    }
    case PI32V2_SUB_RRR_LD_BU_PAR:
    case PI32V2_SUB_MEM_W_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
        TCGv_i32 loaded = tcg_temp_new_i32();

        if (mem.op == PI32V2_ST_W) {
            tcg_gen_qemu_st_i32(regs[mem.rd], gen_address(mem), 0, MO_LEUL);
        } else {
            tcg_gen_qemu_ld_i32(loaded, gen_address(mem), 0,
                                mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
        }
        gen_add_sub(regs[insn.rd], regs[insn.rs], regs[insn.imm], true);
        if (mem.op != PI32V2_ST_W && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        break;
    }
    case PI32V2_MUL_IMM_LD_BU_PAR:
    case PI32V2_MUL_IMM_LD_W_PAR:
    case PI32V2_MUL_RR_LD_BU_PAR:
    case PI32V2_MUL_RR_MEM_W_PAR: {
        PI32V2Insn mem = pi32v2_decode((uint16_t[3]){ insn.extra });
        bool stack = mem.op == PI32V2_LD_W_SP || mem.op == PI32V2_ST_W_SP;
        TCGv_i32 addr = stack ? gen_stack_address(mem.imm) : gen_address(mem);
        TCGv_i32 product = tcg_temp_new_i32();

        if (insn.op == PI32V2_MUL_RR_MEM_W_PAR || insn.op == PI32V2_MUL_RR_LD_BU_PAR) {
            tcg_gen_mul_i32(product, regs[insn.rd], regs[insn.rs]);
        } else {
            tcg_gen_muli_i32(product, regs[insn.rs], insn.imm);
        }
        if (mem.op == PI32V2_ST_W_SP) {
            tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
        } else {
            tcg_gen_qemu_ld_i32(regs[mem.rd], addr, 0,
                                mem.op == PI32V2_LD_BU ? MO_UB : MO_LEUL);
        }
        tcg_gen_mov_i32(regs[insn.rd], product);
        goto set_nz;
    }
    case PI32V2_UEXTRA:
    case PI32V2_UEXTRA_LD_BU_POST_PAR:
    case PI32V2_UEXTRA_LD_PAR:
    case PI32V2_UEXTRA_ST_W_SP_PAR:
    case PI32V2_UEXTRA_ST_PAR:
    case PI32V2_SEXTRA_ST_W_SP_PAR:
    case PI32V2_SEXTRA: {
        unsigned field_width = insn.extra & 31;
        unsigned width = MIN(field_width, 32 - insn.imm);
        TCGv_i32 src = regs[insn.rs];
        bool signed_extract = insn.op == PI32V2_SEXTRA ||
                              insn.op == PI32V2_SEXTRA_ST_W_SP_PAR;

        if (insn.op == PI32V2_UEXTRA_ST_W_SP_PAR ||
            insn.op == PI32V2_UEXTRA_ST_PAR ||
            insn.op == PI32V2_SEXTRA_ST_W_SP_PAR) {
            PI32V2Insn store = pi32v2_decode((uint16_t[3]) { insn.extra >> 16 });
            TCGv_i32 addr = store.op == PI32V2_ST_W_SP ?
                            gen_stack_address(store.imm) : gen_address(store);
            MemOp op = store.op == PI32V2_ST_B ? MO_UB : MO_LEUL;

            /* Store the original register before extraction writes back. */
            tcg_gen_qemu_st_i32(regs[store.rd], addr, 0, op);
        } else if (insn.op == PI32V2_UEXTRA_LD_BU_POST_PAR ||
                   insn.op == PI32V2_UEXTRA_LD_PAR) {
            PI32V2Insn load = pi32v2_decode((uint16_t[3]){ insn.extra >> 16 });

            src = tcg_temp_new_i32();
            tcg_gen_mov_i32(src, regs[insn.rs]);
            if (insn.op == PI32V2_UEXTRA_LD_PAR) {
                TCGv_i32 addr = load.op == PI32V2_LD_W_SP ?
                                gen_stack_address(load.imm) : gen_address(load);
                MemOp op = MO_LEUL;

                if (load.op == PI32V2_LD_BU) {
                    op = MO_UB;
                } else if (load.op == PI32V2_LD_HU) {
                    op = MO_LEUW;
                }
                tcg_gen_qemu_ld_i32(regs[load.rd], addr, 0, op);
            } else {
                gen_load_post(load, MO_UB);
            }
        }
        if (width && width == field_width && signed_extract) {
            tcg_gen_sextract_i32(regs[insn.rd], src, insn.imm, width);
        } else if (width) {
            tcg_gen_extract_i32(regs[insn.rd], src, insn.imm, width);
        } else {
            tcg_gen_movi_i32(regs[insn.rd], 0);
        }
        goto set_nz;
    }
    case PI32V2_AND_IMM:
        tcg_gen_andi_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        goto set_nz;
    case PI32V2_OR_BIT:
    case PI32V2_OR_IMM:
        tcg_gen_ori_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        goto set_nz;
    case PI32V2_XOR_BIT:
    case PI32V2_XOR_IMM:
        tcg_gen_xori_i32(regs[insn.rd], regs[insn.rs], insn.imm);
        goto set_nz;
    case PI32V2_EXT_L_U:
    case PI32V2_EXT_L_S:
    case PI32V2_EXT_B_U:
    case PI32V2_EXT_B_S:
        if (insn.op == PI32V2_EXT_L_S) {
            tcg_gen_ext16s_i32(regs[insn.rd], regs[insn.rs]);
        } else if (insn.op == PI32V2_EXT_B_U) {
            tcg_gen_ext8u_i32(regs[insn.rd], regs[insn.rs]);
        } else if (insn.op == PI32V2_EXT_B_S) {
            tcg_gen_ext8s_i32(regs[insn.rd], regs[insn.rs]);
        } else {
            tcg_gen_ext16u_i32(regs[insn.rd], regs[insn.rs]);
        }
        goto set_nz;
    case PI32V2_XOR_RR:
        tcg_gen_xor_i32(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
        goto set_nz;
    case PI32V2_AND_RR:
        tcg_gen_and_i32(regs[insn.rd], regs[insn.rd], regs[insn.rs]);
        goto set_nz;
    case PI32V2_NOT_RR:
        tcg_gen_not_i32(regs[insn.rd], regs[insn.rs]);
        goto set_nz;
    case PI32V2_LOGIC_RRR:
    case PI32V2_LOGIC_BIT_RRR:
    case PI32V2_AND_BIT_ST_W_SP_PAR: {
        TCGv_i32 rhs = regs[insn.extra];
        unsigned selector = insn.imm;

        if (insn.op == PI32V2_AND_BIT_ST_W_SP_PAR) {
            PI32V2Insn store = pi32v2_decode((uint16_t[3]){ insn.imm });

            tcg_gen_qemu_st_i32(regs[store.rd], gen_stack_address(store.imm),
                                0, MO_LEUL);
            selector = 2;
        }
        if (insn.op != PI32V2_LOGIC_RRR) {
            rhs = tcg_temp_new_i32();
            tcg_gen_andi_i32(rhs, regs[insn.extra], 31);
            tcg_gen_shl_i32(rhs, tcg_constant_i32(1), rhs);
        }
        gen_logic(regs[insn.rd], regs[insn.rs], rhs, selector);
        goto set_nz;
    }
    set_nz:
        nz = gen_nz(regs[insn.rd]);
        tcg_gen_andi_i32(flags, flags, PI32V2_FLAG_C | PI32V2_FLAG_V);
        tcg_gen_or_i32(flags, flags, nz);
        break;
    case PI32V2_FADD:
    case PI32V2_FSUB:
    case PI32V2_FMUL:
    case PI32V2_FDIV:
    case PI32V2_UTOF:
    case PI32V2_ITOF:
    case PI32V2_FTOI_EVEN:
    case PI32V2_FTOI_TRUNC:
    case PI32V2_FTOI_CEIL:
    case PI32V2_FTOI_FLOOR:
    case PI32V2_FTOU_TRUNC:
    case PI32V2_FTOF_TRUNC: {
        TCGv_i32 loaded = NULL;
        PI32V2Insn mem;

        if (insn.imm) {
            TCGv_i32 addr;

            mem = pi32v2_decode((uint16_t[3]){ insn.imm });
            addr = (mem.op == PI32V2_LD_W_SP || mem.op == PI32V2_ST_W_SP) ?
                   gen_stack_address(mem.imm) : gen_address(mem);
            if (mem.op == PI32V2_ST_W || mem.op == PI32V2_ST_W_SP) {
                tcg_gen_qemu_st_i32(regs[mem.rd], addr, 0, MO_LEUL);
            } else {
                loaded = tcg_temp_new_i32();
                tcg_gen_qemu_ld_i32(loaded, addr, 0, MO_LEUL);
            }
        }
        gen_helper_pi32v2_fp32(regs[insn.rd], tcg_constant_i32(insn.op),
                              regs[insn.rs], regs[insn.extra]);
        if (loaded && mem.rd != insn.rd) {
            tcg_gen_mov_i32(regs[mem.rd], loaded);
        }
        break;
    }
    case PI32V2_LI_U32:
    case PI32V2_LI_S16:
        tcg_gen_movi_i32(regs[insn.rd], insn.imm);
        break;
    case PI32V2_LI_SP:
        tcg_gen_movi_i32(sp, insn.imm);
        break;
    case PI32V2_LI_SSP:
        tcg_gen_movi_i32(ssp, insn.imm);
        break;
    case PI32V2_LI_USP:
        tcg_gen_movi_i32(usp, insn.imm);
        break;
    case PI32V2_LI_RETI:
        tcg_gen_movi_i32(reti, insn.imm);
        break;
    case PI32V2_BEQ_RR:
    case PI32V2_BNE_RR:
    case PI32V2_BFEQ_RR:
    case PI32V2_BFUNE_RR:
    case PI32V2_BGE_RR:
    case PI32V2_BLT_RR:
    case PI32V2_BFUGE_RR:
    case PI32V2_BFLT_RR:
    case PI32V2_BFGE_RR:
    case PI32V2_BFULT_RR:
    case PI32V2_BFGT_RR:
    case PI32V2_BFULE_RR:
    case PI32V2_BLE_RR:
    case PI32V2_BLES_RR:
    case PI32V2_BLTS_RR:
    case PI32V2_BGES_RR:
    case PI32V2_BGTS_RR:
    case PI32V2_BGT_RR:
    case PI32V2_BEQZ:
    case PI32V2_BNEZ:
    case PI32V2_BNE_S10:
    case PI32V2_BEQ_S10:
    case PI32V2_BGT_U10:
    case PI32V2_BGT_U12:
    case PI32V2_BLE_U10:
    case PI32V2_BLT_U10:
    case PI32V2_BLT_U12:
    case PI32V2_BGE_U10:
    case PI32V2_BGE_U12:
    case PI32V2_BGT_S10:
    case PI32V2_BLE_S10:
    case PI32V2_BGE_S10:
    case PI32V2_BGE_S12:
    case PI32V2_BLT_S10:
    case PI32V2_BGT_MODIMM:
    case PI32V2_BLE_MODIMM:
    case PI32V2_BEQ_MODIMM:
    case PI32V2_BNE_MODIMM:
    case PI32V2_BLT_MODIMM:
    case PI32V2_BGE_MODIMM:
    case PI32V2_BGES_MODIMM:
    case PI32V2_BLTS_MODIMM:
    case PI32V2_BEQ_BIT:
    case PI32V2_BNE_BIT:
    case PI32V2_BNE_AND_RR:
    case PI32V2_BEQ_AND_RR: {
        TCGv_i32 value = regs[insn.rs];
        TCGv_i32 compare = tcg_constant_i32(insn.extra);
        TCGCond cond = TCG_COND_EQ;

        switch (insn.op) {
        case PI32V2_BFEQ_RR:
        case PI32V2_BFUNE_RR:
        case PI32V2_BFUGE_RR:
        case PI32V2_BFLT_RR:
        case PI32V2_BFGE_RR:
        case PI32V2_BFULT_RR:
        case PI32V2_BFGT_RR:
        case PI32V2_BFULE_RR:
            value = tcg_temp_new_i32();
            gen_helper_pi32v2_fp32_branch(value, tcg_constant_i32(insn.op),
                                         regs[insn.rd], regs[insn.rs]);
            cond = TCG_COND_NE;
            break;
        case PI32V2_BEQ_RR:
            compare = regs[insn.rd];
            break;
        case PI32V2_BGT_U10:
        case PI32V2_BGT_U12:
        case PI32V2_BGT_MODIMM:
            cond = TCG_COND_GTU;
            break;
        case PI32V2_BLT_U10:
        case PI32V2_BLT_U12:
        case PI32V2_BLT_MODIMM:
            cond = TCG_COND_LTU;
            break;
        case PI32V2_BGE_U10:
        case PI32V2_BGE_U12:
        case PI32V2_BGE_MODIMM:
            cond = TCG_COND_GEU;
            break;
        case PI32V2_BLE_MODIMM:
        case PI32V2_BLE_U10:
            cond = TCG_COND_LEU;
            break;
        case PI32V2_BNE_RR:
        case PI32V2_BGE_RR:
        case PI32V2_BLT_RR:
        case PI32V2_BLE_RR:
        case PI32V2_BLES_RR:
        case PI32V2_BLTS_RR:
        case PI32V2_BGES_RR:
        case PI32V2_BGTS_RR:
        case PI32V2_BGT_RR:
            compare = regs[insn.rs];
            value = regs[insn.rd];
            cond = insn.op == PI32V2_BNE_RR ? TCG_COND_NE :
                   insn.op == PI32V2_BGE_RR ? TCG_COND_GEU :
                   insn.op == PI32V2_BLT_RR ? TCG_COND_LTU :
                   insn.op == PI32V2_BLE_RR ? TCG_COND_LEU :
                   insn.op == PI32V2_BLES_RR ? TCG_COND_LE :
                   insn.op == PI32V2_BLTS_RR ? TCG_COND_LT :
                   insn.op == PI32V2_BGES_RR ? TCG_COND_GE :
                   insn.op == PI32V2_BGTS_RR ? TCG_COND_GT : TCG_COND_GTU;
            break;
        case PI32V2_BGT_S10:
            cond = TCG_COND_GT;
            break;
        case PI32V2_BLE_S10:
            cond = TCG_COND_LE;
            break;
        case PI32V2_BLT_S10:
        case PI32V2_BLTS_MODIMM:
            cond = TCG_COND_LT;
            break;
        case PI32V2_BGE_S10:
        case PI32V2_BGE_S12:
        case PI32V2_BGES_MODIMM:
            cond = TCG_COND_GE;
            break;
        case PI32V2_BNEZ:
        case PI32V2_BNE_BIT:
        case PI32V2_BNE_AND_RR:
        case PI32V2_BNE_S10:
        case PI32V2_BNE_MODIMM:
            cond = TCG_COND_NE;
            break;
        default:
            break;
        }
        if (insn.op == PI32V2_BEQ_BIT || insn.op == PI32V2_BNE_BIT) {
            value = tcg_temp_new_i32();
            tcg_gen_andi_i32(value, regs[insn.rs], insn.extra);
            compare = tcg_constant_i32(0);
        } else if (insn.op == PI32V2_BEQ_AND_RR || insn.op == PI32V2_BNE_AND_RR) {
            value = tcg_temp_new_i32();
            tcg_gen_and_i32(value, regs[insn.rs], regs[insn.rd]);
            compare = tcg_constant_i32(0);
        }
        tcg_gen_movcond_i32(cond, pc, value, compare,
                            tcg_constant_i32(next + insn.imm),
                            tcg_constant_i32(next));
        goto finish;
    }
    case PI32V2_TBB:
    case PI32V2_TBH: {
        TCGv_i32 entry = tcg_temp_new_i32();

        tcg_gen_addi_i32(entry, regs[insn.rs], next);
        tcg_gen_qemu_ld_i32(entry, entry, 0,
                           insn.op == PI32V2_TBH ? MO_LEUW : MO_UB);
        tcg_gen_shli_i32(entry, entry, 1);
        tcg_gen_addi_i32(pc, entry, next);
        goto finish;
    }
    case PI32V2_CALL_S:
    case PI32V2_CALL_L:
    case PI32V2_CALL_XL:
    case PI32V2_CALL_R:
        if (remaining > 1) {
            goto unsupported;
        }
        if (remaining) {
            gen_helper_pi32v2_skip_units(rets, tcg_env, tcg_constant_i32(next),
                                       tcg_constant_i32(else_count));
            tcg_gen_movi_i32(if_state, 0);
        } else {
            tcg_gen_movi_i32(rets, next);
        }
        if (insn.op == PI32V2_CALL_R) {
            tcg_gen_mov_i32(pc, regs[insn.rs]);
        } else {
            tcg_gen_movi_i32(pc, next + insn.imm);
        }
        return;
    case PI32V2_GOTO_S:
    case PI32V2_GOTO_L:
        next += insn.imm;
        break;
    case PI32V2_RTS:
        tcg_gen_mov_i32(pc, rets);
        goto finish;
    case PI32V2_RTI:
        gen_helper_pi32v2_rti(tcg_env);
        goto finish;
    case PI32V2_IDLE:
        tcg_gen_movi_i32(pc, next);
        if (remaining) {
            gen_finish_if(remaining, else_count, next);
        }
        gen_helper_pi32v2_idle(tcg_env);
        return;
    case PI32V2_GOTO_R:
        tcg_gen_mov_i32(pc, regs[insn.rs]);
        goto finish;
    case PI32V2_ILLEGAL:
    unsupported:
        gen_helper_pi32v2_unsupported(tcg_env, tcg_constant_i32(words[0]));
        db->is_jmp = DISAS_NORETURN;
        return;
    }
    tcg_gen_movi_i32(pc, next);
finish:
    if (remaining) {
        gen_finish_if(remaining, else_count, start + length);
    }
}

static void pi32v2_tr_stop(DisasContextBase *db, CPUState *cs)
{
    if (db->is_jmp != DISAS_NORETURN) {
        tcg_gen_exit_tb(NULL, 0);
    }
}

static const TranslatorOps pi32v2_tr_ops = {
    .init_disas_context = pi32v2_tr_noop,
    .tb_start = pi32v2_tr_noop,
    .insn_start = pi32v2_tr_insn_start,
    .translate_insn = pi32v2_tr_insn,
    .tb_stop = pi32v2_tr_stop,
};

void pi32v2_translate_code(CPUState *cs, TranslationBlock *tb,
                           int *max_insns, vaddr start, void *host_pc)
{
    DisasContextBase db;
    /* Keep the instruction PC live during cross-page translation faults. */
    *max_insns = 1;
    translator_loop(cs, tb, max_insns, start, host_pc, &pi32v2_tr_ops, &db,
                    TCG_TYPE_VA);
}

void pi32v2_tcg_init(void)
{
    static const char *const names[PI32V2_NUM_REGS] = {
        "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
        "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
    };

    for (int i = 0; i < PI32V2_NUM_REGS; i++) {
        regs[i] = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, regs[i]),
                                         names[i]);
    }
    pc = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, pc), "pc");
    rets = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, rets), "rets");
    reti = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, reti), "reti");
    flags = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, flags), "nzcv");
    sp = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, sp), "sp");
    ssp = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, ssp), "ssp");
    usp = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, usp), "usp");
    icfg = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, icfg), "icfg");
    cnum = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, cnum), "cnum");
    if_state = tcg_global_mem_new_i32(tcg_env, offsetof(CPUArchState, if_state),
                                     "if_state");
}
