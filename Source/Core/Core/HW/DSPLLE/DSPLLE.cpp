// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPLLE/DSPLLE.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Common/CallGate.h"
#include "Common/ChunkFile.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Event.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/RFile.h"
#include "Common/Thread.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/DSP/DSPAccelerator.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"
#include "Core/HW/Memmap.h"

namespace DSP::LLE
{
DSPLLE::DSPLLE()
{
  is_lle = true;
  wii = false;
}

DSPLLE::~DSPLLE()
{
  m_dsp_core.Shutdown();
  DSP_StopSoundStream();
}

void DSPLLE::DoState(PointerWrap& p)
{
  bool is_hle = false;
  p.Do(is_hle);
  if (is_hle && p.IsReadMode())
  {
    Core::DisplayMessage("State is incompatible with current DSP engine. Aborting load state.");
    p.SetVerifyMode();
    return;
  }
  m_dsp_core.DoState(p);
  p.Do(m_cycle_count);
}

// Regular thread
void DSPLLE::DSPThread(void* data)
{
  DSPLLE* const dsp_lle = static_cast<DSPLLE*>(data);
  Common::SetCurrentThreadName("DSP thread");

  while (dsp_lle->m_is_running.IsSet())
  {
    const int cycles = retro_atomic_load_acquire_int(&dsp_lle->m_cycle_count);
    if (cycles > 0)
    {
      if (dsp_lle->m_dsp_core.IsJITCreated())
      {
        dsp_lle->m_dsp_core.RunCycles(cycles);
      }
      else
      {
        dspint_run_cycles_thread(dsp_lle->m_dsp_core.GetInterpreter(), cycles);
      }
      retro_atomic_store_release_int(&dsp_lle->m_cycle_count, 0);
      continue;
    }

    dsp_lle->m_ppc_event.Set();
    dsp_lle->m_dsp_event.Wait();
  }
}

static bool LoadDSPRom(u16* rom, const std::string& filename, u32 size_in_bytes)
{
  RFILE* const file = rfile_open(filename.c_str(), "rb");
  if (!file)
    return false;

  const u64 size = rfile_size(file);
  if (size != size_in_bytes)
  {
    ERROR_LOG(DSPLLE, "%s has a wrong size (%" PRIu64 ", expected %u)", filename.c_str(), size,
              size_in_bytes);
    rfile_close(file);
    return false;
  }

  // swapped from the mapping where the file has one, else in place
  const u8* map = filestream_get_mapped_ptr(file, nullptr);
  bool ok = true;
  if (map)
    std::memcpy(rom, map, size_in_bytes);
  else
    ok = rfile_read(file, rom, size_in_bytes);
  rfile_close(file);
  if (!ok)
    return false;
  for (u32 i = 0; i < size_in_bytes / 2; ++i)
    rom[i] = Common::swap16(rom[i]);

  return true;
}

static bool FillDSPInitOptions(DSPInitOptions* opts, u16* irom, u16* coef)
{
  std::string irom_file = File::GetUserPath(D_GCUSER_IDX) + DSP_IROM;
  std::string coef_file = File::GetUserPath(D_GCUSER_IDX) + DSP_COEF;

  if (!File::Exists(irom_file))
    irom_file = File::GetSysDirectory() + GC_SYS_DIR DIR_SEP DSP_IROM;
  if (!File::Exists(coef_file))
    coef_file = File::GetSysDirectory() + GC_SYS_DIR DIR_SEP DSP_COEF;

  if (!LoadDSPRom(irom, irom_file, DSP_IROM_BYTE_SIZE))
    return false;
  if (!LoadDSPRom(coef, coef_file, DSP_COEF_BYTE_SIZE))
    return false;
  opts->irom_contents = irom;
  opts->coef_contents = coef;

  opts->core_type = DSPInitOptions::CoreType::Interpreter;
#ifdef _M_X86_64
  if (Config::Get(Config::MAIN_DSP_JIT))
    opts->core_type = DSPInitOptions::CoreType::JIT64;
#endif

  if (Config::Get(Config::MAIN_DSP_CAPTURE_LOG))
    opts->capture_path = File::GetUserPath(D_DUMPDSP_IDX) + "dsp.pcap";

  return true;
}

bool DSPLLE::Initialize(bool is_wii, bool dsp_thread)
{
  m_request_disable_thread = false;

  // The ROM images only live until the DSP core has copied them into its own memory.
  u16* const rom_images =
      static_cast<u16*>(malloc(size_t(DSP_IROM_BYTE_SIZE) + size_t(DSP_COEF_BYTE_SIZE)));
  if (!rom_images)
    return false;

  DSPInitOptions opts;
  const bool initialized = FillDSPInitOptions(&opts, rom_images, rom_images + DSP_IROM_SIZE) &&
                           m_dsp_core.Initialize(opts);
  free(rom_images);
  if (!initialized)
    return false;

  // needs to be after DSPCore_Init for the dspjit ptr
  if (!m_dsp_core.IsJITCreated())
    dsp_thread = false;

  wii = is_wii;
  m_is_dsp_on_thread = dsp_thread;

  m_dsp_core.Reset();

  InitInstructionTable();

  if (dsp_thread)
  {
    m_is_running.Set(true);
    m_dsp_thread = sthread_create(DSPThread, this);
  }

  return true;
}

void DSPLLE::DSP_StopSoundStream()
{
  if (!m_is_dsp_on_thread)
    return;

  m_is_running.Clear();
  m_ppc_event.Set();
  m_dsp_event.Set();
  Common::JoinThread(m_dsp_thread);
}

void DSPLLE::Shutdown()
{
  m_dsp_core.Shutdown();
}

u16 DSPLLE::DSP_WriteControlRegister(u16 value)
{
  dspint_write_control_register(m_dsp_core.GetInterpreter(), value);

  if ((value & CR_EXTERNAL_INT) != 0)
  {
    if (m_is_dsp_on_thread)
    {
      // External interrupt pending: this is the zelda ucode.
      // Disable the DSP thread because there is no performance gain.
      m_request_disable_thread = true;

      m_dsp_core.SetExternalInterrupt(true);
    }
    else
    {
      m_dsp_core.CheckExternalInterrupt();
      m_dsp_core.CheckExceptions();
    }
  }

  return DSP_ReadControlRegister();
}

u16 DSPLLE::DSP_ReadControlRegister()
{
  return dspint_read_control_register(m_dsp_core.GetInterpreter());
}

u16 DSPLLE::DSP_ReadMailBoxHigh(bool cpu_mailbox)
{
  return m_dsp_core.ReadMailboxHigh(cpu_mailbox ? Mailbox::CPU : Mailbox::DSP);
}

u16 DSPLLE::DSP_ReadMailBoxLow(bool cpu_mailbox)
{
  return m_dsp_core.ReadMailboxLow(cpu_mailbox ? Mailbox::CPU : Mailbox::DSP);
}

void DSPLLE::DSP_WriteMailBoxHigh(bool cpu_mailbox, u16 value)
{
  if (cpu_mailbox)
  {
    if ((m_dsp_core.PeekMailbox(Mailbox::CPU) & 0x80000000) != 0)
    {
      // the DSP didn't read the previous value
      WARN_LOG(DSPLLE, "Mailbox isn't empty ... strange");
    }

    m_dsp_core.WriteMailboxHigh(Mailbox::CPU, value);
  }
  else
  {
    ERROR_LOG(DSPLLE, "CPU can't write to DSP mailbox");
  }
}

void DSPLLE::DSP_WriteMailBoxLow(bool cpu_mailbox, u16 value)
{
  if (cpu_mailbox)
  {
    m_dsp_core.WriteMailboxLow(Mailbox::CPU, value);
  }
  else
  {
    ERROR_LOG(DSPLLE, "CPU can't write to DSP mailbox");
  }
}

void DSPLLE::DSP_Update(int cycles)
{
  const int dsp_cycles = cycles / 6;

  if (dsp_cycles <= 0)
    return;

  if (m_is_dsp_on_thread)
  {
    if (m_request_disable_thread)
    {
      DSP_StopSoundStream();
      m_is_dsp_on_thread = false;
      m_request_disable_thread = false;
      Config::SetBaseOrCurrent(Config::MAIN_DSP_THREAD, false);
    }
  }

  // If we're not on a thread, run cycles here.
  if (!m_is_dsp_on_thread)
  {
    // ~1/6th as many cycles as the period PPC-side.
    m_dsp_core.RunCycles(dsp_cycles);
  }
  else
  {
    // Wait for DSP thread to complete its cycle. Note: this logic should be thought through.
    m_ppc_event.Wait();
    retro_atomic_fetch_add_int(&m_cycle_count, static_cast<int>(dsp_cycles));
    m_dsp_event.Set();
  }
}

u32 DSPLLE::DSP_UpdateRate()
{
  return 12600;  // TO BE TWEAKED
}
}  // namespace DSP::LLE
