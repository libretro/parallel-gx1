// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/HW.h"

#include "Common/ChunkFile.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/MemoryInterface.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/IOS.h"
#include "Core/State.h"
#include "Core/System.h"

namespace HW
{
void Init(Core::System& system, const sram_t* override_sram)
{
  ct_init(&system.GetCoreTiming());
  st_pre_init(&system.GetSystemTimers());


  // Init the whole Hardware
  ai_init(&system.GetAudioInterface());
  vi_init(&system.GetVideoInterface());
  si_init(&system.GetSerialInterface());
  pi_init(&system.GetProcessorInterface());
  // Needs to be initialized before Memory
  exi_init(&system.GetExpansionInterface(), override_sram);
  hsp_init(&system.GetHSP());
  mem_init(&system.GetMemory());
  mi_init(&system.GetMemoryInterface());
  dspi_init(&system.GetDSP(), Config::Get(Config::MAIN_DSP_HLE));
  dvdi_init(&system.GetDVDInterface());
  gp_fifo_init(&system.GetGPFifo());
  cpu_init(&system.GetCPU(), Config::Get(Config::MAIN_CPU_CORE));
  st_init(&system.GetSystemTimers());

  if (system.IsWii())
  {
    wii_ipc_init(&system.GetWiiIPC());
    IOS::HLE::Init(system);  // Depends on Memory
  }

  mem_init_mmio(&system.GetMemory(), system);
}

void Shutdown(Core::System& system)
{
  // IOS should always be shut down regardless of IsWii because it can be running in GC mode (MIOS).
  IOS::HLE::Shutdown(system);  // Depends on Memory

  st_shutdown(&system.GetSystemTimers());
  cpu_shutdown(&system.GetCPU());
  dvdi_shutdown(&system.GetDVDInterface());
  dspi_shutdown(&system.GetDSP());
  mi_init(&system.GetMemoryInterface());
  mem_shutdown(&system.GetMemory());
  hsp_shutdown(&system.GetHSP());
  exi_shutdown(&system.GetExpansionInterface());
  si_shutdown(&system.GetSerialInterface());

  ct_shutdown(&system.GetCoreTiming());
}

void DoState(Core::System& system, PointerWrap& p)
{
  mem_do_state(&system.GetMemory(), p);
  p.DoMarker("Memory");
  mi_do_state(&system.GetMemoryInterface(), p);
  p.DoMarker("MemoryInterface");
  vi_do_state(&system.GetVideoInterface(), p);
  p.DoMarker("VideoInterface");
  si_do_state(&system.GetSerialInterface(), p);
  p.DoMarker("SerialInterface");
  pi_do_state(&system.GetProcessorInterface(), p);
  p.DoMarker("ProcessorInterface");
  dspi_do_state(&system.GetDSP(), p);
  p.DoMarker("DSP");
  dvdi_do_state(&system.GetDVDInterface(), p);
  p.DoMarker("DVDInterface");
  gp_fifo_do_state(&system.GetGPFifo(), p);
  p.DoMarker("GPFifo");
  exi_do_state(&system.GetExpansionInterface(), p);
  p.DoMarker("ExpansionInterface");
  ai_do_state(&system.GetAudioInterface(), p);
  p.DoMarker("AudioInterface");
  hsp_do_state(&system.GetHSP(), p);
  p.DoMarker("HSP");

  if (system.IsWii())
  {
    wii_ipc_do_state(&system.GetWiiIPC(), p);
    p.DoMarker("IOS");
    system.GetIOS()->DoState(p);
    p.DoMarker("IOS::HLE");
  }

  p.DoMarker("WIIHW");
}
}  // namespace HW
