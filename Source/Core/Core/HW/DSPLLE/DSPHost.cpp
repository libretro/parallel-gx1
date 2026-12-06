// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPHost.h"

#include "Common/CommonTypes.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPCodeUtil.h"
#include "Core/DSP/DSPCore.h"
#include "Core/HW/DSP.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

// The user of the DSPCore library must supply a few functions so that the
// emulation core can access the environment it runs in. If the emulation
// core isn't used, for example in an asm/disasm tool, then most of these
// can be stubbed out.

namespace DSP::Host
{
void DMAToDSP(u16* dst, u32 addr, u32 size)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  mem_copy_from_emu_swapped16(&memory, dst, addr, size);
}

void DMAFromDSP(const u16* src, u32 addr, u32 size)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  mem_copy_to_emu_swapped16(&memory, addr, src, size);
}

bool OnThread()
{
  return Config::Get(Config::MAIN_DSP_THREAD);
}

void InterruptRequest()
{
  // Fire an interrupt on the PPC ASAP.
  dspi_generate_interrupt_from_emu(&Core::System::GetInstance().GetDSP(), DSP::INT_DSP, 0);
}

void CodeLoaded(DSPCore& dsp, u32 addr, size_t size)
{
  auto& system = Core::System::GetInstance();
  auto& memory = system.GetMemory();
  const u8* const code = mem_get_pointer_for_range(&memory, addr, size);
  // code that is not in emulated memory is not hashed: the last code's hash stays
  if (!code)
  {
    ERROR_LOG(DSPLLE, "DSP code at %#010x is not in emulated memory", addr);
    return;
  }
  CodeLoaded(dsp, code, size);
}

void CodeLoaded(DSPCore& dsp, const u8* ptr, size_t size)
{
  auto& state = dsp.DSPState();
  const u32 iram_crc = common_hash_ector(ptr, size);
  state.SetIRAMCRC(iram_crc);

  if (Config::Get(Config::MAIN_DUMP_UCODE))
  {
    DSP::DumpDSPCode(ptr, size, iram_crc);
  }

  NOTICE_LOG(DSPLLE, "g_dsp.iram_crc: %08x", iram_crc);

  dsp.ClearIRAM();
  dsp_analyzer_analyze(state.GetAnalyzer(), &state);
}
}  // namespace DSP::Host
