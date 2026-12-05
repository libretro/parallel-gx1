// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/Assert.h"
#include "Core/PowerPC/Gekko.h"

namespace
{
// A table built at compile time, held in a plain array
template <typename T, int N>
struct OpTable
{
  T fn[N];
};

struct InterpreterOpTemplate
{
  u32 opcode;
  interp_instruction_t fn;
};
}  // namespace

constexpr InterpreterOpTemplate s_primary_table[] = {
    {4, interp_run_table4},    // RunTable4
    {19, interp_run_table19},  // RunTable19
    {31, interp_run_table31},  // RunTable31
    {59, interp_run_table59},  // RunTable59
    {63, interp_run_table63},  // RunTable63

    {16, interp_bcx},  // bcx
    {18, interp_bx},   // bx

    {3, interp_twi},  // twi
    {17, interp_sc},  // sc

    {7, interp_mulli},      // mulli
    {8, interp_subfic},     // subfic
    {10, interp_cmpli},     // cmpli
    {11, interp_cmpi},      // cmpi
    {12, interp_addic},     // addic
    {13, interp_addic_rc},  // addic_rc
    {14, interp_addi},      // addi
    {15, interp_addis},     // addis

    {20, interp_rlwimix},  // rlwimix
    {21, interp_rlwinmx},  // rlwinmx
    {23, interp_rlwnmx},   // rlwnmx

    {24, interp_ori},       // ori
    {25, interp_oris},      // oris
    {26, interp_xori},      // xori
    {27, interp_xoris},     // xoris
    {28, interp_andi_rc},   // andi_rc
    {29, interp_andis_rc},  // andis_rc

    {32, interp_lwz},   // lwz
    {33, interp_lwzu},  // lwzu
    {34, interp_lbz},   // lbz
    {35, interp_lbzu},  // lbzu
    {40, interp_lhz},   // lhz
    {41, interp_lhzu},  // lhzu

    {42, interp_lha},   // lha
    {43, interp_lhau},  // lhau

    {44, interp_sth},   // sth
    {45, interp_sthu},  // sthu
    {36, interp_stw},   // stw
    {37, interp_stwu},  // stwu
    {38, interp_stb},   // stb
    {39, interp_stbu},  // stbu

    {46, interp_lmw},   // lmw
    {47, interp_stmw},  // stmw

    {48, interp_lfs},   // lfs
    {49, interp_lfsu},  // lfsu
    {50, interp_lfd},   // lfd
    {51, interp_lfdu},  // lfdu

    {52, interp_stfs},   // stfs
    {53, interp_stfsu},  // stfsu
    {54, interp_stfd},   // stfd
    {55, interp_stfdu},  // stfdu

    {56, interp_psq_l},    // psq_l
    {57, interp_psq_lu},   // psq_lu
    {60, interp_psq_st},   // psq_st
    {61, interp_psq_stu},  // psq_stu

    // missing: 0, 1, 2, 5, 6, 9, 22, 30, 62, 58
};

constexpr InterpreterOpTemplate s_table4[] = {
    // SUBOP10
    {0, interp_ps_cmpu0},      // ps_cmpu0
    {32, interp_ps_cmpo0},     // ps_cmpo0
    {40, interp_ps_neg},       // ps_neg
    {136, interp_ps_nabs},     // ps_nabs
    {264, interp_ps_abs},      // ps_abs
    {64, interp_ps_cmpu1},     // ps_cmpu1
    {72, interp_ps_mr},        // ps_mr
    {96, interp_ps_cmpo1},     // ps_cmpo1
    {528, interp_ps_merge00},  // ps_merge00
    {560, interp_ps_merge01},  // ps_merge01
    {592, interp_ps_merge10},  // ps_merge10
    {624, interp_ps_merge11},  // ps_merge11

    {1014, interp_dcbz_l},  // dcbz_l
};

constexpr InterpreterOpTemplate s_table4_2[] = {
    {10, interp_ps_sum0},    // ps_sum0
    {11, interp_ps_sum1},    // ps_sum1
    {12, interp_ps_muls0},   // ps_muls0
    {13, interp_ps_muls1},   // ps_muls1
    {14, interp_ps_madds0},  // ps_madds0
    {15, interp_ps_madds1},  // ps_madds1
    {18, interp_ps_div},     // ps_div
    {20, interp_ps_sub},     // ps_sub
    {21, interp_ps_add},     // ps_add
    {23, interp_ps_sel},     // ps_sel
    {24, interp_ps_res},     // ps_res
    {25, interp_ps_mul},     // ps_mul
    {26, interp_ps_rsqrte},  // ps_rsqrte
    {28, interp_ps_msub},    // ps_msub
    {29, interp_ps_madd},    // ps_madd
    {30, interp_ps_nmsub},   // ps_nmsub
    {31, interp_ps_nmadd},   // ps_nmadd
};

constexpr InterpreterOpTemplate s_table4_3[] = {
    {6, interp_psq_lx},     // psq_lx
    {7, interp_psq_stx},    // psq_stx
    {38, interp_psq_lux},   // psq_lux
    {39, interp_psq_stux},  // psq_stux
};

constexpr InterpreterOpTemplate s_table19[] = {
    {528, interp_bcctrx},  // bcctrx
    {16, interp_bclrx},    // bclrx
    {257, interp_crand},   // crand
    {129, interp_crandc},  // crandc
    {289, interp_creqv},   // creqv
    {225, interp_crnand},  // crnand
    {33, interp_crnor},    // crnor
    {449, interp_cror},    // cror
    {417, interp_crorc},   // crorc
    {193, interp_crxor},   // crxor

    {150, interp_isync},  // isync
    {0, interp_mcrf},     // mcrf

    {50, interp_rfi},  // rfi
};

constexpr InterpreterOpTemplate s_table31[] = {
    {266, interp_addx},     // addx
    {778, interp_addx},     // addox
    {10, interp_addcx},     // addcx
    {522, interp_addcx},    // addcox
    {138, interp_addex},    // addex
    {650, interp_addex},    // addeox
    {234, interp_addmex},   // addmex
    {746, interp_addmex},   // addmeox
    {202, interp_addzex},   // addzex
    {714, interp_addzex},   // addzeox
    {491, interp_divwx},    // divwx
    {1003, interp_divwx},   // divwox
    {459, interp_divwux},   // divwux
    {971, interp_divwux},   // divwuox
    {75, interp_mulhwx},    // mulhwx
    {11, interp_mulhwux},   // mulhwux
    {235, interp_mullwx},   // mullwx
    {747, interp_mullwx},   // mullwox
    {104, interp_negx},     // negx
    {616, interp_negx},     // negox
    {40, interp_subfx},     // subfx
    {552, interp_subfx},    // subfox
    {8, interp_subfcx},     // subfcx
    {520, interp_subfcx},   // subfcox
    {136, interp_subfex},   // subfex
    {648, interp_subfex},   // subfeox
    {232, interp_subfmex},  // subfmex
    {744, interp_subfmex},  // subfmeox
    {200, interp_subfzex},  // subfzex
    {712, interp_subfzex},  // subfzeox

    {28, interp_andx},     // andx
    {60, interp_andcx},    // andcx
    {444, interp_orx},     // orx
    {124, interp_norx},    // norx
    {316, interp_xorx},    // xorx
    {412, interp_orcx},    // orcx
    {476, interp_nandx},   // nandx
    {284, interp_eqvx},    // eqvx
    {0, interp_cmp},       // cmp
    {32, interp_cmpl},     // cmpl
    {26, interp_cntlzwx},  // cntlzwx
    {922, interp_extshx},  // extshx
    {954, interp_extsbx},  // extsbx
    {536, interp_srwx},    // srwx
    {792, interp_srawx},   // srawx
    {824, interp_srawix},  // srawix
    {24, interp_slwx},     // slwx

    {54, interp_dcbst},    // dcbst
    {86, interp_dcbf},     // dcbf
    {246, interp_dcbtst},  // dcbtst
    {278, interp_dcbt},    // dcbt
    {470, interp_dcbi},    // dcbi
    {758, interp_dcba},    // dcba
    {1014, interp_dcbz},   // dcbz

    // load word
    {23, interp_lwzx},   // lwzx
    {55, interp_lwzux},  // lwzux

    // load halfword
    {279, interp_lhzx},   // lhzx
    {311, interp_lhzux},  // lhzux

    // load halfword signextend
    {343, interp_lhax},   // lhax
    {375, interp_lhaux},  // lhaux

    // load byte
    {87, interp_lbzx},    // lbzx
    {119, interp_lbzux},  // lbzux

    // load byte reverse
    {534, interp_lwbrx},  // lwbrx
    {790, interp_lhbrx},  // lhbrx

    // Conditional load/store (Wii SMP)
    {150, interp_stwcxd},  // stwcxd
    {20, interp_lwarx},    // lwarx

    // load string (Inst these)
    {533, interp_lswx},  // lswx
    {597, interp_lswi},  // lswi

    // store word
    {151, interp_stwx},   // stwx
    {183, interp_stwux},  // stwux

    // store halfword
    {407, interp_sthx},   // sthx
    {439, interp_sthux},  // sthux

    // store byte
    {215, interp_stbx},   // stbx
    {247, interp_stbux},  // stbux

    // store bytereverse
    {662, interp_stwbrx},  // stwbrx
    {918, interp_sthbrx},  // sthbrx

    {661, interp_stswx},  // stswx
    {725, interp_stswi},  // stswi

    // fp load/store
    {535, interp_lfsx},   // lfsx
    {567, interp_lfsux},  // lfsux
    {599, interp_lfdx},   // lfdx
    {631, interp_lfdux},  // lfdux

    {663, interp_stfsx},   // stfsx
    {695, interp_stfsux},  // stfsux
    {727, interp_stfdx},   // stfdx
    {759, interp_stfdux},  // stfdux
    {983, interp_stfiwx},  // stfiwx

    {19, interp_mfcr},     // mfcr
    {83, interp_mfmsr},    // mfmsr
    {144, interp_mtcrf},   // mtcrf
    {146, interp_mtmsr},   // mtmsr
    {210, interp_mtsr},    // mtsr
    {242, interp_mtsrin},  // mtsrin
    {339, interp_mfspr},   // mfspr
    {467, interp_mtspr},   // mtspr
    {371, interp_mftb},    // mftb
    {512, interp_mcrxr},   // mcrxr
    {595, interp_mfsr},    // mfsr
    {659, interp_mfsrin},  // mfsrin

    {4, interp_tw},      // tw
    {598, interp_sync},  // sync
    {982, interp_icbi},  // icbi

    // Unused instructions on GC
    {310, interp_eciwx},    // eciwx
    {438, interp_ecowx},    // ecowx
    {854, interp_eieio},    // eieio
    {306, interp_tlbie},    // tlbie
    {566, interp_tlbsync},  // tlbsync
};

constexpr InterpreterOpTemplate s_table59[] = {
    {18, interp_fdivsx},    // fdivsx // TODO
    {20, interp_fsubsx},    // fsubsx
    {21, interp_faddsx},    // faddsx
    {24, interp_fresx},     // fresx
    {25, interp_fmulsx},    // fmulsx
    {28, interp_fmsubsx},   // fmsubsx
    {29, interp_fmaddsx},   // fmaddsx
    {30, interp_fnmsubsx},  // fnmsubsx
    {31, interp_fnmaddsx},  // fnmaddsx
};

constexpr InterpreterOpTemplate s_table63[] = {
    {264, interp_fabsx},   // fabsx
    {32, interp_fcmpo},    // fcmpo
    {0, interp_fcmpu},     // fcmpu
    {14, interp_fctiwx},   // fctiwx
    {15, interp_fctiwzx},  // fctiwzx
    {72, interp_fmrx},     // fmrx
    {136, interp_fnabsx},  // fnabsx
    {40, interp_fnegx},    // fnegx
    {12, interp_frspx},    // frspx

    {64, interp_mcrfs},     // mcrfs
    {583, interp_mffsx},    // mffsx
    {70, interp_mtfsb0x},   // mtfsb0x
    {38, interp_mtfsb1x},   // mtfsb1x
    {134, interp_mtfsfix},  // mtfsfix
    {711, interp_mtfsfx},   // mtfsfx
};

constexpr InterpreterOpTemplate s_table63_2[] = {
    {18, interp_fdivx},     // fdivx
    {20, interp_fsubx},     // fsubx
    {21, interp_faddx},     // faddx
    {23, interp_fselx},     // fselx
    {25, interp_fmulx},     // fmulx
    {26, interp_frsqrtex},  // frsqrtex
    {28, interp_fmsubx},    // fmsubx
    {29, interp_fmaddx},    // fmaddx
    {30, interp_fnmsubx},   // fnmsubx
    {31, interp_fnmaddx},   // fnmaddx
};

constexpr OpTable<interp_instruction_t, 64> s_interpreter_op_table = []() consteval {
  OpTable<interp_instruction_t, 64> table{};
  for (auto& entry : table.fn)
    entry = interp_unknown_instruction;
  for (auto& tpl : s_primary_table)
  {
    ASSERT(table.fn[tpl.opcode] == interp_unknown_instruction);
    table.fn[tpl.opcode] = tpl.fn;
  };
  return table;
}();
constexpr OpTable<interp_instruction_t, 1024> s_interpreter_op_table4 = []() consteval {
  OpTable<interp_instruction_t, 1024> table{};
  for (auto& entry : table.fn)
    entry = interp_unknown_instruction;

  for (u32 i = 0; i < 32; i++)
  {
    const u32 fill = i << 5;
    for (const auto& tpl : s_table4_2)
    {
      const u32 op = fill + tpl.opcode;
      ASSERT(table.fn[op] == interp_unknown_instruction);
      table.fn[op] = tpl.fn;
    }
  }

  for (u32 i = 0; i < 16; i++)
  {
    const u32 fill = i << 6;
    for (const auto& tpl : s_table4_3)
    {
      const u32 op = fill + tpl.opcode;
      ASSERT(table.fn[op] == interp_unknown_instruction);
      table.fn[op] = tpl.fn;
    }
  }

  for (const auto& tpl : s_table4)
  {
    const u32 op = tpl.opcode;
    ASSERT(table.fn[op] == interp_unknown_instruction);
    table.fn[op] = tpl.fn;
  }

  return table;
}();
constexpr OpTable<interp_instruction_t, 1024> s_interpreter_op_table19 = []() consteval {
  OpTable<interp_instruction_t, 1024> table{};
  for (auto& entry : table.fn)
    entry = interp_unknown_instruction;
  for (auto& tpl : s_table19)
  {
    ASSERT(table.fn[tpl.opcode] == interp_unknown_instruction);
    table.fn[tpl.opcode] = tpl.fn;
  };
  return table;
}();
constexpr OpTable<interp_instruction_t, 1024> s_interpreter_op_table31 = []() consteval {
  OpTable<interp_instruction_t, 1024> table{};
  for (auto& entry : table.fn)
    entry = interp_unknown_instruction;
  for (auto& tpl : s_table31)
  {
    ASSERT(table.fn[tpl.opcode] == interp_unknown_instruction);
    table.fn[tpl.opcode] = tpl.fn;
  };
  return table;
}();
constexpr OpTable<interp_instruction_t, 32> s_interpreter_op_table59 = []() consteval {
  OpTable<interp_instruction_t, 32> table{};
  for (auto& entry : table.fn)
    entry = interp_unknown_instruction;
  for (auto& tpl : s_table59)
  {
    ASSERT(table.fn[tpl.opcode] == interp_unknown_instruction);
    table.fn[tpl.opcode] = tpl.fn;
  };
  return table;
}();
constexpr OpTable<interp_instruction_t, 1024> s_interpreter_op_table63 = []() consteval {
  OpTable<interp_instruction_t, 1024> table{};
  for (auto& entry : table.fn)
    entry = interp_unknown_instruction;
  for (auto& tpl : s_table63)
  {
    ASSERT(table.fn[tpl.opcode] == interp_unknown_instruction);
    table.fn[tpl.opcode] = tpl.fn;
  };

  for (u32 i = 0; i < 32; i++)
  {
    const u32 fill = i << 5;
    for (const auto& tpl : s_table63_2)
    {
      const u32 op = fill + tpl.opcode;
      ASSERT(table.fn[op] == interp_unknown_instruction);
      table.fn[op] = tpl.fn;
    }
  }

  return table;
}();

interp_instruction_t interp_get_op(UGeckoInstruction inst)
{
  // Check for the appropriate subtable ahead of time.
  // (This is used by the cached interpreter and JIT, and called once per instruction, so spending a
  // bit of extra time to optimise is worthwhile)
  interp_instruction_t result = s_interpreter_op_table.fn[inst.OPCD];
  if (result == interp_run_table4)
    return s_interpreter_op_table4.fn[inst.SUBOP10];
  else if (result == interp_run_table19)
    return s_interpreter_op_table19.fn[inst.SUBOP10];
  else if (result == interp_run_table31)
    return s_interpreter_op_table31.fn[inst.SUBOP10];
  else if (result == interp_run_table59)
    return s_interpreter_op_table59.fn[inst.SUBOP5];
  else if (result == interp_run_table63)
    return s_interpreter_op_table63.fn[inst.SUBOP10];
  else
    return result;
}

void interp_run_op(interpreter_t* interpreter, UGeckoInstruction inst)
{
  // Will handle subtables using RunTable4 etc.
  s_interpreter_op_table.fn[inst.OPCD](interpreter, inst);
}

void interp_run_table4(interpreter_t* interpreter, UGeckoInstruction inst)
{
  s_interpreter_op_table4.fn[inst.SUBOP10](interpreter, inst);
}
void interp_run_table19(interpreter_t* interpreter, UGeckoInstruction inst)
{
  s_interpreter_op_table19.fn[inst.SUBOP10](interpreter, inst);
}
void interp_run_table31(interpreter_t* interpreter, UGeckoInstruction inst)
{
  s_interpreter_op_table31.fn[inst.SUBOP10](interpreter, inst);
}
void interp_run_table59(interpreter_t* interpreter, UGeckoInstruction inst)
{
  s_interpreter_op_table59.fn[inst.SUBOP5](interpreter, inst);
}
void interp_run_table63(interpreter_t* interpreter, UGeckoInstruction inst)
{
  s_interpreter_op_table63.fn[inst.SUBOP10](interpreter, inst);
}
