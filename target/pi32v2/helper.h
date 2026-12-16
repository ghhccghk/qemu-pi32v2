/* SPDX-License-Identifier: GPL-2.0-or-later */
DEF_HELPER_2(pi32v2_unsupported, noreturn, env, i32)
DEF_HELPER_3(pi32v2_skip_units, i32, env, i32, i32)
DEF_HELPER_1(pi32v2_rti, void, env)
DEF_HELPER_1(pi32v2_lockset, void, env)
DEF_HELPER_1(pi32v2_lockclr, void, env)
DEF_HELPER_1(pi32v2_idle, void, env)
DEF_HELPER_FLAGS_3(pi32v2_fp32, TCG_CALL_NO_SIDE_EFFECTS, i32, i32, i32, i32)
DEF_HELPER_FLAGS_3(pi32v2_fp32_branch, TCG_CALL_NO_SIDE_EFFECTS,
                   i32, i32, i32, i32)
