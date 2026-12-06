// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"

// The update SR analysis is not perfect: it does not properly handle modified SR values if SR is
// only read within a function call, and it's possible that a previous instruction sets SR (e.g. the
// logical zero bit, or the sticky overflow bit) but is marked as not changing SR as a later
// instruction sets it.  When this flag is set, we always treat instructions as updating SR, and
// disable the analysis for if SR needs to be set.
#define DISABLE_UPDATE_SR_ANALYSIS

namespace DSP
{
struct SDSP;

/* The flags of an address */
enum
{
  DSP_CODE_NONE = 0,
  DSP_CODE_START_OF_INST = 1,
  DSP_CODE_IDLE_SKIP = 2,
  DSP_CODE_LOOP_START = 4,
  DSP_CODE_LOOP_END = 8,
  DSP_CODE_UPDATE_SR = 16,
  DSP_CODE_CHECK_EXC = 32
};

/* What the analysis found of every address of the DSP's code: loop endpoints, so that loops need
 * not be checked for every cycle, idle skips, and the like. */
typedef struct dsp_analyzer
{
  u8 code_flags[65536];
} dsp_analyzer_t;

/* To be called every time IRAM changes - which is basically every time that a new ucode gets
 * uploaded, and never else. At that point, we can do as much static analysis as we want - but we
 * should always throw all old analysis away. Luckily the entire address space is only 64K code
 * words and the actual code space 8K instructions in total, so we can do some pretty expensive
 * analysis if necessary. */
void dsp_analyzer_analyze(dsp_analyzer_t* analyzer, const SDSP* dsp);

/* Whether or not the given address indicates the start of an instruction. */
static inline bool dsp_analyzer_is_start_of_instruction(const dsp_analyzer_t* analyzer, u16 address)
{
  return (analyzer->code_flags[address] & DSP_CODE_START_OF_INST) != 0;
}

/* Whether or not the address indicates an idle skip location. */
static inline bool dsp_analyzer_is_idle_skip(const dsp_analyzer_t* analyzer, u16 address)
{
  return (analyzer->code_flags[address] & DSP_CODE_IDLE_SKIP) != 0;
}

/* Whether or not the address indicates the start of a loop. */
static inline bool dsp_analyzer_is_loop_start(const dsp_analyzer_t* analyzer, u16 address)
{
  return (analyzer->code_flags[address] & DSP_CODE_LOOP_START) != 0;
}

/* Whether or not the address indicates the end of a loop. */
static inline bool dsp_analyzer_is_loop_end(const dsp_analyzer_t* analyzer, u16 address)
{
  return (analyzer->code_flags[address] & DSP_CODE_LOOP_END) != 0;
}

/* Whether or not the address describes an instruction that requires updating the SR register. */
static inline bool dsp_analyzer_is_update_sr(const dsp_analyzer_t* analyzer, u16 address)
{
#ifdef DISABLE_UPDATE_SR_ANALYSIS
  (void)analyzer;
  (void)address;
  return true;
#else
  return (analyzer->code_flags[address] & DSP_CODE_UPDATE_SR) != 0;
#endif
}

/* Whether or not the address describes instructions that potentially raise exceptions. */
static inline bool dsp_analyzer_is_check_exceptions(const dsp_analyzer_t* analyzer, u16 address)
{
  return (analyzer->code_flags[address] & DSP_CODE_CHECK_EXC) != 0;
}
}  // namespace DSP
