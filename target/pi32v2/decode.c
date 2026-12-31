/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "decode.h"
#include <stdbool.h>

static const PI32V2Opcode immediate_shifts[] = {
    PI32V2_LSL, PI32V2_SAT_LSL, PI32V2_LSR, PI32V2_ASR,
};

static const struct PI32V2Encoding {
    uint16_t mask;
    uint16_t value;
    PI32V2Opcode op;
    unsigned length;
} encodings[] = {
    { 0xffff, 0x0000, PI32V2_NOP, 2 },
    { 0xe088, 0x6000, PI32V2_LD_W, 2 },
    { 0xe088, 0x6080, PI32V2_ST_W, 2 },
    { 0xe088, 0x8008, PI32V2_ADD_RRI, 2 },
    { 0xffc0, 0xe100, PI32V2_ADD_S14_RRI, 4 },
    { 0xfff0, 0xe0e0, PI32V2_ADD_MODIMM, 4 },
    { 0xfff0, 0xf0e0, PI32V2_ADD_MODIMM_ST_W_PAR, 6 },
    { 0xfff0, 0xe0a0, PI32V2_RSUB_MODIMM, 4 },
    { 0xfff0, 0xf0a0, PI32V2_RSUB_MODIMM_MEM_PAR, 6 },
    { 0xfff0, 0xe0f0, PI32V2_SUB_MODIMM, 4 },
    { 0xffc0, 0xf100, PI32V2_ADD_S14_ST_W_PAR, 6 },
    { 0xff88, 0x1908, PI32V2_XOR_RR, 2 },
    { 0xff88, 0x1980, PI32V2_AND_RR, 2 },
    { 0xff88, 0x1988, PI32V2_NOT_RR, 2 },
    { 0xff88, 0x1900, PI32V2_LOGIC_RRR, 2 },
    { 0xffff, 0xe190, PI32V2_LOGIC_RRR, 4 },
    { 0xffff, 0xe194, PI32V2_LOGIC_BIT_RRR, 4 },
    { 0xffff, 0xf194, PI32V2_AND_BIT_ST_W_SP_PAR, 6 },
    { 0xfff0, 0xffc0, PI32V2_LI_U32, 6 },
    { 0xffff, 0xe060, PI32V2_LI_U32, 4 },
    { 0xffff, 0xf060, PI32V2_LI_MODIMM_MEM_PAR, 6 },
    { 0xffff, 0xf064, PI32V2_MOV_SP_ST_W_PAR, 6 },
    { 0xffff, 0xe53f, PI32V2_FADD, 4 },
    { 0xffff, 0xf53f, PI32V2_FADD, 6 },
    { 0xe088, 0x4000, PI32V2_BEQZ, 2 },
    { 0xe00c, 0x8004, PI32V2_GOTO_S, 2 },
    { 0xe08f, 0x8001, PI32V2_CALL_S, 2 },
    { 0xffff, 0x0080, PI32V2_RTS, 2 },
    { 0xffff, 0x0081, PI32V2_RTI, 2 },
    { 0xffff, 0x0001, PI32V2_IDLE, 2 },
    { 0xffff, 0xffee, PI32V2_LI_SP, 6 },
    { 0xffff, 0xffed, PI32V2_LI_SSP, 6 },
    { 0xffff, 0xffec, PI32V2_LI_USP, 6 },
    { 0xffff, 0xffe0, PI32V2_LI_RETI, 6 },
    { 0xffff, 0xe180, PI32V2_CLZ, 4 },
    { 0xffff, 0xe070, PI32V2_REV8, 4 },
    { 0xffff, 0xe078, PI32V2_SAT16_U, 4 },
    { 0xffff, 0xff80, PI32V2_CALL_XL, 6 },
    { 0xe088, 0x4008, PI32V2_LD_BU, 2 },
    { 0xe088, 0x4088, PI32V2_ST_B, 2 },
    { 0xe088, 0x6008, PI32V2_LD_HU, 2 },
    { 0xe088, 0x6088, PI32V2_ST_H, 2 },
    { 0xfffc, 0xed50, PI32V2_LD_HU, 4 },
    { 0xfffc, 0xed54, PI32V2_LD_HS, 4 },
    { 0xfffc, 0xed58, PI32V2_LD_HU_PRE, 4 },
    { 0xfff8, 0xec50, PI32V2_LD_D, 4 },
    { 0xfff8, 0xec58, PI32V2_ST_D_POST, 4 },
    { 0xe0c0, 0x2040, PI32V2_LI_U32, 2 },
    { 0xe0f8, 0x2010, PI32V2_LI_U32, 2 },
    { 0xfff8, 0x14c0, PI32V2_LI_U32, 2 },
    { 0xfff1, 0x1480, PI32V2_ZERO_PAIR, 2 },
    { 0xfff0, 0x0470, PI32V2_PUSH_RETS, 2 },
    { 0xfff0, 0x0460, PI32V2_PUSH_REGS, 2 },
    { 0xfff0, 0x0450, PI32V2_POP_PC, 2 },
    { 0xfff0, 0x0440, PI32V2_POP_REGMASK, 2 },
    { 0xfff0, 0x0430, PI32V2_POP_RETS_REGS, 2 },
    { 0xe088, 0xa080, PI32V2_LSR, 2 },
    { 0xe088, 0xa088, PI32V2_ASR, 2 },
    { 0xfff0, 0xe1a0, PI32V2_INSERT, 4 },
    { 0xfff0, 0xf1a0, PI32V2_INSERT_LD_BU_PAR, 6 },
    { 0xffc0, 0xea40, PI32V2_ST_W_IMM, 4 },
    { 0xffc0, 0xef00, PI32V2_OR_W_IMM, 4 },
    { 0xffc0, 0xef40, PI32V2_XOR_W_IMM, 4 },
    { 0xff80, 0xef80, PI32V2_AND_W_IMM, 4 },
    { 0xff00, 0xd600, PI32V2_MOV_ST_W_PAR, 4 },
    { 0xfff0, 0xe850, PI32V2_BEQ_BIT, 4 },
    { 0xffff, 0x0020, PI32V2_CSYNC, 2 },
    { 0xffe3, 0x0022, PI32V2_CSYNC, 2 },
    { 0xfff0, 0xe8a0, PI32V2_IF_NE_IMM, 4 },
    { 0xfff0, 0xe8b0, PI32V2_IF_NE_S12, 4 },
    { 0xffe0, 0xe820, PI32V2_IF_EQ_IMM, 4 },
    { 0xfff0, 0xe800, PI32V2_BEQ_RR, 4 },
    { 0xfff0, 0xe810, PI32V2_IF_EQ_RR, 4 },
    { 0xfff0, 0xe880, PI32V2_BNE_RR, 4 },
    { 0xfff0, 0xe890, PI32V2_IF_NE_RR, 4 },
    { 0xfff0, 0xec00, PI32V2_BGT_RR, 4 },
    { 0xfff0, 0xe900, PI32V2_BGE_RR, 4 },
    { 0xfff0, 0xe980, PI32V2_BLT_RR, 4 },
    { 0xfff0, 0xec80, PI32V2_BLE_RR, 4 },
    { 0xfff0, 0xee80, PI32V2_BLES_RR, 4 },
    { 0xfff0, 0xee00, PI32V2_BGTS_RR, 4 },
    { 0xfff0, 0xed80, PI32V2_BLTS_RR, 4 },
    { 0xfff0, 0xed00, PI32V2_BGES_RR, 4 },
    { 0xffff, 0xff40, PI32V2_BEQ_RR, 6 },
    { 0xffff, 0xff41, PI32V2_BNE_RR, 6 },
    { 0xffff, 0xff42, PI32V2_BGE_RR, 6 },
    { 0xffff, 0xff43, PI32V2_BFLT_RR, 6 },
    { 0xffff, 0xff48, PI32V2_BGT_RR, 6 },
    { 0xffff, 0xff49, PI32V2_BLE_RR, 6 },
    { 0xffff, 0xff4a, PI32V2_BGES_RR, 6 },
    { 0xffff, 0xff4b, PI32V2_BLTS_RR, 6 },
    { 0xffff, 0xff4c, PI32V2_BGTS_RR, 6 },
    { 0xffff, 0xff4d, PI32V2_BLES_RR, 6 },
    { 0xffff, 0xff28, PI32V2_BGT_MODIMM, 6 },
    { 0xffff, 0xff29, PI32V2_BLE_MODIMM, 6 },
    { 0xffff, 0xff2a, PI32V2_BGES_MODIMM, 6 },
    { 0xffff, 0xff2b, PI32V2_BLTS_MODIMM, 6 },
    { 0xffff, 0xff20, PI32V2_BEQ_MODIMM, 6 },
    { 0xffff, 0xff21, PI32V2_BNE_MODIMM, 6 },
    { 0xffff, 0xff23, PI32V2_BLT_MODIMM, 6 },
    { 0xffff, 0xff22, PI32V2_BGE_MODIMM, 6 },
    { 0xffff, 0xff00, PI32V2_BEQ_S10, 6 },
    { 0xffff, 0xff01, PI32V2_BNE_S10, 6 },
    { 0xffff, 0xff02, PI32V2_BGE_U12, 6 },
    { 0xffff, 0xff03, PI32V2_BLT_U12, 6 },
    { 0xffff, 0xff08, PI32V2_BGT_U12, 6 },
    { 0xffff, 0xff0a, PI32V2_BGE_S12, 6 },
    { 0xffff, 0xff0d, PI32V2_BLE_S10, 6 },
    { 0xffff, 0xff60, PI32V2_BEQ_BIT, 6 },
    { 0xffff, 0xff61, PI32V2_BNE_BIT, 6 },
    { 0xffc0, 0xea80, PI32V2_CALL_L, 4 },
    { 0xffc0, 0xeac0, PI32V2_GOTO_L, 4 },
    { 0xff00, 0x1600, PI32V2_MOV_RR, 2 },
    { 0xff11, 0x1500, PI32V2_MOV_PAIR, 2 },
    { 0xe01f, 0x8002, PI32V2_ADD_SP, 2 },
    { 0xffff, 0xe8f0, PI32V2_ADD_SP, 4 },
    { 0xffff, 0xe064, PI32V2_MOV_RETS, 4 },
    { 0xe088, 0x4080, PI32V2_BNEZ, 2 },
    { 0xff80, 0x0700, PI32V2_LD_BU_POST, 2 },
    { 0xff80, 0x0780, PI32V2_ST_B_POST, 2 },
    { 0xfc08, 0x1000, PI32V2_LD_BU_POST_REG, 2 },
    { 0xff80, 0x0600, PI32V2_LD_HU_POST, 2 },
    { 0xff80, 0x0680, PI32V2_ST_H_POST, 2 },
    { 0xe0e0, 0x20e0, PI32V2_ADD_NEG7, 2 },
    { 0xff88, 0x1780, PI32V2_EXT_L_U, 2 },
    { 0xfff0, 0xe040, PI32V2_LI_S16, 4 },
    { 0xfff0, 0xf040, PI32V2_LI_S16_MEM_PAR, 6 },
    { 0xfff0, 0x00c0, PI32V2_CALL_R, 2 },
    { 0xfff0, 0x00d0, PI32V2_GOTO_R, 2 },
    { 0xff80, 0x0580, PI32V2_ST_W_POST, 2 },
    { 0xe0ff, 0x8000, PI32V2_REP_ST_W_POST, 4 },
    { 0xffff, 0x0060, PI32V2_CLI, 2 },
    { 0xffff, 0x0061, PI32V2_STI, 2 },
    { 0xe088, 0xa000, PI32V2_LSL, 2 },
    { 0xff00, 0x1800, PI32V2_ADD_RR, 2 },
    { 0xff00, 0xd800, PI32V2_ADD_RR_ST_W_PAR, 4 },
    { 0xfe00, 0xdc00, PI32V2_ADD_RR_LD_HU_PAR, 4 },
    { 0xffc0, 0xebc0, PI32V2_ADD_W_IMM, 4 },
    { 0xffff, 0x0410, PI32V2_PUSH_RETS_ONLY, 2 },
    { 0xffff, 0x0400, PI32V2_POP_PC_ONLY, 2 },
    { 0xffff, 0x0488, PI32V2_POP_RETS_ONLY, 2 },
    { 0xffc0, 0x0480, PI32V2_POP_SPECIAL, 2 },
    { 0xfffe, 0xe8d4, PI32V2_POP_REGMASK, 4 },
    { 0xfffe, 0xe8d8, PI32V2_PUSH_REGMASK, 4 },
    { 0xffc0, 0x04c0, PI32V2_PUSH_SPECIAL, 2 },
    { 0xffff, 0x1440, PI32V2_MOVE_STACK, 2 },
    { 0xffff, 0x1441, PI32V2_MOVE_STACK, 2 },
    { 0xffff, 0x1442, PI32V2_MOVE_STACK, 2 },
    { 0xff88, 0x1788, PI32V2_EXT_L_S, 2 },
    { 0xffff, 0x0042, PI32V2_SEVL, 2 },
    { 0xffff, 0x0040, PI32V2_LOCKCLR, 2 },
    { 0xffff, 0x0041, PI32V2_LOCKSET, 2 },
    { 0xffff, 0x0043, PI32V2_SEVG, 2 },
    { 0xffff, 0x0044, PI32V2_WFE, 2 },
    { 0xfff0, 0x00b0, PI32V2_TESTSET_B, 2 },
    { 0xffff, 0xe840, PI32V2_BEQ_FLAGS, 4 },
    { 0xfff0, 0xed30, PI32V2_IFS_GE_S12, 4 },
    { 0xfff0, 0xecb0, PI32V2_IF_LE_U12, 4 },
    { 0xfff0, 0xe930, PI32V2_IF_GE_U12, 4 },
    { 0xfff0, 0xe920, PI32V2_IF_GE_MODIMM, 4 },
    { 0xfff0, 0xeeb0, PI32V2_IFS_LE_S12, 4 },
    { 0xfff0, 0xeea0, PI32V2_IFS_LE_MODIMM, 4 },
    { 0xfff0, 0xee30, PI32V2_IFS_GT_S12, 4 },
    { 0xfff0, 0xedb0, PI32V2_IFS_LT_S12, 4 },
    { 0xfff0, 0xeda0, PI32V2_IFS_LT_MODIMM, 4 },
    { 0xffff, 0xe864, PI32V2_LOGIC_W_R, 4 },
    { 0xffff, 0xe866, PI32V2_LOGIC_W_BIT_R, 4 },
    { 0xffff, 0xe868, PI32V2_ADD_W_R, 4 },
    { 0xfff0, 0xe1b0, PI32V2_UEXTRA, 4 },
    { 0xfff0, 0xf1b0, PI32V2_UEXTRA_LD_BU_POST_PAR, 6 },
    { 0xffff, 0xedd8, PI32V2_LD_HU_INDEX, 4 },
    { 0xffff, 0xeddc, PI32V2_LD_HU_PRE_REG, 4 },
    { 0xffff, 0xedde, PI32V2_ST_H_POST_REG, 4 },
    { 0xffe0, 0xe160, PI32V2_AND_IMM, 4 },
    { 0xe0f8, 0x20b8, PI32V2_AND_IMM, 2 },
    { 0xe0f8, 0x2030, PI32V2_OR_BIT, 2 },
    { 0xe0f8, 0x2038, PI32V2_XOR_BIT, 2 },
    { 0xfff0, 0xe140, PI32V2_OR_IMM, 4 },
    { 0xfff0, 0xe150, PI32V2_XOR_IMM, 4 },
    { 0xff80, 0xf800, PI32V2_BEQ_S10, 4 },
    { 0xff80, 0xf880, PI32V2_BNE_S10, 4 },
    { 0xff80, 0xfc00, PI32V2_BGT_U10, 4 },
    { 0xff80, 0xfc80, PI32V2_BLE_U10, 4 },
    { 0xff80, 0xf980, PI32V2_BLT_U10, 4 },
    { 0xff80, 0xf900, PI32V2_BGE_U10, 4 },
    { 0xff00, 0xfa00, PI32V2_BEQ_AND_RR, 4 },
    { 0xff00, 0xfb00, PI32V2_BNE_AND_RR, 4 },
    { 0xff80, 0xfe00, PI32V2_BGT_S10, 4 },
    { 0xff80, 0xfe80, PI32V2_BLE_S10, 4 },
    { 0xffff, 0xff0c, PI32V2_BGT_S10, 6 },
    { 0xff80, 0xfd80, PI32V2_BLT_S10, 4 },
    { 0xff80, 0xfd00, PI32V2_BGE_S10, 4 },
    { 0xffff, 0xff0b, PI32V2_BLT_S10, 6 },
    { 0xfff0, 0x0100, PI32V2_TBB, 2 },
    { 0xfff0, 0x0110, PI32V2_TBH, 2 },
    { 0xff88, 0x1700, PI32V2_EXT_B_U, 2 },
    { 0xff88, 0x1708, PI32V2_EXT_B_S, 2 },
    { 0xff88, 0xd700, PI32V2_EXT_B_U_ST_SP_PAR, 4 },
    { 0xff88, 0xd708, PI32V2_EXT_B_S_ST_PAR, 4 },
    { 0xff88, 0xd780, PI32V2_EXT_L_U_ST_SP_PAR, 4 },
    { 0xff88, 0xd788, PI32V2_EXT_L_S_LD_W_SP_PAR, 4 },
    { 0xff88, 0xd900, PI32V2_OR_RR_ST_SP_PAR, 4 },
    { 0xff88, 0xd908, PI32V2_XOR_RR_LD_W_PAR, 4 },
    { 0xff88, 0xd980, PI32V2_AND_RR_MEM_PAR, 4 },
    { 0xffff, 0xecd8, PI32V2_LD_W_INDEX, 4 },
    { 0xffff, 0xecdc, PI32V2_ST_W_PRE_REG, 4 },
    { 0xfff8, 0xecd8, PI32V2_ILLEGAL, 4 },
    { 0xffff, 0xeed8, PI32V2_LD_BU_INDEX, 4 },
    { 0xfff8, 0xecd0, PI32V2_LD_W, 4 },
    { 0xfffe, 0xee50, PI32V2_LD_BU, 4 },
    { 0xfffe, 0xee52, PI32V2_ST_B, 4 },
    { 0xfffe, 0xee54, PI32V2_LD_BS, 4 },
    { 0xfffe, 0xee58, PI32V2_LD_BU_PRE, 4 },
    { 0xfffe, 0xee5a, PI32V2_ST_B_PRE, 4 },
    { 0xfffe, 0xee5c, PI32V2_LD_BS_PRE, 4 },
    { 0xfffe, 0xeed0, PI32V2_LD_BU_POST, 4 },
    { 0xfffe, 0xeed2, PI32V2_ST_B_POST, 4 },
    { 0xfffe, 0xeed4, PI32V2_LD_BS_POST, 4 },
    { 0xffff, 0xeedc, PI32V2_LD_BU_PRE_REG, 4 },
    { 0xffff, 0xeede, PI32V2_LD_BU_POST_REG, 4 },
    { 0xfff8, 0xd4c0, PI32V2_ZERO_LD_PAR, 4 },
    { 0xfff1, 0xd480, PI32V2_ZERO_PAIR_ST_W_PAR, 4 },
    { 0xff11, 0xd500, PI32V2_MOV_PAIR, 4 },
    { 0xff00, 0x1b00, PI32V2_MUL_RR, 2 },
    { 0xffff, 0xe0b4, PI32V2_ADD_RRR, 4 },
    { 0xffff, 0xf0b4, PI32V2_ADD_RRR_LD_W_PAR, 6 },
    { 0xfe00, 0x1c00, PI32V2_ADD_RRR, 2 },
    { 0xfe00, 0x1e00, PI32V2_SUB_RRR, 2 },
    { 0xff88, 0x1a00, PI32V2_LSL_RRR, 2 },
    { 0xff88, 0xda00, PI32V2_SHIFT_RRR_MEM_PAR, 4 },
    { 0xff00, 0xdb00, PI32V2_MUL_RR_MEM_W_PAR, 4 },
    { 0xffff, 0xe1c8, PI32V2_LSR_RRR, 4 },
    { 0xffff, 0xf1c8, PI32V2_SHIFT_RRR_MEM_PAR, 6 },
    { 0xffff, 0xe1c0, PI32V2_LSL, 4 },
    { 0xffff, 0xe1d0, PI32V2_SHIFT_PAIR_IMM, 4 },
    { 0xffff, 0xe1d8, PI32V2_SHIFT_PAIR_REG, 4 },
    { 0xffff, 0xf1d0, PI32V2_SHIFT_PAIR_IMM_MEM_PAR, 6 },
    { 0xffff, 0xe1c4, PI32V2_ROR_IMM, 4 },
    { 0xffff, 0xf1c0, PI32V2_LSR_IMM_ST_B_PAR, 6 },
    { 0xe098, 0x8088, PI32V2_ADD_R_SP, 2 },
    { 0xfff8, 0xe8f8, PI32V2_ADD_R_SP, 4 },
    { 0xff80, 0x0500, PI32V2_LD_W_POST, 2 },
    { 0xe0ff, 0x8010, PI32V2_REP_COPY_POST, 6 },
    { 0xe0ff, 0x8020, PI32V2_REP_COPY_POST_LONG_STORE, 8 },
    { 0xe0ff, 0x8030, PI32V2_REP_COPY_POST_LONG_BYTE, 10 },
    { 0xfffc, 0xedd0, PI32V2_ST_H_POST, 4 },
    { 0xfffc, 0xedd4, PI32V2_LD_HS_POST, 4 },
    { 0xfff0, 0x0320, PI32V2_REP_ADD_ST_W, 8 },
    { 0xe0d0, 0x2080, PI32V2_ST_W_SP, 2 },
    { 0xe0d0, 0x2000, PI32V2_LD_W_SP, 2 },
    { 0xffff, 0xe9d4, PI32V2_ST_W_SP, 4 },
    { 0xffff, 0xe9de, PI32V2_ST_B_SP, 4 },
    { 0xffff, 0xe9dc, PI32V2_LD_BU_SP, 4 },
    { 0xffff, 0xe9d8, PI32V2_LD_HU_SP, 4 },
    { 0xffff, 0xe9d9, PI32V2_LD_HS_SP, 4 },
    { 0xffff, 0xe9d0, PI32V2_ST_D_SP, 4 },
    { 0xffff, 0xe1f4, PI32V2_DIV_U_RRR, 4 },
    { 0xffff, 0xf1f4, PI32V2_DIV_U_ST_W_PAR, 6 },
    { 0xfff0, 0xf140, PI32V2_OR_IMM_ST_PAR, 6 },
    { 0xfff0, 0xf150, PI32V2_XOR_IMM_ST_W_SP_PAR, 6 },
    { 0xffe0, 0xf160, PI32V2_AND_IMM_ST_SP_PAR, 6 },
    { 0xfff0, 0xe1e0, PI32V2_MUL_IMM, 4 },
    { 0xfff0, 0xf1e0, PI32V2_MUL_IMM_ST_W_PAR, 6 },
    { 0xffff, 0xe1f0, PI32V2_MUL_RRR, 4 },
    { 0xffff, 0xf1f0, PI32V2_MUL_RRR_MEM_W_PAR, 6 },
    { 0xffff, 0xe1f8, PI32V2_MUL_PAIR, 4 },
    { 0xffff, 0xf1f8, PI32V2_MUL_U_PAIR_MEM_W_PAR, 6 },
    { 0xffff, 0xe1f6, PI32V2_DIV_U_PAIR, 4 },
    { 0xffff, 0xe1fc, PI32V2_MADD_PAIR, 4 },
    { 0xffff, 0xf1fc, PI32V2_MADD_U_PAIR_MEM_W_PAR, 6 },
    { 0xffff, 0xe0b8, PI32V2_ADDC_RRR, 4 },
    { 0xffff, 0xf190, PI32V2_LOGIC_RRR_W_PAR, 6 },
    { 0xfffe, 0xe430, PI32V2_ABS_RR, 4 },
    { 0xffff, 0xf430, PI32V2_ABS_RR, 6 },
    { 0xfffd, 0xe434, PI32V2_SMAX_RRR, 4 },
    { 0xfffd, 0xe435, PI32V2_UMIN_RRR, 4 },
    { 0xffff, 0xf434, PI32V2_SMAX_RRR, 6 },
    { 0xffff, 0xf435, PI32V2_UMIN_RRR, 6 },
    { 0xfe00, 0xde00, PI32V2_SUB_MEM_W_PAR, 4 },
    { 0xfff0, 0xe910, PI32V2_IF_GE_RR, 4 },
    { 0xfff0, 0xed10, PI32V2_IFS_GE_RR, 4 },
    { 0xfff0, 0xed90, PI32V2_IFS_LT_RR, 4 },
    { 0xfff0, 0xee10, PI32V2_IFS_GT_RR, 4 },
    { 0xfff0, 0xee90, PI32V2_IFS_LE_RR, 4 },
    { 0xfff0, 0xe990, PI32V2_IF_LT_RR, 4 },
    { 0xfff0, 0xe9b0, PI32V2_IF_LT_U12, 4 },
    { 0xfff0, 0xea10, PI32V2_IF_EQ_AND_RR, 4 },
    { 0xfff0, 0xea30, PI32V2_IF_NE_AND_IMM, 4 },
    { 0xfff0, 0xea20, PI32V2_IF_EQ_AND_IMM, 4 },
    { 0xfff0, 0xeb00, PI32V2_LOAD_MULTIPLE, 4 },
    { 0xfff0, 0xeb20, PI32V2_STORE_MULTIPLE, 4 },
    { 0xfff0, 0xeb40, PI32V2_LOAD_MULTIPLE_PRE, 4 },
    { 0xfff0, 0xec10, PI32V2_IF_GT_RR, 4 },
    { 0xfff0, 0xec90, PI32V2_IF_LE_RR, 4 },
    { 0xfff0, 0xec20, PI32V2_IF_GT_MODIMM, 4 },
    { 0xfff0, 0xec30, PI32V2_IF_GT_U12, 4 },
    { 0xfff0, 0xeca0, PI32V2_IF_LE_MODIMM, 4 },
    { 0xff88, 0x1a80, PI32V2_LSR_RRR, 2 },
    { 0xe0f8, 0x20c0, PI32V2_ADD_COMPACT_U7, 2 },
    { 0xe0f8, 0x20c8, PI32V2_ADD_COMPACT_U7, 2 },
    { 0xe0f0, 0x20d0, PI32V2_ADD_COMPACT_U7, 2 },
};

static const struct PI32V2Encoding *find_encoding(uint16_t first)
{
    unsigned i;

    for (i = 0; i < sizeof(encodings) / sizeof(encodings[0]); i++) {
        if ((first & encodings[i].mask) == encodings[i].value) {
            return &encodings[i];
        }
    }
    return 0;
}

unsigned pi32v2_insn_length(uint16_t first)
{
    const struct PI32V2Encoding *encoding = find_encoding(first);

    return encoding ? encoding->length : 0;
}

static int32_t signed_field(uint32_t value, unsigned bits)
{
    int32_t sign = 1 << (bits - 1);

    return (int32_t)(value ^ sign) - sign;
}

static uint32_t modified_immediate(unsigned raw)
{
    if (raw < 0x400) {
        static const uint32_t repeat[] = { 1, 0x00010001, 0x01000100, 0x01010101 };
        return (raw & 0xff) * repeat[raw >> 8];
    }

    unsigned rotation = raw >> 7;
    uint32_t byte = 0x80 | (raw & 0x7f);
    return (byte >> rotation) | (byte << (32 - rotation));
}

/* Only independent register pairs have been verified for these forms. */
static bool independent_post_access(unsigned dst, unsigned src, uint16_t mem)
{
    unsigned data = mem & 7;
    unsigned base = (mem >> 4) & 7;

    return data != base && dst != data && dst != base &&
           src != data && src != base;
}

PI32V2Insn pi32v2_decode(const uint16_t *words)
{
    uint16_t first = words[0];
    const struct PI32V2Encoding *encoding = find_encoding(first);
    PI32V2Insn insn = { .op = PI32V2_ILLEGAL };
    unsigned low = (first >> 8) & 31;
    unsigned mid = (first >> 4) & 7;

    if (!encoding) {
        return insn;
    }
    if ((first & 0xfff8) == 0xecd8 && !(words[1] & 2)) {
        insn.op = (words[1] & 1) ? PI32V2_ST_W_POST : PI32V2_LD_W_POST;
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.imm = signed_field(((first & 7) << 6) |
                                ((words[1] >> 6) & 0x3c) |
                                ((words[1] >> 2) & 3), 9) * 4;
        return insn;
    }
    insn.op = encoding->op;
    switch (insn.op) {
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
        static const PI32V2Opcode arithmetic[] = {
            PI32V2_FADD, PI32V2_FSUB, PI32V2_FMUL, PI32V2_FDIV,
        };
        static const PI32V2Opcode signed_conversion[] = {
            PI32V2_FTOI_EVEN, PI32V2_FTOI_TRUNC, PI32V2_FTOI_CEIL,
            PI32V2_FTOI_FLOOR,
        };
        unsigned selector = words[1] & 15;
        unsigned operation = words[1] & 0xff;
        bool signed_conversion_op = false;

        insn.rd = words[1] >> 12;
        if (operation == 0xdf) {
            insn.op = PI32V2_FTOF_TRUNC;
            insn.rs = (words[1] >> 8) & 15;
            if (encoding->length == 6) {
                if ((words[2] & 0xe088) != 0x6000 || (words[2] & 7) == insn.rd) {
                    insn.op = PI32V2_ILLEGAL;
                } else {
                    insn.imm = words[2];
                }
            }
            break;
        } else if (operation == 0x9f || operation == 0x5f) {
            insn.op = operation == 0x9f ? PI32V2_UTOF : PI32V2_FTOU_TRUNC;
            insn.rs = (words[1] >> 8) & 15;
        } else if (operation == 0x8f) {
            insn.op = PI32V2_ITOF;
            insn.rs = (words[1] >> 8) & 15;
            signed_conversion_op = true;
        } else if (selector == 0xf &&
                   (operation >> 4) <
                   sizeof(signed_conversion) / sizeof(signed_conversion[0])) {
            insn.op = signed_conversion[operation >> 4];
            insn.rs = (words[1] >> 8) & 15;
            signed_conversion_op = true;
        } else if (selector < sizeof(arithmetic) / sizeof(arithmetic[0])) {
            insn.op = arithmetic[selector];
            insn.rs = (words[1] >> 4) & 15;
            insn.extra = (words[1] >> 8) & 15;
        } else {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (encoding->length == 6) {
            unsigned suffix = words[2] & 0xe088;
            bool shared_data = (words[2] & 7) == insn.rd;
            bool word_pair = (suffix == 0x6000 &&
                              (shared_data || insn.op == PI32V2_FTOI_TRUNC ||
                               insn.op == PI32V2_ITOF || insn.op == PI32V2_FADD ||
                               insn.op == PI32V2_FMUL)) ||
                             (suffix == 0x6080 &&
                              (shared_data || insn.op == PI32V2_FMUL ||
                               insn.op == PI32V2_ITOF));
            bool stack_load = (words[2] & 0xe0d0) == 0x2000;
            bool stack_pair = stack_load && insn.op != PI32V2_FSUB &&
                              (insn.op != PI32V2_FMUL || !shared_data) &&
                              !signed_conversion_op;
            bool cast_stack_load = stack_load &&
                                   (insn.op == PI32V2_FTOI_TRUNC || insn.op == PI32V2_ITOF) &&
                                   (words[2] & 15) != insn.rd;
            bool stack_store = (words[2] & 0xe0d0) == 0x2080 &&
                               (insn.op == PI32V2_FMUL || insn.op == PI32V2_ITOF);

            if (!word_pair && !stack_pair && !cast_stack_load && !stack_store) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.imm = words[2];
        }
        break;
    }
    case PI32V2_LI_MODIMM_MEM_PAR: {
        unsigned suffix = words[2] & 0xe088;
        unsigned stack_suffix = words[2] & 0xe0d0;

        if (stack_suffix != 0x2000 && stack_suffix != 0x2080 &&
            suffix != 0x6000 && suffix != 0x6080 && suffix != 0x6088) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.imm = modified_immediate(words[1] & 0xfff);
        insn.extra = words[2];
        break;
    }
    case PI32V2_DIV_S_PAIR:
    case PI32V2_DIV_U_PAIR:
        if (words[1] & 0x001f) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (words[1] & 0x1000) {
            insn.op = PI32V2_DIV_S_PAIR;
        }
        insn.rd = (words[1] >> 12) & 14;
        insn.rs = (words[1] >> 4) & 14;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_MUL_U_PAIR_MEM_W_PAR:
    case PI32V2_MUL_S_PAIR_MEM_W_PAR:
    case PI32V2_MADD_U_PAIR_MEM_W_PAR:
    case PI32V2_MADD_S_PAIR_MEM_W_PAR:
    case PI32V2_MUL_PAIR:
    case PI32V2_MADD_PAIR: {
        unsigned low_reg = (words[1] >> 12) & 14;
        bool signed_product = words[1] & 0x1000;

        if (words[1] & 15) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (encoding->length == 6) {
            unsigned mem_form = words[2] & 0xe088;

            /* Parallel loads into the high register are unverified. */
            if ((mem_form != 0x6000 && mem_form != 0x6080) ||
                (mem_form == 0x6000 && (words[2] & 7) == low_reg + 1)) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            if (signed_product) {
                insn.op = insn.op == PI32V2_MUL_U_PAIR_MEM_W_PAR ?
                          PI32V2_MUL_S_PAIR_MEM_W_PAR :
                          PI32V2_MADD_S_PAIR_MEM_W_PAR;
            }
            insn.imm = words[2];
        } else {
            insn.imm = signed_product;
        }
        insn.rd = low_reg;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    }
    case PI32V2_ADDC_RRR:
    case PI32V2_SUBC_RRR: {
        unsigned form = words[1] & 15;

        if (insn.op == PI32V2_ADDC_RRR && form == 2) {
            insn.op = PI32V2_SUBC_RRR;
        } else if (form) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    }
    case PI32V2_MOVE_STACK:
        insn.extra = first & 3;
        break;
    case PI32V2_PUSH_SPECIAL:
    case PI32V2_POP_SPECIAL:
        insn.extra = first & 0x3f;
        if (insn.extra & ~0x29) {
            insn.op = PI32V2_ILLEGAL;
        }
        break;
    case PI32V2_POP_REGMASK:
        if (encoding->length == 2) {
            low = first & 15;
            insn.extra = low < 4 ? 0xfu ^ ((1u << low) - 1)
                                 : (2u << low) - 16;
            break;
        }
        /* fall through */
    case PI32V2_PUSH_REGMASK:
        insn.imm = first & 1;
        insn.extra = words[1];
        break;
    case PI32V2_CLZ:
    case PI32V2_REV8:
        if (words[1] & 0xff) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 8) & 15;
        break;
    case PI32V2_SAT16_U:
    case PI32V2_SAT16_S:
        if (words[1] & 0x00fe) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.op = (words[1] & 1) ? PI32V2_SAT16_S : PI32V2_SAT16_U;
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 8) & 15;
        break;
    case PI32V2_DIV_U_ST_W_PAR: {
        unsigned selector = words[1] & 15;
        unsigned suffix = words[2] & 0xe088;
        unsigned stack_suffix = words[2] & 0xe0d0;
        bool stack_load = stack_suffix == 0x2000;

        if (selector == 1 && stack_load) {
            insn.op = PI32V2_DIV_S_LD_SP_PAR;
        } else if (selector == 1 && (suffix == 0x6000 || suffix == 0x6080 ||
                                    stack_suffix == 0x2080)) {
            insn.op = PI32V2_DIV_S_MEM_W_PAR;
        } else if (selector == 0 && (suffix == 0x6000 || stack_load)) {
            insn.op = PI32V2_DIV_U_LD_W_PAR;
        } else if (selector <= 1 && suffix == 0x4008 &&
                   (words[1] >> 12) != (words[2] & 7)) {
            insn.op = selector ? PI32V2_DIV_S_LD_BU_PAR : PI32V2_DIV_U_LD_BU_PAR;
        } else if (selector != 0 ||
                   (suffix != 0x6080 && stack_suffix != 0x2080)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.imm = words[2];
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    }
    case PI32V2_SUB_RRR:
    case PI32V2_ADD_RRR:
        if (encoding->length == 2) {
            insn.rd = first & 7;
            insn.rs = mid;
            insn.extra = ((first >> 6) & 6) | ((first >> 3) & 1);
            break;
        }
        /* fall through */
    case PI32V2_DIV_U_RRR:
    case PI32V2_DIV_S_RRR:
        if (insn.op == PI32V2_ADD_RRR && (words[1] & 15) == 2) {
            insn.op = PI32V2_SUB_RRR;
        }
        if (insn.op == PI32V2_DIV_U_RRR && (words[1] & 15) == 1) {
            insn.op = PI32V2_DIV_S_RRR;
        }
        if ((words[1] & 15) != (insn.op == PI32V2_SUB_RRR ? 2 :
                               insn.op == PI32V2_DIV_S_RRR ? 1 : 0)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_LSL_RRR:
    case PI32V2_LSR_RRR:
    case PI32V2_ASR_RRR:
    case PI32V2_SAT_LSL_RRR:
    case PI32V2_SHIFT_RRR_MEM_PAR: {
        static const PI32V2Opcode shifts[] = {
            PI32V2_LSL_RRR, PI32V2_SAT_LSL_RRR, PI32V2_LSR_RRR, PI32V2_ASR_RRR,
        };
        unsigned selector;

        if (encoding->length == 2) {
            insn.rd = insn.rs = first & 7;
            insn.extra = mid;
            break;
        }
        if (insn.op == PI32V2_SHIFT_RRR_MEM_PAR && encoding->length == 4) {
            if ((words[1] & 0xe088) != 0x6080) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.rd = insn.rs = first & 7;
            insn.imm = mid;
            insn.extra = ((uint32_t)PI32V2_LSL_RRR << 16) | words[1];
            break;
        }
        selector = words[1] & 15;
        if (selector >= sizeof(shifts) / sizeof(shifts[0])) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (encoding->length == 6) {
            unsigned suffix = words[2] & 0xe088;

            if (suffix != 0x6000 && suffix != 0x6080 &&
                !(suffix == 0x4008 && shifts[selector] == PI32V2_LSR_RRR)) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.imm = (words[1] >> 8) & 15;
            insn.extra = ((uint32_t)shifts[selector] << 16) | words[2];
        } else {
            insn.op = shifts[selector];
            insn.extra = (words[1] >> 8) & 15;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        break;
    }
    case PI32V2_ADD_RRR_LD_W_PAR: {
        unsigned selector = words[1] & 15;
        unsigned suffix = words[2] & 0xe088;
        bool sub = selector == 2;

        if (selector != 0 && !sub) {
            insn.op = PI32V2_ILLEGAL;
        } else if (suffix == 0x6000 || (words[2] & 0xe0d0) == 0x2000) {
            insn.op = sub ? PI32V2_SUB_RRR_LD_W_PAR : PI32V2_ADD_RRR_LD_W_PAR;
        } else if (suffix == 0x6080) {
            insn.op = sub ? PI32V2_SUB_RRR_ST_W_PAR : PI32V2_ADD_RRR_ST_W_PAR;
        } else if ((words[2] & 0xe0d0) == 0x2080) {
            insn.op = sub ? PI32V2_SUB_RRR_ST_W_PAR : PI32V2_ADD_RRR_ST_W_PAR;
        } else if (sub && suffix == 0x4088) {
            insn.op = PI32V2_SUB_RRR_ST_B_PAR;
        } else if (!sub && suffix == 0x4008 &&
                   (words[2] & 7) != (words[1] >> 12)) {
            insn.op = PI32V2_ADD_RRR_LD_BU_PAR;
        } else if (!sub && suffix == 0x6088) {
            insn.op = PI32V2_ADD_RRR_ST_H_PAR;
        } else if (!sub && (words[2] & 0xff80) == 0x0700) {
            unsigned base = (words[2] >> 4) & 7;
            unsigned dst = words[2] & 7;
            unsigned add_registers = (1U << (words[1] >> 12)) |
                                     (1U << ((words[1] >> 8) & 15)) |
                                     (1U << ((words[1] >> 4) & 15));

            /* The firmware pair has independent registers in both slots. */
            insn.op = (base != dst &&
                       !(add_registers & ((1U << base) | (1U << dst)))) ?
                      PI32V2_ADD_RRR_LD_BU_POST_PAR : PI32V2_ILLEGAL;
        } else {
            insn.op = PI32V2_ILLEGAL;
        }
        if (insn.op != PI32V2_ILLEGAL) {
            insn.rd = words[1] >> 12;
            insn.rs = (words[1] >> 4) & 15;
            insn.imm = (words[1] >> 8) & 15;
            insn.extra = words[2];
        }
        break;
    }
    case PI32V2_SUB_MEM_W_PAR:
        if ((words[1] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_SUB_RRR_LD_W_PAR;
        } else if ((words[1] & 0xe0d0) == 0x2080) {
            insn.op = PI32V2_SUB_RRR_ST_W_PAR;
        } else if ((words[1] & 0xe088) == 0x4008 &&
                   (words[1] & 7) != (first & 7)) {
            insn.op = PI32V2_SUB_RRR_LD_BU_PAR;
        } else if ((words[1] & 0xe008) != 0x6000) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.imm = ((first >> 6) & 6) | ((first >> 3) & 1);
        insn.extra = words[1];
        break;
    case PI32V2_IF_GE_RR:
    case PI32V2_IFS_GE_RR:
    case PI32V2_IFS_LT_RR:
    case PI32V2_IFS_GT_RR:
    case PI32V2_IFS_LE_RR:
    case PI32V2_IF_LT_RR:
    case PI32V2_IF_GT_RR:
    case PI32V2_IF_LE_RR:
    case PI32V2_IF_NE_RR:
    case PI32V2_IF_EQ_RR:
        if (words[1] & 0x80) {
            if (words[1] & 0x7f) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            switch (insn.op) {
            case PI32V2_IF_GE_RR:
                insn.op = PI32V2_IFF_UGE_RR;
                break;
            case PI32V2_IFS_LE_RR:
                insn.op = PI32V2_IFF_ULE_RR;
                break;
            case PI32V2_IFS_GT_RR:
                insn.op = PI32V2_IFF_GT_RR;
                break;
            case PI32V2_IF_LT_RR:
                insn.op = PI32V2_IFF_LT_RR;
                break;
            case PI32V2_IF_EQ_RR:
                insn.op = PI32V2_IFF_EQ_RR;
                break;
            case PI32V2_IF_NE_RR:
                insn.op = PI32V2_IFF_UNE_RR;
                break;
            default:
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            if (insn.op == PI32V2_ILLEGAL) {
                break;
            }
        }
        insn.rs = first & 15;
        insn.rd = (words[1] >> 8) & 15;
        insn.extra = words[1] >> 12;
        break;
    case PI32V2_IF_EQ_AND_RR:
    case PI32V2_IF_NE_AND_RR:
        if (words[1] & 0x7f) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (words[1] & 0x80) {
            insn.op = PI32V2_IF_NE_AND_RR;
        }
        insn.rs = first & 15;
        insn.rd = (words[1] >> 8) & 15;
        insn.extra = words[1] >> 12;
        break;
    case PI32V2_MUL_RR_MEM_W_PAR:
        if ((words[1] & 0xe088) == 0x4008 &&
            (words[1] & 7) != (first & 15)) {
            insn.op = PI32V2_MUL_RR_LD_BU_PAR;
        } else if ((words[1] & 0xe088) != 0x6000 &&
            (words[1] & 0xe0d0) != 0x2000 &&
            (words[1] & 0xe0d0) != 0x2080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 15;
        insn.rs = (first >> 4) & 15;
        insn.extra = words[1];
        break;
    case PI32V2_ZERO_LD_PAR:
        if ((words[1] & 0xe0d0) == 0x2080 ||
            (words[1] & 0xe088) == 0x6080) {
            insn.op = PI32V2_ZERO_ST_W_PAR;
        } else if ((words[1] & 0xe0d0) != 0x2000 &&
                   (words[1] & 0xe088) != 0x6000 &&
                   (words[1] & 0xe088) != 0x4008) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = 8 + (first & 7);
        insn.extra = words[1];
        break;
    case PI32V2_ZERO_PAIR_ST_W_PAR:
    case PI32V2_ZERO_PAIR_LD_W_PAR:
        if ((words[1] & 0xe0d0) == 0x2000 ||
            (words[1] & 0xe088) == 0x6000) {
            insn.op = PI32V2_ZERO_PAIR_LD_W_PAR;
        } else if ((words[1] & 0xe0d0) != 0x2080 &&
                   (words[1] & 0xe088) != 0x6080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 14;
        insn.extra = words[1];
        break;
    case PI32V2_ZERO_PAIR:
        insn.rd = first & 14;
        break;
    case PI32V2_LD_W_SP:
    case PI32V2_ST_W_SP:
        if (encoding->length == 2) {
            insn.rd = first & 15;
            insn.imm = ((((first >> 5) & 1) << 5) | low) * 4;
            break;
        }
        if (words[1] & 2) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.op = (words[1] & 1) ? PI32V2_ST_W_SP : PI32V2_LD_W_SP;
        insn.rd = words[1] >> 12;
        insn.imm = words[1] & 0xffc;
        break;
    case PI32V2_ST_B_SP:
    case PI32V2_LD_BU_SP:
        insn.rd = words[1] >> 12;
        insn.imm = words[1] & 0xfff;
        break;
    case PI32V2_LD_HU_SP:
        insn.op = (words[1] & 1) ? PI32V2_ST_H_SP : PI32V2_LD_HU_SP;
        /* fall through */
    case PI32V2_LD_HS_SP:
        if (insn.op == PI32V2_LD_HS_SP && (words[1] & 1)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.imm = words[1] & 0xffe;
        break;
    case PI32V2_ST_D_SP:
    case PI32V2_LD_D_SP:
        if ((words[1] & 0x1002) != 0) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (!(words[1] & 1)) {
            insn.op = PI32V2_LD_D_SP;
        }
        insn.rd = words[1] >> 12;
        insn.imm = words[1] & 0xffc;
        break;
    case PI32V2_LOGIC_W_R:
    case PI32V2_LOGIC_W_BIT_R:
    case PI32V2_ADD_W_R:
    case PI32V2_SUB_W_R:
        if (insn.op == PI32V2_ADD_W_R) {
            if ((words[1] & 3) == 2) {
                insn.op = PI32V2_SUB_W_R;
            } else if (words[1] & 3) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
        }
        insn.rs = words[1] >> 12;
        insn.rd = (words[1] >> 8) & 15;
        insn.imm = signed_field((words[1] >> 2) & 63, 6) * 4;
        insn.extra = insn.op == PI32V2_SUB_W_R ? 0 : (words[1] & 3);
        break;
    case PI32V2_LD_W_PRE_REG:
    case PI32V2_ST_W_PRE_REG:
        if ((words[1] & 15) == 2) {
            insn.op = PI32V2_LD_W_PRE_REG;
        } else if ((words[1] & 15) != 3) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_BGT_MODIMM:
    case PI32V2_BLE_MODIMM:
    case PI32V2_BEQ_MODIMM:
    case PI32V2_BNE_MODIMM:
    case PI32V2_BLT_MODIMM:
    case PI32V2_BGE_MODIMM:
    case PI32V2_BGES_MODIMM:
    case PI32V2_BLTS_MODIMM:
        insn.rs = words[1] >> 12;
        insn.extra = modified_immediate(words[1] & 0xfff);
        insn.imm = signed_field(words[2], 16) * 2;
        break;
    case PI32V2_MUL_RRR:
    case PI32V2_MUL_RRR_MEM_W_PAR:
    case PI32V2_MUL_RRR_ST_W_SP_PAR:
        if (words[1] & 15) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (encoding->length == 6) {
            unsigned suffix = words[2] & 0xe088;

            if ((words[2] & 0xe0d0) == 0x2080) {
                insn.op = PI32V2_MUL_RRR_ST_W_SP_PAR;
            } else if (suffix == 0x4088) {
                insn.op = PI32V2_MUL_RRR_ST_B_PAR;
            } else if (suffix != 0x6000 && suffix != 0x6080 &&
                       (words[2] & 0xe0d0) != 0x2000) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.imm = words[2];
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_SMAX_RRR:
    case PI32V2_UMAX_RRR:
    case PI32V2_UMIN_RRR:
    case PI32V2_SMIN_RRR: {
        bool signed_op = words[1] & 1;

        if (encoding->length == 6) {
            unsigned suffix = words[2] & 0xe088;
            unsigned stack_suffix = words[2] & 0xe0d0;
            bool stack_word = stack_suffix == 0x2000 || stack_suffix == 0x2080;

            if ((words[1] & 0xe) ||
                (suffix != 0x6000 && suffix != 0x6080 && !stack_word)) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.imm = words[2];
        } else if (insn.op == PI32V2_SMAX_RRR && !signed_op &&
                   (first != 0xe434 || (words[1] & 15))) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (insn.op == PI32V2_SMAX_RRR && !signed_op) {
            insn.op = PI32V2_UMAX_RRR;
        } else if (insn.op == PI32V2_UMIN_RRR && signed_op) {
            insn.op = PI32V2_SMIN_RRR;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    }
    case PI32V2_LOGIC_RRR_W_PAR: {
        unsigned selector = words[1] & 15;
        unsigned suffix = words[2] & 0xe088;
        bool byte_load = suffix == 0x4008 && (words[2] & 7) != (words[1] >> 12);
        unsigned stack_suffix = words[2] & 0xe0d0;
        bool or_stack_word = selector == 0 &&
                             (stack_suffix == 0x2000 || stack_suffix == 0x2080);

        if (selector == 2 && stack_suffix == 0x2000) {
            insn.op = PI32V2_AND_RRR_LD_SP_PAR;
        } else if (selector > 3 ||
                   (suffix != 0x6000 && suffix != 0x6080 && !byte_load &&
                    !or_stack_word)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        insn.imm = words[2] | (selector << 16);
        break;
    }
    case PI32V2_LOGIC_RRR:
    case PI32V2_LOGIC_BIT_RRR:
        if (encoding->length == 2) {
            insn.rd = insn.rs = first & 7;
            insn.extra = mid;
            break;
        }
        if ((words[1] & 15) > 3) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        insn.imm = words[1] & 3;
        break;
    case PI32V2_AND_BIT_ST_W_SP_PAR:
        if ((words[1] & 15) != 2 || (words[2] & 0xe0d0) != 0x2080 ||
            (words[2] & 15) == (words[1] >> 12)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        insn.imm = words[2];
        break;
    case PI32V2_AND_IMM_ST_SP_PAR:
        if ((words[2] & 0xe088) == 0x4008) {
            insn.op = PI32V2_AND_IMM_LD_BU_PAR;
        } else if ((words[2] & 0xe088) == 0x6008) {
            insn.op = PI32V2_AND_IMM_LD_HU_PAR;
        } else if ((words[2] & 0xe088) == 0x6000 ||
                   (words[2] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_AND_IMM_LD_W_PAR;
        } else if ((words[2] & 0xe0d0) != 0x2080 &&
                   (words[2] & 0xe088) != 0x4088 &&
                   (words[2] & 0xe088) != 0x6088 &&
                   (words[2] & 0xe088) != 0x6080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = words[2];
        /* fall through */
    case PI32V2_AND_IMM:
        if (encoding->length == 2) {
            insn.rd = insn.rs = first & 7;
            insn.imm = ~(UINT32_C(1) << low);
            break;
        }
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = modified_immediate(words[1] & 0xfff);
        if (first & 16) {
            insn.imm = ~insn.imm;
        }
        break;
    case PI32V2_OR_BIT:
    case PI32V2_XOR_BIT:
        insn.rd = insn.rs = first & 7;
        insn.imm = UINT32_C(1) << low;
        break;
    case PI32V2_LD_W_INDEX:
        if ((words[1] & 6) != 2) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (words[1] & 1) {
            insn.op = PI32V2_ST_W_INDEX;
        }
        insn.imm = (words[1] & 8) ? 2 : 0;
        goto indexed_operands;
    case PI32V2_LD_BU_INDEX:
    case PI32V2_LD_BS_INDEX:
        if ((words[1] & 15) > 2) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (words[1] & 2) {
            insn.op = PI32V2_LD_BS_INDEX;
        }
        if (words[1] & 1) {
            insn.op = PI32V2_ST_B_INDEX;
        }
        goto indexed_operands;
    case PI32V2_LD_HU_INDEX: {
        static const PI32V2Opcode halfword_ops[] = {
            PI32V2_LD_HU_INDEX, PI32V2_ST_H_INDEX,
            PI32V2_LD_HS_INDEX, PI32V2_ST_H_HI_INDEX,
        };

        if (words[1] & 4) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.op = halfword_ops[words[1] & 3];
        insn.imm = (words[1] & 8) != 0;
        goto indexed_operands;
    }
    indexed_operands:
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_TESTSET_B:
        insn.rs = first & 15;
        break;
    case PI32V2_BEQ_FLAGS:
        insn.imm = signed_field(words[1], 16) * 2;
        break;
    case PI32V2_REP_ST_W_POST:
        if ((words[1] & 0xff80) == 0x0780) {
            insn = pi32v2_decode(words + 1);
            insn.op = PI32V2_REP_ST_B_POST;
            insn.extra = low + 1;
            break;
        }
        if ((words[1] & 0xff80) != 0x0580) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = low + 1;
        first = words[1];
        mid = (first >> 4) & 7;
        /* fall through */
    case PI32V2_ST_W_POST:
    case PI32V2_LD_W_POST:
        insn.rd = first & 7;
        insn.rs = mid;
        insn.imm = (first & 8) ? -4 : 4;
        break;
    case PI32V2_REP_COPY_POST:
        if ((words[1] & 0xfffe) == 0xeed2) {
            insn = pi32v2_decode(words + 1);
            insn.op = PI32V2_REP_ST_B_POST;
            insn.extra = low + 1;
            break;
        }
        if ((words[1] & 0xfff8) == 0xecd8 && (words[2] & 3) == 1) {
            insn = pi32v2_decode(words + 1);
            insn.op = PI32V2_REP_ST_W_POST;
            insn.extra = low + 1;
            break;
        }
        if ((words[1] & 0xfffc) == 0xedd0 && (words[2] & 1)) {
            insn = pi32v2_decode(words + 1);
            insn.op = PI32V2_REP_ST_H_POST;
            insn.extra = low + 1;
            break;
        }
        if (!(((words[1] & 0xff80) == 0x0500 &&
               (words[2] & 0xff80) == 0x0580) ||
              ((words[1] & 0xff80) == 0x0600 &&
               (words[2] & 0xff80) == 0x0680) ||
              ((words[1] & 0xff80) == 0x0700 &&
               (words[2] & 0xff80) == 0x0780))) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.imm = low + 1;
        insn.extra = ((uint32_t)words[2] << 16) | words[1];
        break;
    case PI32V2_REP_COPY_POST_LONG_STORE: {
        PI32V2Insn store;

        if (((words[1] & 0xfffe) == 0xeed0 &&
             (words[3] & 0xff80) == 0x0780) ||
            ((words[1] & 0xfff8) == 0xecd8 && !(words[2] & 3) &&
             (words[3] & 0xff80) == 0x0580)) {
            PI32V2Insn load = pi32v2_decode(words + 1);
            unsigned dest = (words[3] >> 4) & 7;

            if ((words[3] & 7) != load.rd || load.rd == load.rs ||
                dest == load.rd || dest == load.rs) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn = load;
            insn.op = PI32V2_REP_COPY_POST_LONG_LOAD;
            insn.extra = ((low + 1) << 16) | words[3];
            break;
        }
        if (!(((words[1] & 0xff80) == 0x0500 &&
               (words[2] & 0xfff8) == 0xecd8 && (words[3] & 3) == 1) ||
              ((words[1] & 0xff80) == 0x0700 &&
               (words[2] & 0xfffe) == 0xeed2))) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        store = pi32v2_decode(words + 2);
        insn.rd = store.rd;
        insn.rs = store.rs;
        insn.imm = low + 1;
        insn.extra = ((uint32_t)store.imm << 16) | words[1];
        break;
    }
    case PI32V2_REP_COPY_POST_LONG_BYTE: {
        if ((words[1] & 0xfffe) != 0xeed0 || (words[3] & 0xfffe) != 0xeed2) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        PI32V2Insn load = pi32v2_decode(words + 1);
        PI32V2Insn store = pi32v2_decode(words + 3);

        if (load.rd != store.rd || load.rd == load.rs ||
            store.rs == load.rd || store.rs == load.rs) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn = load;
        insn.op = PI32V2_REP_COPY_POST_LONG_BYTE;
        /* Pack the repeat count, store base and signed stride. */
        insn.extra = ((low + 1) << 24) | (store.rs << 16) | (uint16_t)store.imm;
        break;
    }
    case PI32V2_ST_H_POST:
    case PI32V2_LD_HU_POST:
    case PI32V2_LD_HS_POST:
        if (encoding->length == 2) {
            insn.rd = first & 7;
            insn.rs = mid;
            insn.imm = (first & 8) ? -2 : 2;
            break;
        }
        if (insn.op == PI32V2_LD_HS_POST) {
            if (words[1] & 1) {
                insn.op = PI32V2_ST_H_HI_POST;
            }
        } else if (!(words[1] & 1)) {
            insn.op = PI32V2_LD_HU_POST;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.imm = signed_field(((first & 3) << 7) |
                                ((words[1] >> 5) & 0x78) |
                                ((words[1] >> 1) & 7), 9) * 2;
        break;
    case PI32V2_REP_ADD_ST_W: {
        unsigned counter = first & 15;

        if ((words[1] & 0xffc0) != 0xf100 ||
            (words[3] & 0xe088) != 0x6080 ||
            (words[1] & 15) == counter) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] & 15;
        insn.rs = words[2] >> 12;
        insn.imm = signed_field(((words[1] & 0x30) << 8) |
                                (words[2] & 0xfff), 14);
        insn.extra = ((uint32_t)counter << 16) | words[3];
        break;
    }
    case PI32V2_LI_S16_MEM_PAR:
        if ((words[2] & 0xe088) != 0x4088 &&
            (words[2] & 0xe088) != 0x6080 &&
            (words[2] & 0xe0d0) != 0x2080 &&
            (words[2] & 0xe0d0) != 0x2000 &&
            (words[2] & 0xe088) != 0x6008 &&
            !(((words[2] & 0xe088) == 0x6000 ||
               (words[2] & 0xe088) == 0x4008 ||
               (words[2] & 0xe088) == 0x6088) &&
              (words[2] & 7) != (first & 15))) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = words[2];
        /* fall through */
    case PI32V2_LI_S16:
        insn.rd = first & 15;
        insn.imm = signed_field(words[1], 16);
        break;
    case PI32V2_CALL_R:
    case PI32V2_GOTO_R:
        insn.rs = first & 15;
        break;
    case PI32V2_ADD_NEG7:
        insn.rd = insn.rs = first & 7;
        insn.imm = (((first >> 3) & 3) << 5) + low - 128;
        break;
    case PI32V2_ADD_COMPACT_U7:
        insn.rd = insn.rs = first & 7;
        insn.imm = low + (((first >> 3) & 3) << 5);
        break;
    case PI32V2_EXT_L_U:
    case PI32V2_EXT_L_S:
    case PI32V2_EXT_B_U:
    case PI32V2_EXT_B_S:
        insn.rd = first & 7;
        insn.rs = mid;
        break;
    case PI32V2_EXT_B_S_ST_PAR:
        if ((words[1] & 0xe088) != 0x4088 &&
            (words[1] & 0xe0d0) != 0x2080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.extra = words[1];
        break;
    case PI32V2_EXT_L_S_LD_W_SP_PAR:
        if ((words[1] & 0xe088) == 0x6008 &&
            (words[1] & 7) != (first & 7)) {
            insn.op = PI32V2_EXT_L_S_LD_HU_PAR;
        } else if ((words[1] & 0xe0d0) != 0x2000) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.extra = words[1];
        break;
    case PI32V2_EXT_B_U_ST_SP_PAR:
    case PI32V2_EXT_L_U_ST_SP_PAR:
    case PI32V2_EXT_L_U_LD_PAR:
    case PI32V2_EXT_B_U_LD_BU_PAR:
    case PI32V2_EXT_B_U_LD_HU_PAR:
    case PI32V2_EXT_B_U_LD_W_PAR:
    case PI32V2_EXT_B_U_LD_W_SP_PAR:
    case PI32V2_OR_RR_ST_SP_PAR:
    case PI32V2_OR_RR_LD_W_PAR:
    case PI32V2_OR_RR_LD_W_SP_PAR:
        if (insn.op == PI32V2_EXT_B_U_ST_SP_PAR &&
            (words[1] & 0xe088) == 0x4008) {
            insn.op = PI32V2_EXT_B_U_LD_BU_PAR;
        } else if (insn.op == PI32V2_EXT_B_U_ST_SP_PAR &&
                   (words[1] & 0xe088) == 0x6008) {
            insn.op = PI32V2_EXT_B_U_LD_HU_PAR;
        } else if (insn.op == PI32V2_EXT_B_U_ST_SP_PAR &&
                   (words[1] & 0xe088) == 0x6000) {
            insn.op = PI32V2_EXT_B_U_LD_W_PAR;
        } else if (insn.op == PI32V2_EXT_B_U_ST_SP_PAR &&
                   (words[1] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_EXT_B_U_LD_W_SP_PAR;
        } else if (insn.op == PI32V2_EXT_L_U_ST_SP_PAR &&
                   ((words[1] & 0xe080) == 0x6000 ||
                    (words[1] & 0xe0d0) == 0x2000)) {
            insn.op = PI32V2_EXT_L_U_LD_PAR;
        } else if (insn.op == PI32V2_OR_RR_ST_SP_PAR &&
                   (words[1] & 0xe088) == 0x4008) {
            insn.op = PI32V2_OR_RR_LD_BU_PAR;
        } else if (insn.op == PI32V2_OR_RR_ST_SP_PAR &&
                   (words[1] & 0xe080) == 0x6000 &&
                   (words[1] & 7) != (first & 7)) {
            /* Result priority for a shared destination is unverified. */
            insn.op = (words[1] & 8) ? PI32V2_OR_RR_LD_HU_PAR :
                                      PI32V2_OR_RR_LD_W_PAR;
        } else if (insn.op == PI32V2_OR_RR_ST_SP_PAR &&
                   (words[1] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_OR_RR_LD_W_SP_PAR;
        } else if ((words[1] & 0xe0d0) != 0x2080 &&
                   !((insn.op == PI32V2_EXT_B_U_ST_SP_PAR ||
                      insn.op == PI32V2_OR_RR_ST_SP_PAR) &&
                     (words[1] & 0xe088) == 0x4088) &&
                   !(insn.op == PI32V2_EXT_B_U_ST_SP_PAR &&
                     (words[1] & 0xe080) == 0x6080) &&
                   !(insn.op == PI32V2_EXT_L_U_ST_SP_PAR &&
                     (words[1] & 0xe088) == 0x6088)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.extra = words[1];
        break;
    case PI32V2_AND_RR_MEM_PAR:
        if ((words[1] & 0xe088) == 0x6080) {
            insn.op = PI32V2_AND_RR_ST_W_PAR;
        } else if ((words[1] & 0xe0d0) != 0x2000 &&
                   (words[1] & 0xe0d0) != 0x2080 &&
                   (words[1] & 0xe088) != 0x4008 &&
                   !((words[1] & 0xe088) == 0x6000 &&
                     (words[1] & 7) != (first & 7))) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = first & 7;
        insn.extra = mid;
        insn.imm = words[1];
        break;
    case PI32V2_ADD_SP:
        if (encoding->length == 2) {
            insn.imm = signed_field((((first >> 5) & 7) << 5) | low, 8) * 4;
        } else if (words[1] & 0xe003) {
            insn.op = PI32V2_ILLEGAL;
        } else {
            insn.imm = signed_field(words[1] & 0x1ffc, 13);
        }
        break;
    case PI32V2_ADD_R_SP:
        if (encoding->length == 2) {
            insn.rd = first & 7;
            insn.imm = (((first >> 5) & 3) << 5) | low;
        } else {
            insn.rd = words[1] >> 12;
            insn.imm = words[1] & 0xfff;
        }
        break;
    case PI32V2_MOV_SP_ST_W_PAR:
        if ((words[1] & 0x0fff) != 0x0e00 ||
            (words[2] & 0xe0d0) != 0x2080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.extra = words[2];
        break;
    case PI32V2_MOV_RETS:
        switch (words[1] & 0x0fff) {
        case 0x0300:
            insn.rd = words[1] >> 12;
            break;
        case 0x0600:
            insn.op = PI32V2_MOV_CNUM;
            insn.rd = words[1] >> 12;
            break;
        case 0x0500:
            insn.op = PI32V2_MOV_PSR;
            insn.rd = words[1] >> 12;
            break;
        case 0x0b00:
            insn.op = PI32V2_MOV_ICFG;
            insn.rd = words[1] >> 12;
            break;
        case 0x0b80:
            insn.op = PI32V2_SET_ICFG;
            insn.rs = words[1] >> 12;
            break;
        case 0x0e80:
            insn.op = PI32V2_SET_SP;
            insn.rs = words[1] >> 12;
            break;
        case 0x0e00:
            insn.op = PI32V2_MOV_SP;
            insn.rd = words[1] >> 12;
            break;
        default:
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        break;
    case PI32V2_ADD_RR_ST_W_PAR:
        switch (words[1] & 0xe088) {
        case 0x4008:
            /* The result of competing writes is unverified for this pair. */
            insn.op = (words[1] & 7) == (first & 15) ?
                      PI32V2_ILLEGAL : PI32V2_ADD_RR_LD_BU_PAR;
            break;
        case 0x4088:
            insn.op = PI32V2_ADD_RRR_ST_B_PAR;
            break;
        case 0x6000:
            insn.op = PI32V2_ADD_RR_LD_W_PAR;
            break;
        case 0x6008:
            insn.op = PI32V2_ADD_RR_LD_HU_PAR;
            break;
        case 0x6080:
            break;
        default:
            if ((words[1] & 0xe0d0) == 0x2080) {
                break;
            }
            /* A stack load may overwrite the add source, but not its result. */
            insn.op = (words[1] & 0xe0d0) == 0x2000 &&
                      (words[1] & 15) != (first & 15) ?
                      PI32V2_ADD_RR_LD_W_PAR : PI32V2_ILLEGAL;
            break;
        }
        if (insn.op != PI32V2_ILLEGAL) {
            insn.rd = first & 15;
            insn.rs = (first >> 4) & 15;
            insn.extra = words[1];
            if (insn.op != PI32V2_ADD_RR_ST_W_PAR) {
                insn.imm = insn.rd;
            }
        }
        break;
    case PI32V2_MOV_RR:
    case PI32V2_ADD_RR:
    case PI32V2_MUL_RR:
        insn.rd = first & 15;
        insn.rs = (first >> 4) & 15;
        break;
    case PI32V2_ADD_RR_LD_W_PAR:
    case PI32V2_ADD_RR_LD_HU_PAR:
        if ((words[1] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_ADD_RRR_LD_W_PAR;
        } else if ((words[1] & 0xe088) == 0x6000) {
            insn.op = PI32V2_ADD_RR_LD_W_PAR;
        } else if ((words[1] & 0xe088) == 0x4088) {
            insn.op = PI32V2_ADD_RRR_ST_B_PAR;
        } else if ((words[1] & 0xe088) == 0x6080 ||
                   (words[1] & 0xe0d0) == 0x2080) {
            insn.op = PI32V2_ADD_RRR_ST_W_PAR;
        } else if ((words[1] & 0xe088) != 0x6008) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.imm = ((first >> 6) & 6) | ((first >> 3) & 1);
        insn.extra = words[1];
        break;
    case PI32V2_MOV_PAIR:
        if (encoding->length == 4) {
            unsigned suffix = words[1] & 0xe088;
            unsigned stack_suffix = words[1] & 0xe0d0;
            unsigned dest_pair = first & 14;
            unsigned load_pair = words[1] & 6;
            unsigned base_pair = (words[1] >> 4) & 6;
            bool narrow = load_pair != dest_pair &&
                          (suffix == 0x4008 ||
                           (suffix == 0x6008 && base_pair != dest_pair));

            if (suffix != 0x6000 && suffix != 0x6080 && !narrow &&
                stack_suffix != 0x2000 && stack_suffix != 0x2080) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.extra = words[1];
        }
        insn.rd = first & 14;
        insn.rs = (first >> 4) & 14;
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
        if (encoding->length == 6) {
            if (first >= 0xff40 && first <= 0xff42 &&
                (words[1] & 0xff) == 0x80) {
                static const PI32V2Opcode float_ops[] = {
                    PI32V2_BFEQ_RR, PI32V2_BFUNE_RR, PI32V2_BFUGE_RR,
                };

                insn.op = float_ops[first - 0xff40];
            } else if (insn.op == PI32V2_BFLT_RR) {
                unsigned form = words[1] & 0xff;

                if (form != 0 && form != 0x80) {
                    insn.op = PI32V2_ILLEGAL;
                    break;
                }
                if (form == 0) {
                    insn.op = PI32V2_BLT_RR;
                }
            } else if (first >= 0xff4a && first <= 0xff4d) {
                static const PI32V2Opcode float_ops[] = {
                    PI32V2_BFGE_RR, PI32V2_BFULT_RR,
                    PI32V2_BFGT_RR, PI32V2_BFULE_RR,
                };
                unsigned form = words[1] & 0xff;

                if (form != 0 && form != 0x80) {
                    insn.op = PI32V2_ILLEGAL;
                    break;
                }
                if (form == 0x80) {
                    insn.op = float_ops[first - 0xff4a];
                }
            } else if (words[1] & 0x80) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.rd = words[1] >> 12;
            insn.rs = (words[1] >> 8) & 15;
            insn.imm = signed_field(words[2], 16) * 2;
            break;
        }
        if ((words[1] & 0x0e00) == 0x0800) {
            switch (insn.op) {
            case PI32V2_BEQ_RR:
                insn.op = PI32V2_BFEQ_RR;
                break;
            case PI32V2_BNE_RR:
                insn.op = PI32V2_BFUNE_RR;
                break;
            case PI32V2_BGE_RR:
                insn.op = PI32V2_BFUGE_RR;
                break;
            case PI32V2_BLT_RR:
                insn.op = PI32V2_BFLT_RR;
                break;
            case PI32V2_BLES_RR:
                insn.op = PI32V2_BFULE_RR;
                break;
            default:
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            if (insn.op == PI32V2_ILLEGAL) {
                break;
            }
        } else if (words[1] & (insn.op == PI32V2_BEQ_RR ? 0x0e00 : 0x0800)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = first & 15;
        insn.imm = signed_field(words[1] & 0x1ff, 9) * 2;
        break;
    case PI32V2_BEQ_S10:
    case PI32V2_BNE_S10:
    case PI32V2_BGT_U10:
    case PI32V2_BGT_U12:
    case PI32V2_BLT_U12:
    case PI32V2_BLE_U10:
    case PI32V2_BLT_U10:
    case PI32V2_BGE_U10:
    case PI32V2_BGE_U12:
    case PI32V2_BGT_S10:
    case PI32V2_BLE_S10:
    case PI32V2_BGE_S10:
    case PI32V2_BGE_S12:
    case PI32V2_BLT_S10:
        if (encoding->length == 6) {
            insn.rs = words[1] >> 12;
            insn.extra = words[1] & 0xfff;
            if (insn.op != PI32V2_BGT_U12 && insn.op != PI32V2_BLT_U12 &&
                insn.op != PI32V2_BGE_U12) {
                insn.extra = signed_field(insn.extra, 12);
            }
            insn.imm = signed_field(words[2], 16) * 2;
            break;
        }
        insn.rs = first & 15;
        insn.imm = signed_field(words[1] & 0x1ff, 9) * 2;
        insn.extra = (((first >> 4) & 7) << 7) | (words[1] >> 9);
        if (insn.op == PI32V2_BEQ_S10 || insn.op == PI32V2_BNE_S10 ||
            insn.op == PI32V2_BGT_S10 || insn.op == PI32V2_BLT_S10 ||
            insn.op == PI32V2_BGE_S10 || insn.op == PI32V2_BLE_S10) {
            insn.extra = signed_field(insn.extra, 10);
        }
        break;
    case PI32V2_BEQ_AND_RR:
    case PI32V2_BNE_AND_RR:
        insn.rs = first & 15;
        insn.rd = (first >> 4) & 15;
        insn.imm = signed_field(words[1], 16) * 2;
        break;
    case PI32V2_TBB:
    case PI32V2_TBH:
        insn.rs = first & 15;
        break;
    case PI32V2_IF_NE_IMM:
        if (words[1] & 0x3000) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rs = first & 15;
        insn.imm = modified_immediate(words[1] & 0xfff);
        insn.extra = (words[1] >> 14) + 1;
        break;
    case PI32V2_IFS_GE_S12:
    case PI32V2_IFS_LE_S12:
    case PI32V2_IFS_LE_MODIMM:
    case PI32V2_IFS_GT_S12:
    case PI32V2_IFS_LT_S12:
    case PI32V2_IFS_LT_MODIMM:
    case PI32V2_IF_NE_S12:
    case PI32V2_IF_LE_U12:
    case PI32V2_IF_LT_U12:
    case PI32V2_IF_GE_U12:
    case PI32V2_IF_GT_U12:
    case PI32V2_IF_GE_MODIMM:
    case PI32V2_IF_GT_MODIMM:
    case PI32V2_IF_LE_MODIMM:
    case PI32V2_IF_EQ_IMM:
    case PI32V2_IF_NE_AND_IMM:
    case PI32V2_IF_EQ_AND_IMM:
        insn.rs = first & 15;
        insn.imm = words[1] & 0xfff;
        if (insn.op == PI32V2_IFS_GE_S12 || insn.op == PI32V2_IFS_LE_S12 ||
            insn.op == PI32V2_IFS_LT_S12 || insn.op == PI32V2_IFS_GT_S12 ||
            insn.op == PI32V2_IF_NE_S12) {
            insn.imm = signed_field(insn.imm, 12);
        } else if (insn.op == PI32V2_IF_NE_AND_IMM || insn.op == PI32V2_IF_EQ_AND_IMM ||
                   insn.op == PI32V2_IF_GT_MODIMM ||
                   insn.op == PI32V2_IF_LE_MODIMM ||
                   insn.op == PI32V2_IFS_LE_MODIMM ||
                   insn.op == PI32V2_IF_GE_MODIMM ||
                   insn.op == PI32V2_IFS_LT_MODIMM ||
                   (insn.op == PI32V2_IF_EQ_IMM && !(first & 16))) {
            insn.imm = modified_immediate(insn.imm);
        } else if (insn.op == PI32V2_IF_EQ_IMM) {
            insn.imm = signed_field(insn.imm, 12);
        }
        insn.extra = words[1] >> 12;
        break;
    case PI32V2_MOV_ST_W_PAR:
        if ((words[1] & 0xff80) == 0x0500 ||
            (words[1] & 0xff80) == 0x0700) {
            if (!independent_post_access(first & 15, (first >> 4) & 15,
                                         words[1])) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.op = PI32V2_MOV_LD_PAR;
        } else if ((words[1] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_MOV_LD_PAR;
        } else if ((words[1] & 0xff80) == 0x0780) {
            insn.op = PI32V2_MOV_ST_B_PAR;
        } else if ((words[1] & 0xe0d0) != 0x2080) {
            switch (words[1] & 0xe088) {
            case 0x4008:  /* ld.bu */
            case 0x6008:  /* ld.hu */
            case 0x6000:  /* ld.w */
                insn.op = PI32V2_MOV_LD_PAR;
                break;
            case 0x6080:  /* st.w */
            case 0x6088:  /* st.h */
                break;
            case 0x4088:  /* st.b */
                insn.op = PI32V2_MOV_ST_B_PAR;
                break;
            default:
                insn.op = PI32V2_ILLEGAL;
                break;
            }
        }
        if (insn.op == PI32V2_ILLEGAL) {
            break;
        }
        insn.rd = first & 15;
        insn.rs = (first >> 4) & 15;
        insn.extra = words[1];
        break;
    case PI32V2_BEQ_BIT:
    case PI32V2_BNE_BIT:
        if (encoding->length == 6) {
            insn.rs = words[1] >> 12;
            insn.imm = signed_field(words[2], 16) * 2;
            insn.extra = modified_immediate(words[1] & 0xfff);
            break;
        }
        if (words[1] & 0x400) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (words[1] & 0x200) {
            insn.op = PI32V2_BNE_BIT;
        }
        insn.rs = first & 15;
        insn.imm = signed_field(words[1] & 0x1ff, 9) * 2;
        insn.extra = UINT32_C(1) << (words[1] >> 11);
        break;
    case PI32V2_PUSH_RETS:
    case PI32V2_PUSH_REGS:
    case PI32V2_POP_PC:
    case PI32V2_POP_RETS_REGS:
        low = first & 15;
        insn.rd = low < 4 ? low : 4;
        insn.rs = low < 4 ? 3 : low;
        break;
    case PI32V2_LSR_IMM_ST_B_PAR: {
        unsigned suffix = words[2] & 0xe088;
        PI32V2Opcode shift = immediate_shifts[(words[1] >> 10) & 3];

        if (!(words[1] & 0x0200) &&
            (suffix == 0x6000 || suffix == 0x6080 ||
             (words[2] & 0xe0d0) == 0x2080 ||
             (shift == PI32V2_ASR && (words[2] & 0xe0d0) == 0x2000 &&
              (words[2] & 15) != (words[1] >> 12)))) {
            insn.op = PI32V2_SHIFT_IMM_W_PAR;
            /* Preserve the short memory halfword below the shift opcode. */
            insn.extra = ((uint32_t)shift << 16) | words[2];
        } else if ((words[1] & 0x0e00) == 0x0800 && suffix == 0x4088) {
            insn.extra = words[2];
        } else if ((words[1] & 0x0e00) == 0x0800 && suffix == 0x4008 &&
                   (words[2] & 7) != (words[1] >> 12)) {
            insn.op = PI32V2_LSR_IMM_LD_BU_PAR;
            insn.extra = words[2];
        } else {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.imm = ((words[1] >> 4) & 16) | (words[1] & 15);
        if (!insn.imm) {
            insn.imm = 32;
        }
        break;
    }
    case PI32V2_ABS_RR:
        if (encoding->length == 6) {
            unsigned suffix = words[2] & 0xe088;
            bool store = suffix == 0x6080 || (words[2] & 0xe0d0) == 0x2080;
            /* Writeback priority for two writes to the same GPR is unknown. */
            bool load = suffix == 0x6000 && (words[2] & 7) != (words[1] >> 12);

            if ((words[1] & 0xff) || (!store && !load)) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.extra = words[2];
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 8) & 15;
        break;
    case PI32V2_ROR_IMM:
    case PI32V2_CYCC_IMM:
        if (words[1] & 0x0600) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.op = (words[1] & 0x0800) ? PI32V2_CYCC_IMM : PI32V2_ROR_IMM;
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.imm = ((words[1] >> 4) & 16) | (words[1] & 15);
        if (!insn.imm) {
            insn.imm = 32;
        }
        break;
    case PI32V2_SHIFT_PAIR_REG:
        if (words[1] & 0x10fc) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = words[1] & 3;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_SHIFT_PAIR_IMM:
    case PI32V2_SHIFT_PAIR_IMM_MEM_PAR:
        if (words[1] & 0x10f0) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (insn.op == PI32V2_SHIFT_PAIR_IMM_MEM_PAR) {
            unsigned mem_form = words[2] & 0xe088;
            unsigned low_reg = (words[1] >> 12) & 14;
            unsigned data_reg = words[2] & 7;
            unsigned base_pair = (words[2] >> 4) & 6;
            unsigned shift = (words[1] >> 10) & 3;
            bool stack_store = shift == PI32V2_PAIR_LSL &&
                               (words[2] & 0xe0d0) == 0x2080;
            bool word = stack_store || mem_form == 0x6080 ||
                        (mem_form == 0x6000 && data_reg != low_reg + 1);
            /* These SDK narrow pairs use independent memory operands. */
            bool narrow = (data_reg & 6) != low_reg && base_pair != low_reg &&
                          (((mem_form == 0x6008 || mem_form == 0x4008) &&
                            shift == PI32V2_PAIR_LSL) ||
                           (mem_form == 0x4088 && shift == PI32V2_PAIR_LSR));

            if (!word && !narrow) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
            insn.extra = words[2];
        }
        insn.rd = (words[1] >> 12) & 14;
        insn.rs = (words[1] >> 10) & 3;
        insn.imm = ((words[1] >> 4) & 0x30) | (words[1] & 15);
        if (!insn.imm) {
            insn.imm = 64;
        }
        break;
    case PI32V2_LSR:
    case PI32V2_LSL:
    case PI32V2_ASR:
    case PI32V2_SAT_LSL:
        if (encoding->length == 2) {
            insn.rd = first & 7;
            insn.rs = mid;
            insn.imm = low;
        } else {
            if (words[1] & 0x0200) {
                insn.op = PI32V2_ILLEGAL;
                return insn;
            }
            insn.op = immediate_shifts[(words[1] >> 10) & 3];
            insn.rd = words[1] >> 12;
            insn.rs = (words[1] >> 4) & 15;
            insn.imm = ((words[1] >> 4) & 16) | (words[1] & 15);
        }
        if (!insn.imm) {
            insn.imm = 32;
        }
        break;
    case PI32V2_INSERT_LD_BU_PAR:
    case PI32V2_INSERT_LD_W_PAR:
    case PI32V2_INSERT_ST_W_PAR:
        if ((words[2] & 0xe088) == 0x6000 ||
            (words[2] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_INSERT_LD_W_PAR;
        } else if ((words[2] & 0xe088) == 0x6080) {
            insn.op = PI32V2_INSERT_ST_W_PAR;
        } else if ((words[2] & 0xe088) != 0x4008) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = (uint32_t)words[2] << 16;
        /* fall through */
    case PI32V2_INSERT:
    case PI32V2_UEXTRA:
    case PI32V2_SEXTRA:
        if (insn.op == PI32V2_UEXTRA && (words[1] & 3) == 1) {
            insn.op = PI32V2_SEXTRA;
        } else if (words[1] & 3) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = (words[1] >> 7) & 31;
        insn.extra |= (words[1] >> 2) & 31;
        break;
    case PI32V2_UEXTRA_LD_BU_POST_PAR:
    case PI32V2_UEXTRA_ST_W_SP_PAR:
    case PI32V2_UEXTRA_ST_PAR:
        if ((words[1] & 3) == 1 && (words[2] & 0xe0d0) == 0x2080) {
            insn.op = PI32V2_SEXTRA_ST_W_SP_PAR;
        } else if (words[1] & 3) {
            insn.op = PI32V2_ILLEGAL;
            break;
        } else if ((words[2] & 0xe080) == 0x6000 ||
                   (words[2] & 0xe088) == 0x4008 ||
                   ((words[2] & 0xe0d0) == 0x2000 &&
                    (words[2] & 15) != (first & 15))) {
            insn.op = PI32V2_UEXTRA_LD_PAR;
        } else if ((words[2] & 0xe088) == 0x6080 ||
                   (words[2] & 0xe088) == 0x4088) {
            insn.op = PI32V2_UEXTRA_ST_PAR;
        } else if ((words[2] & 0xe0d0) == 0x2080) {
            insn.op = PI32V2_UEXTRA_ST_W_SP_PAR;
        } else if ((words[2] & 0xff80) != 0x0700) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = (words[1] >> 7) & 31;
        insn.extra = ((uint32_t)words[2] << 16) | ((words[1] >> 2) & 31);
        break;
    case PI32V2_ST_W_IMM:
    case PI32V2_OR_W_IMM:
    case PI32V2_XOR_W_IMM:
    case PI32V2_AND_W_IMM:
        insn.rs = words[1] >> 12;
        insn.imm = signed_field(first & 63, 6) * 4;
        insn.extra = modified_immediate(words[1] & 0xfff);
        if (insn.op == PI32V2_AND_W_IMM && (first & 0x40)) {
            insn.extra = ~insn.extra;
        }
        break;
    case PI32V2_ADD_W_IMM:
        insn.rs = words[1] >> 12;
        insn.imm = signed_field(first & 63, 6) * 4;
        insn.extra = signed_field(words[1] & 0xfff, 12);
        break;
    case PI32V2_LD_BU:
    case PI32V2_LD_BS:
    case PI32V2_LD_BU_POST:
    case PI32V2_LD_BS_POST:
    case PI32V2_LD_BU_PRE:
    case PI32V2_LD_BS_PRE:
    case PI32V2_ST_B:
    case PI32V2_ST_B_POST:
    case PI32V2_ST_B_PRE:
        if (encoding->length == 4) {
            insn.rd = words[1] >> 12;
            insn.rs = (words[1] >> 4) & 15;
            insn.imm = signed_field(((first & 1) << 8) |
                                    ((words[1] >> 4) & 0xf0) |
                                    (words[1] & 15), 9);
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        if (insn.op == PI32V2_LD_BU_POST || insn.op == PI32V2_ST_B_POST) {
            insn.imm = (first & 8) ? -1 : 1;
        } else {
            insn.imm = signed_field(low, 5);
        }
        break;
    case PI32V2_LD_HU_PRE_REG:
    case PI32V2_LD_HS_PRE_REG:
    case PI32V2_ST_H_PRE_REG:
        switch (words[1] & 15) {
        case 0:
            break;
        case 1:
            insn.op = PI32V2_ST_H_PRE_REG;
            break;
        case 2:
            insn.op = PI32V2_LD_HS_PRE_REG;
            break;
        default:
            insn.op = PI32V2_ILLEGAL;
            return insn;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_LD_HU_POST_REG:
    case PI32V2_LD_HS_POST_REG:
    case PI32V2_ST_H_HI_POST_REG:
    case PI32V2_ST_H_POST_REG:
        switch (words[1] & 15) {
        case 0:
            insn.op = PI32V2_LD_HU_POST_REG;
            break;
        case 1:
            break;
        case 2:
            insn.op = PI32V2_LD_HS_POST_REG;
            break;
        case 3:
            insn.op = PI32V2_ST_H_HI_POST_REG;
            break;
        default:
            insn.op = PI32V2_ILLEGAL;
            return insn;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_LD_BU_POST_REG:
        if (encoding->length == 2) {
            insn.rd = first & 7;
            insn.rs = (first >> 4) & 7;
            insn.extra = 8 + ((first >> 7) & 7);
            break;
        }
        if ((words[1] & 15) != 0) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_LD_BU_PRE_REG:
    case PI32V2_LD_BS_PRE_REG:
    case PI32V2_ST_B_PRE_REG:
        switch (words[1] & 15) {
        case 0:
            break;
        case 1:
            insn.op = PI32V2_ST_B_PRE_REG;
            break;
        case 2:
            insn.op = PI32V2_LD_BS_PRE_REG;
            break;
        default:
            insn.op = PI32V2_ILLEGAL;
            return insn;
        }
        insn.rd = words[1] >> 12;
        insn.rs = (words[1] >> 4) & 15;
        insn.extra = (words[1] >> 8) & 15;
        break;
    case PI32V2_LD_HU:
    case PI32V2_LD_HS:
    case PI32V2_ST_H:
    case PI32V2_LD_HU_PRE:
    case PI32V2_ST_H_PRE:
        if (encoding->length == 4) {
            if (words[1] & 1) {
                if (insn.op == PI32V2_LD_HU_PRE) {
                    insn.op = PI32V2_ST_H_PRE;
                } else {
                    insn.op = insn.op == PI32V2_LD_HS ? PI32V2_ST_H_HI : PI32V2_ST_H;
                }
            }
            insn.rd = words[1] >> 12;
            insn.rs = (words[1] >> 4) & 15;
            insn.imm = signed_field(((first & 3) << 7) |
                                    ((words[1] >> 5) & 0x78) |
                                    ((words[1] >> 1) & 7), 9) * 2;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.imm = signed_field(low, 5) * 2;
        break;
    case PI32V2_ST_D_POST:
    case PI32V2_LD_D:
        if (first == 0xec5c && (words[1] & 0x100f) == 2) {
            insn.op = PI32V2_LD_D_PRE_REG;
            insn.rd = (words[1] >> 12) & 14;
            insn.rs = (words[1] >> 4) & 15;
            insn.extra = (words[1] >> 8) & 15;
            break;
        }
        if (insn.op == PI32V2_ST_D_POST && (words[1] & 0x1003) != 1) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (words[1] & 2) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        if (insn.op != PI32V2_ST_D_POST) {
            insn.op = (words[1] & 1) ? PI32V2_ST_D : PI32V2_LD_D;
        }
        insn.rd = (words[1] >> 12) & 14;
        insn.rs = (words[1] >> 4) & 15;
        insn.imm = signed_field(((first & 7) << 6) |
                                ((words[1] >> 6) & 0x3c) |
                                ((words[1] >> 2) & 3), 9) * 4;
        /* The store with the base as the low source word is unverified. */
        if (insn.op == PI32V2_ST_D_POST && insn.rd == insn.rs) {
            insn.op = PI32V2_ILLEGAL;
        }
        break;
    case PI32V2_LD_W:
    case PI32V2_ST_W:
        if (encoding->length == 4) {
            static const PI32V2Opcode word_ops[] = {
                PI32V2_LD_W, PI32V2_ST_W, PI32V2_LD_W_PRE, PI32V2_ST_W_PRE,
            };

            insn.op = word_ops[words[1] & 3];
            insn.rd = words[1] >> 12;
            insn.rs = (words[1] >> 4) & 15;
            insn.imm = signed_field(((first & 7) << 6) |
                                    ((words[1] >> 6) & 0x3c) |
                                    ((words[1] >> 2) & 3), 9) * 4;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.imm = signed_field(low, 5) * 4;
        break;
    case PI32V2_ADD_RRI:
        insn.rd = first & 7;
        insn.rs = mid;
        insn.imm = low;
        break;
    case PI32V2_ADD_S14_ST_W_PAR:
    case PI32V2_ADD_S14_LD_SP_PAR:
    case PI32V2_ADD_S14_LD_W_POST_PAR:
    case PI32V2_ADD_S14_LD_PAR:
        if ((words[2] & 0xe0d0) == 0x2000) {
            insn.op = PI32V2_ADD_S14_LD_SP_PAR;
        } else if ((words[2] & 0xff80) == 0x0500) {
            insn.op = PI32V2_ADD_S14_LD_W_POST_PAR;
        } else if ((words[2] & 0xe088) == 0x6000 ||
                   (words[2] & 0xe088) == 0x4008 ||
                   (words[2] & 0xe088) == 0x6008 ||
                   (words[2] & 0xff80) == 0x0700) {
            insn.op = PI32V2_ADD_S14_LD_PAR;
        } else if ((words[2] & 0xff80) == 0x0780) {
            if (!independent_post_access(first & 15, words[1] >> 12,
                                         words[2])) {
                insn.op = PI32V2_ILLEGAL;
                break;
            }
        } else if ((words[2] & 0xe088) != 0x6080 &&
                   (words[2] & 0xe088) != 0x6088 &&
                   (words[2] & 0xe088) != 0x4088 &&
                   (words[2] & 0xe0d0) != 0x2080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = words[2];
        /* fall through */
    case PI32V2_ADD_S14_RRI:
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = signed_field(((first & 0x30) << 8) | (words[1] & 0xfff),
                                14);
        break;
    case PI32V2_XOR_RR:
    case PI32V2_AND_RR:
    case PI32V2_NOT_RR:
        insn.rd = first & 7;
        insn.rs = mid;
        break;
    case PI32V2_XOR_RR_ST_W_SP_PAR:
    case PI32V2_XOR_RR_LD_W_PAR:
        if ((words[1] & 0xe0d0) == 0x2080) {
            insn.op = PI32V2_XOR_RR_ST_W_SP_PAR;
        } else if ((words[1] & 0xe088) != 0x6000) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 7;
        insn.rs = mid;
        insn.extra = words[1];
        break;
    case PI32V2_XOR_IMM_ST_W_SP_PAR:
        if ((words[2] & 0xe088) == 0x4008 || (words[2] & 0xe0d0) == 0x2000 ||
            ((words[2] & 0xe088) == 0x6000 && (words[2] & 7) != (first & 15))) {
            insn.op = PI32V2_XOR_IMM_LD_PAR;
        } else if ((words[2] & 0xe0d0) != 0x2080) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = words[2];
        /* fall through */
    case PI32V2_XOR_IMM:
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = modified_immediate(words[1] & 0xfff);
        break;
    case PI32V2_RSUB_MODIMM_MEM_PAR: {
        unsigned suffix = words[2] & 0xe0d0;

        if (suffix != 0x2000 && suffix != 0x2080 &&
            (words[2] & 0xe088) != 0x6000) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = modified_immediate(words[1] & 0xfff);
        insn.extra = words[2];
        break;
    }
    case PI32V2_OR_IMM_ST_PAR:
    case PI32V2_ADD_MODIMM_ST_W_PAR:
    case PI32V2_MUL_IMM_ST_W_PAR:
        if (insn.op == PI32V2_OR_IMM_ST_PAR &&
            (words[2] & 0xe088) == 0x4008) {
            insn.op = PI32V2_OR_IMM_LD_BU_PAR;
        } else if (insn.op == PI32V2_OR_IMM_ST_PAR &&
                   ((words[2] & 0xe088) == 0x6000 ||
                    (words[2] & 0xe0d0) == 0x2000)) {
            insn.op = PI32V2_OR_IMM_LD_W_PAR;
        } else if (insn.op == PI32V2_MUL_IMM_ST_W_PAR &&
                   (words[2] & 0xe088) == 0x4008) {
            insn.op = PI32V2_MUL_IMM_LD_BU_PAR;
        } else if (insn.op == PI32V2_MUL_IMM_ST_W_PAR &&
                   (words[2] & 0xe088) == 0x6000) {
            insn.op = PI32V2_MUL_IMM_LD_W_PAR;
        } else if (insn.op == PI32V2_ADD_MODIMM_ST_W_PAR &&
                   (words[2] & 0xe088) == 0x6000) {
            insn.op = PI32V2_ADD_MODIMM_LD_W_PAR;
        } else if (insn.op == PI32V2_ADD_MODIMM_ST_W_PAR &&
                   (words[2] & 0xe088) == 0x4088) {
            insn.op = PI32V2_ADD_MODIMM_ST_B_PAR;
        } else if ((words[2] & 0xe088) != 0x6080 &&
                   (words[2] & 0xe0d0) != 0x2080 &&
                   !(insn.op == PI32V2_OR_IMM_ST_PAR &&
                     (words[2] & 0xe088) == 0x6088)) {
            insn.op = PI32V2_ILLEGAL;
            break;
        }
        insn.extra = words[2];
        /* fall through */
    case PI32V2_OR_IMM:
    case PI32V2_MUL_IMM:
    case PI32V2_ADD_MODIMM:
    case PI32V2_RSUB_MODIMM:
    case PI32V2_SUB_MODIMM:
        insn.rd = first & 15;
        insn.rs = words[1] >> 12;
        insn.imm = modified_immediate(words[1] & 0xfff);
        break;
    case PI32V2_STORE_MULTIPLE:
    case PI32V2_LOAD_MULTIPLE:
    case PI32V2_LOAD_MULTIPLE_PRE:
        insn.rs = first & 15;
        insn.extra = words[1];
        if (insn.op == PI32V2_LOAD_MULTIPLE && !insn.extra) {
            insn.op = PI32V2_ILLEGAL;
        }
        break;
    case PI32V2_LI_U32:
        if (encoding->length == 4) {
            insn.rd = words[1] >> 12;
            insn.imm = modified_immediate(words[1] & 0xfff);
            break;
        }
        if (encoding->length == 2) {
            insn.rd = first & 7;
            if ((first & 0xfff8) == 0x14c0) {
                insn.rd += 8;
            } else {
                insn.imm = (first & 0x40) ? ((first & 0x38) << 2) | low : low - 32;
            }
            break;
        }
        insn.rd = first & 15;
        /* fall through */
    case PI32V2_LI_SP:
    case PI32V2_LI_SSP:
    case PI32V2_LI_USP:
    case PI32V2_LI_RETI:
        insn.imm = words[1] | ((uint32_t)words[2] << 16);
        break;
    case PI32V2_CALL_L:
    case PI32V2_GOTO_L:
        insn.imm = signed_field(((uint32_t)(first & 0x3f) << 16) |
                                words[1], 22) * 2;
        break;
    case PI32V2_CALL_XL:
        if (words[1] & 1) {
            insn.op = PI32V2_ILLEGAL;
        } else {
            insn.imm = words[1] | ((uint32_t)words[2] << 16);
        }
        break;
    case PI32V2_BEQZ:
    case PI32V2_BNEZ:
        insn.rs = first & 7;
        /* fall through */
    case PI32V2_CALL_S:
        insn.imm = signed_field((mid << 5) | low, 8) * 2;
        break;
    case PI32V2_GOTO_S:
        insn.imm = signed_field(((first & 3) << 9) |
                                (((first >> 4) & 15) << 5) | low, 11) * 2;
        break;
    case PI32V2_RTS:
    case PI32V2_RTI:
    case PI32V2_IDLE:
    case PI32V2_CSYNC:
    case PI32V2_NOP:
    case PI32V2_SEVL:
    case PI32V2_SEVG:
    case PI32V2_LOCKCLR:
    case PI32V2_LOCKSET:
    case PI32V2_WFE:
    case PI32V2_PUSH_RETS_ONLY:
    case PI32V2_POP_PC_ONLY:
    case PI32V2_POP_RETS_ONLY:
    case PI32V2_CLI:
    case PI32V2_STI:
    case PI32V2_MOV_CNUM:
    case PI32V2_MOV_ICFG:
    case PI32V2_SET_ICFG:
    case PI32V2_SET_SP:
    case PI32V2_MOV_SP:
    case PI32V2_MOV_PSR:
    case PI32V2_ST_D:
    case PI32V2_LD_D_PRE_REG:
    case PI32V2_ST_H_SP:
    case PI32V2_ST_H_HI:
    case PI32V2_ST_H_HI_POST:
    case PI32V2_REP_ST_H_POST:
    case PI32V2_REP_ST_B_POST:
    case PI32V2_REP_COPY_POST_LONG_LOAD:
    case PI32V2_UEXTRA_LD_PAR:
    case PI32V2_MUL_IMM_LD_BU_PAR:
    case PI32V2_MUL_IMM_LD_W_PAR:
    case PI32V2_AND_RRR_LD_SP_PAR:
    case PI32V2_DIV_S_LD_SP_PAR:
    case PI32V2_DIV_U_LD_W_PAR:
    case PI32V2_DIV_U_LD_BU_PAR:
    case PI32V2_DIV_S_LD_BU_PAR:
    case PI32V2_DIV_S_MEM_W_PAR:
    case PI32V2_AND_IMM_LD_BU_PAR:
    case PI32V2_AND_IMM_LD_HU_PAR:
    case PI32V2_ADD_RR_LD_BU_PAR:
    case PI32V2_ADD_RRR_LD_BU_PAR:
    case PI32V2_ADD_RRR_LD_BU_POST_PAR:
    case PI32V2_ADD_RRR_ST_B_PAR:
    case PI32V2_ADD_RRR_ST_H_PAR:
    case PI32V2_SUB_RRR_ST_B_PAR:
    case PI32V2_SUB_RRR_LD_W_PAR:
    case PI32V2_SUB_RRR_ST_W_PAR:
    case PI32V2_IFF_UGE_RR:
    case PI32V2_IFF_ULE_RR:
    case PI32V2_IFF_EQ_RR:
    case PI32V2_IFF_UNE_RR:
    case PI32V2_IFF_GT_RR:
    case PI32V2_IFF_LT_RR:
    case PI32V2_ADD_RRR_ST_W_PAR:
    case PI32V2_AND_IMM_LD_W_PAR:
    case PI32V2_OR_IMM_LD_BU_PAR:
    case PI32V2_XOR_IMM_LD_PAR:
    case PI32V2_OR_IMM_LD_W_PAR:
    case PI32V2_ADD_MODIMM_LD_W_PAR:
    case PI32V2_ADD_MODIMM_ST_B_PAR:
    case PI32V2_OR_RR_LD_BU_PAR:
    case PI32V2_OR_RR_LD_HU_PAR:
    case PI32V2_SUB_RRR_LD_BU_PAR:
    case PI32V2_AND_RR_ST_W_PAR:
    case PI32V2_LD_W_PRE:
    case PI32V2_ST_W_PRE:
    case PI32V2_MOV_ST_B_PAR:
    case PI32V2_ZERO_ST_W_PAR:
    case PI32V2_ST_W_INDEX:
    case PI32V2_ST_B_INDEX:
    case PI32V2_ST_H_INDEX:
    case PI32V2_LD_HS_INDEX:
    case PI32V2_ST_H_HI_INDEX:
    case PI32V2_MOV_LD_PAR:
    case PI32V2_SHIFT_IMM_W_PAR:
    case PI32V2_LSR_IMM_LD_BU_PAR:
    case PI32V2_MUL_RRR_ST_B_PAR:
    case PI32V2_MUL_RR_LD_BU_PAR:
    case PI32V2_EXT_L_S_LD_HU_PAR:
    case PI32V2_SEXTRA_ST_W_SP_PAR:
    case PI32V2_ILLEGAL:
        break;
    }
    return insn;
}
