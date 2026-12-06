// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPAnalyzer.h"

#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#include "Common/Logging/Log.h"

#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPTables.h"

namespace DSP
{
// Good candidates for idle skipping is mail wait loops. If we're time slicing
// between the main CPU and the DSP, if the DSP runs into one of these, it might
// as well give up its time slice immediately, after executing once.

// Max signature length is 6. A 0 in a signature is ignored.
#define NUM_IDLE_SIGS 8
#define MAX_IDLE_SIG_SIZE 6

// 0xFFFF means ignore.
static const u16 idle_skip_sigs[NUM_IDLE_SIGS][MAX_IDLE_SIG_SIZE + 1] = {
    // From AX:
    {0x26fc,          // LRS   $30, @DMBH
     0x02c0, 0x8000,  // ANDCF $30, #0x8000
     0x029d, 0xFFFF,  // JLZ 0x027a
     0, 0},           // RET
    {0x27fc,          // LRS   $31, @DMBH
     0x03c0, 0x8000,  // ANDCF $31, #0x8000
     0x029d, 0xFFFF,  // JLZ 0x027a
     0, 0},           // RET
    {0x26fe,          // LRS   $30, @CMBH
     0x02c0, 0x8000,  // ANDCF $30, #0x8000
     0x029c, 0xFFFF,  // JLNZ 0x0280
     0, 0},           // RET
    {0x27fe,          // LRS   $31, @CMBH
     0x03c0, 0x8000,  // ANDCF $31, #0x8000
     0x029c, 0xFFFF,  // JLNZ 0x0280
     0, 0},           // RET
    {0x26fc,          // LRS  $AC0.M, @DMBH
     0x02a0, 0x8000,  // ANDF $AC0.M, #0x8000
     0x029c, 0xFFFF,  // JLNZ 0x????
     0, 0},
    {0x27fc,          // LRS  $AC1.M, @DMBH
     0x03a0, 0x8000,  // ANDF $AC1.M, #0x8000
     0x029c, 0xFFFF,  // JLNZ 0x????
     0, 0},
    // From Zelda:
    {0x00de, 0xFFFE,  // LR    $AC0.M, @CMBH
     0x02c0, 0x8000,  // ANDCF $AC0.M, #0x8000
     0x029c, 0xFFFF,  // JLNZ 0x05cf
     0},
    // From Zelda - experimental
    {0x00da, 0x0352,  // LR     $AX0.H, @0x0352
     0x8600,          // TSTAXH $AX0.H
     0x0295, 0xFFFF,  // JZ    0x????
     0, 0},
};

/* Finds addresses in the range [start_addr, end_addr) that are the start of an instruction. During
 * this process other attributes may be detected as well for relevant instructions (loop start/end,
 * etc). */
static void dsp_analyzer_find_instruction_starts(dsp_analyzer_t* analyzer, const SDSP* dsp,
                                                 u16 start_addr, u16 end_addr)
{
  u16 addr;
  // This may not be 100% accurate in case of jump tables!
  // It could get desynced, which would be bad. We'll see if that's an issue.
#ifndef DISABLE_UPDATE_SR_ANALYSIS
  u16 last_arithmetic = 0;
#endif
  for (addr = start_addr; addr < end_addr;)
  {
    const UDSPInstruction inst = dsp->ReadIMEM(addr);
    const DSPOPCTemplate* opcode = GetOpTemplate(inst);
    if (!opcode)
    {
      addr++;
      continue;
    }
    analyzer->code_flags[addr] |= DSP_CODE_START_OF_INST;
    // Look for loops.
    if ((inst & 0xffe0) == 0x0060 || (inst & 0xff00) == 0x1100)
    {
      // BLOOP, BLOOPI
      const u16 loop_end = dsp->ReadIMEM(addr + 1);
      analyzer->code_flags[addr] |= DSP_CODE_LOOP_START;
      analyzer->code_flags[loop_end] |= DSP_CODE_LOOP_END;
    }
    else if ((inst & 0xffe0) == 0x0040 || (inst & 0xff00) == 0x1000)
    {
      // LOOP, LOOPI
      analyzer->code_flags[addr] |= DSP_CODE_LOOP_START;
      analyzer->code_flags[(u16)(addr + 1u)] |= DSP_CODE_LOOP_END;
    }

#ifndef DISABLE_UPDATE_SR_ANALYSIS
    // Mark the last arithmetic/multiplier instruction before a branch.
    // We must update the SR reg at these instructions
    if (opcode->updates_sr)
    {
      last_arithmetic = addr;
    }

    if (opcode->branch && !opcode->uncond_branch)
    {
      analyzer->code_flags[last_arithmetic] |= DSP_CODE_UPDATE_SR;
    }
#endif

    // If an instruction potentially raises exceptions, mark the following
    // instruction as needing to check for exceptions
    if (opcode->opcode == 0x00c0 || opcode->opcode == 0x00e0 || opcode->opcode == 0x1600 ||
        opcode->opcode == 0x1800 || opcode->opcode == 0x1880 || opcode->opcode == 0x1900 ||
        opcode->opcode == 0x1980 || opcode->opcode == 0x1a00 || opcode->opcode == 0x1a80 ||
        opcode->opcode == 0x1b00 || opcode->opcode == 0x1b80 || opcode->opcode == 0x2000 ||
        opcode->opcode == 0x2800 || opcode->opcode == 0x2c00 || opcode->extended)
    {
      analyzer->code_flags[(u16)(addr + opcode->size)] |= DSP_CODE_CHECK_EXC;
    }

    addr += opcode->size;
  }
}

/* Finds locations within the range [start_addr, end_addr) that may contain idle skips. */
static void dsp_analyzer_find_idle_skips(dsp_analyzer_t* analyzer, const SDSP* dsp, u16 start_addr,
                                         u16 end_addr)
{
  size_t s;
  for (s = 0; s < NUM_IDLE_SIGS; s++)
  {
    u16 addr;
    for (addr = start_addr; addr < end_addr; addr++)
    {
      bool found = false;
      size_t i;
      for (i = 0; i < MAX_IDLE_SIG_SIZE + 1; i++)
      {
        if (idle_skip_sigs[s][i] == 0)
          found = true;
        if (idle_skip_sigs[s][i] == 0xFFFF)
          continue;
        if (idle_skip_sigs[s][i] != dsp->ReadIMEM((u16)(addr + i)))
          break;
      }
      if (found)
      {
        INFO_LOG(DSPLLE, "Idle skip location found at %02x (sigNum:%" PRIu64 ")", (unsigned)addr,
                 (u64)(s + 1));
        analyzer->code_flags[addr] |= DSP_CODE_IDLE_SKIP;
      }
    }
  }
}

/* Analyzes a region of DSP memory. Note: start is inclusive, end is exclusive. */
static void dsp_analyzer_analyze_range(dsp_analyzer_t* analyzer, const SDSP* dsp, u16 start_addr,
                                       u16 end_addr)
{
  /* First we run an extremely simplified version of a disassembler to find where all instructions
   * start. */
  dsp_analyzer_find_instruction_starts(analyzer, dsp, start_addr, end_addr);

  /* Next, we'll scan for potential idle skips. */
  dsp_analyzer_find_idle_skips(analyzer, dsp, start_addr, end_addr);

  INFO_LOG(DSPLLE, "Finished analysis.");
}

void dsp_analyzer_analyze(dsp_analyzer_t* analyzer, const SDSP* dsp)
{
  /* all old analysis thrown away */
  memset(analyzer->code_flags, 0, sizeof(analyzer->code_flags));
  dsp_analyzer_analyze_range(analyzer, dsp, 0x0000, 0x1000); /* IRAM */
  dsp_analyzer_analyze_range(analyzer, dsp, 0x8000, 0x9000); /* IROM */
}
}  // namespace DSP
