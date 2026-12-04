// Copyright 2020 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"

typedef struct geometry_shader_manager geometry_shader_manager_t;
class Interpreter;
class JitInterface;
typedef struct pixel_shader_manager pixel_shader_manager_t;
struct Sram;
typedef struct vertex_shader_manager vertex_shader_manager_t;
struct VideoEvents;
typedef struct xf_state xf_state_t;

namespace AudioInterface
{
class AudioInterfaceManager;
}
namespace CPU
{
class CPUManager;
}
typedef struct command_processor command_processor_t;
namespace CoreTiming
{
class CoreTimingManager;
}
namespace DSP
{
class DSPManager;
}
namespace DVD
{
class DVDInterface;
class DVDThread;
}  // namespace DVD
namespace ExpansionInterface
{
class ExpansionInterfaceManager;
}
typedef struct fifo_manager fifo_manager_t;
class FifoPlayer;
typedef struct gp_fifo gp_fifo_t;
namespace IOS::HLE
{
class EmulationKernel;
class USBScanner;
}  // namespace IOS::HLE
namespace HSP
{
class HSPManager;
}
namespace IOS
{
class WiiIPC;
}
namespace IOS::HLE::USB
{
class SkylanderPortal;
class InfinityBase;
}  // namespace IOS::HLE::USB
namespace Memory
{
class MemoryManager;
}
namespace MemoryInterface
{
class MemoryInterfaceManager;
}
typedef struct pixel_engine pixel_engine_t;
namespace PowerPC
{
class MMU;
class PowerPCManager;
struct PowerPCState;
}  // namespace PowerPC
class PPCSymbolDB;
typedef struct processor_interface processor_interface_t;
namespace SerialInterface
{
class SerialInterfaceManager;
}
namespace SystemTimers
{
class SystemTimersManager;
}
namespace VideoCommon
{
class CustomResourceManager;
}  // namespace VideoCommon
namespace VideoInterface
{
class VideoInterfaceManager;
}

namespace Core
{
// Central class that encapsulates the running system.
class System
{
public:
  ~System();

  System(const System&) = delete;
  System& operator=(const System&) = delete;

  System(System&&) = delete;
  System& operator=(System&&) = delete;

  // Intermediate instance accessor until global state is eliminated.
  static System& GetInstance()
  {
    static System instance;
    return instance;
  }

  void Initialize();

  bool IsDualCoreMode() const { return m_separate_cpu_and_gpu_threads; }
  bool IsMMUMode() const { return m_mmu_enabled; }
  bool IsPauseOnPanicMode() const { return m_pause_on_panic_enabled; }
  bool IsMIOS() const { return m_is_mios; }
  bool IsTriforce() const { return m_is_triforce; }
  bool IsWii() const { return m_is_wii; }
  u32 GetSimulatedMemorySize() const { return m_simulated_memory_size; }

  void SetIsMIOS(bool is_mios) { m_is_mios = is_mios; }
  void SetIsTriforce(bool is_triforce) { m_is_triforce = is_triforce; }
  void SetIsWii(bool is_wii) { m_is_wii = is_wii; }

  IOS::HLE::EmulationKernel* GetIOS() const;
  // takes the kernel, nullptr for none; the one it replaces is deleted
  void SetIOS(IOS::HLE::EmulationKernel* ios);

  AudioInterface::AudioInterfaceManager& GetAudioInterface() const;
  CPU::CPUManager& GetCPU() const;
  CoreTiming::CoreTimingManager& GetCoreTiming() const;
  command_processor_t& GetCommandProcessor() const;
  DSP::DSPManager& GetDSP() const;
  DVD::DVDInterface& GetDVDInterface() const;
  DVD::DVDThread& GetDVDThread() const;
  ExpansionInterface::ExpansionInterfaceManager& GetExpansionInterface() const;
  fifo_manager_t& GetFifo() const;
  FifoPlayer& GetFifoPlayer() const;
  geometry_shader_manager_t& GetGeometryShaderManager() const;
  gp_fifo_t& GetGPFifo() const;
  HSP::HSPManager& GetHSP() const;
  Interpreter& GetInterpreter() const;
  JitInterface& GetJitInterface() const;
  IOS::HLE::USB::SkylanderPortal& GetSkylanderPortal() const;
  IOS::HLE::USB::InfinityBase& GetInfinityBase() const;
  IOS::WiiIPC& GetWiiIPC() const;
  Memory::MemoryManager& GetMemory() const;
  MemoryInterface::MemoryInterfaceManager& GetMemoryInterface() const;
  PowerPC::MMU& GetMMU() const;
  pixel_engine_t& GetPixelEngine() const;
  pixel_shader_manager_t& GetPixelShaderManager() const;
  PowerPC::PowerPCManager& GetPowerPC() const;
  PowerPC::PowerPCState& GetPPCState() const;
  PPCSymbolDB& GetPPCSymbolDB() const;
  processor_interface_t& GetProcessorInterface() const;
  SerialInterface::SerialInterfaceManager& GetSerialInterface() const;
  Sram& GetSRAM() const;
  SystemTimers::SystemTimersManager& GetSystemTimers() const;
  IOS::HLE::USBScanner& GetUSBScanner() const;
#if defined(__LIBUSB__)
  void ShutdownUSBScanner();
#endif
  vertex_shader_manager_t& GetVertexShaderManager() const;
  xf_state_t& GetXFState() const;
  VideoInterface::VideoInterfaceManager& GetVideoInterface() const;
  VideoCommon::CustomResourceManager& GetCustomResourceManager() const;
  VideoEvents& GetVideoEvents() const;

private:
  System();

  struct Impl;
  Impl* const m_impl;

  bool m_separate_cpu_and_gpu_threads = false;
  bool m_mmu_enabled = false;
  bool m_pause_on_panic_enabled = false;
  bool m_is_mios = false;
  bool m_is_triforce = false;
  bool m_is_wii = false;
  u32 m_simulated_memory_size{0};
};
}  // namespace Core
