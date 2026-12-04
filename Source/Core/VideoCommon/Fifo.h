// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <retro_atomic.h>

#include "VideoCommon/GpuLoop.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/Event.h"
#include "Common/Flag.h"

class PointerWrap;

namespace Core
{
class System;
}
namespace CoreTiming
{
struct EventType;
}

namespace Fifo
{
// Used for diagnostics.
enum class SyncGPUReason
{
  Other,
  Wraparound,
  EFBPoke,
  PerfQuery,
  BBox,
  Swap,
  AuxSpace,
};

class FifoManager final
{
public:
  explicit FifoManager(Core::System& system);
  FifoManager(const FifoManager& other) = delete;
  FifoManager(FifoManager&& other) = delete;
  FifoManager& operator=(const FifoManager& other) = delete;
  FifoManager& operator=(FifoManager&& other) = delete;
  ~FifoManager();

  void Init();
  void Shutdown();
  void Prepare();  // Must be called from the CPU thread.
  void DoState(PointerWrap& f);
  // Sets up the deterministic GPU thread as the GPU determinism mode asks; called while paused.
  void UpdateDeterministicGPUThread();
  bool UseDeterministicGPUThread() const { return m_use_deterministic_gpu_thread; }
  bool UseSyncGPU() const { return m_config_sync_gpu; }

  // In deterministic GPU thread mode this waits for the GPU to be done with pending work.
  void SyncGPU(SyncGPUReason reason, bool may_move_read_ptr = true);

  // In single core mode, this runs the GPU for a single slice.
  // In dual core mode, this synchronizes with the GPU thread.
  void SyncGPUForRegisterAccess();

  void PushFifoAuxBuffer(const void* ptr, size_t size);
  void* PopFifoAuxBuffer(size_t size);

  void FlushGpu();
  /* The CPU thread, dual core: until the GPU has taken what is left in the
   * FIFO, or cannot now (reads off, at the breakpoint, an interrupt for the
   * CPU to take first, paused). The GPU loop need not be running yet. */
  void WaitForGpuToTakeFifo();
  void RunGpu();
  /* The CPU thread, a block of the gather pipe gone into the FIFO. Dual core, the GPU loop is
   * signalled once BURST_SIGNAL_AT is waiting for it, not for each block: a loop that keeps up
   * runs dry after every one, parks, and is woken by the next, a system call on the CPU thread
   * each time, hundreds in a field. Less than that is signalled by what waits for the GPU or
   * asks it something (they all signal), and by SignalBurst, every BURST_SLICES-th slice of the
   * CPU's time at the latest. */
  void RunGpuBurst();
  void SignalBurst()
  {
    if (m_burst_waits && ++m_burst_slices >= BURST_SLICES)
      RunGpu();
  }
  /* Runs the GPU until the CPU thread ends the field (GPU_LOOP_FIELD),
   * InterruptGpuLoop is called (GPU_LOOP_INTERRUPTED), or, with wedge_us
   * not 0, nothing at all comes for that long (GPU_LOOP_WEDGED): a guard
   * for a wedged CPU thread, never a pace. The field's remaining work is
   * the next call's then. */
  enum
  {
    GPU_LOOP_FIELD,
    GPU_LOOP_INTERRUPTED,
    GPU_LOOP_WEDGED
  };
  int RunGpuLoop(s64 wedge_us);
  void InterruptGpuLoop();
  void ExitGpuLoop();
  void EmulatorState(bool running);
  void ResetVideoBuffer();
  void StopGpuLoop();

private:
  void RefreshConfig();
  u32 BlocksToTake(u32 read_ptr);
  u32 ReadDataFromFifo(u32 read_ptr, u32 blocks);
  void ReadDataFromFifoOnCPU(u32 read_ptr);
  int RunGpuOnCpu(int ticks);
  int WaitForGpuThread(int ticks);
  static void SyncGPUCallback(Core::System& system, u64 ticks, s64 cyclesLate);

  static constexpr u32 FIFO_SIZE = 2 * 1024 * 1024;

  gpu_loop_t m_gpu_loop;
  // One turn of the loop, and what it has to tell RunGpuLoop.
  static void GpuLoopStep(void* user);
  void GpuLoopStepImpl();
  bool m_gpu_loop_interrupted = false;  // the thread that runs the loop
  static int FifoTakenOrHeld(void* user);
  // Set by StopGpuLoop(), so that a stop requested before RunGpuLoop() got going still ends it.
  retro_atomic_int_t m_stop_gpu_loop_requested{};
  // Set by InterruptGpuLoop(), taken by the run that sees it.
  retro_atomic_int_t m_gpu_loop_interrupt{};

  Common::Flag m_emu_running_state;

  // Most of this array is unlikely to be faulted in...
  u8 m_fifo_aux_data[FIFO_SIZE]{};
  u8* m_fifo_aux_write_ptr = nullptr;
  u8* m_fifo_aux_read_ptr = nullptr;

  // This could be in SConfig, but it depends on multiple settings
  // and can change at runtime.
  bool m_use_deterministic_gpu_thread = false;

  CoreTiming::EventType* m_event_sync_gpu = nullptr;

  // STATE_TO_SAVE
  u8* m_video_buffer = nullptr;
  u8* m_video_buffer_read_ptr = nullptr;
  retro_atomic_ptr_t m_video_buffer_write_ptr{};
  retro_atomic_ptr_t m_video_buffer_seen_ptr{};
  u8* m_video_buffer_pp_read_ptr = nullptr;
  // The read_ptr is always owned by the GPU thread.  In normal mode, so is the
  // write_ptr, despite it being atomic.  In deterministic GPU thread mode,
  // things get a bit more complicated:
  // - The seen_ptr is written by the GPU thread, and points to what it's already
  // processed as much of as possible - in the case of a partial command which
  // caused it to stop, not the same as the read ptr.  It's written by the GPU,
  // under the lock, and updating the cond.
  // - The write_ptr is written by the CPU thread after it copies data from the
  // FIFO.  Maybe someday it will be under the lock.  For now, because RunGpuLoop
  // polls, it's just atomic.
  // - The pp_read_ptr is the CPU preprocessing version of the read_ptr.

  retro_atomic_int_t m_sync_ticks{};

  u8* GetWritePtr() const
  {
    return static_cast<u8*>(retro_atomic_load_acquire_ptr(&m_video_buffer_write_ptr));
  }
  void SetWritePtr(u8* ptr) { retro_atomic_store_release_ptr(&m_video_buffer_write_ptr, ptr); }
  u8* GetSeenPtr() const
  {
    return static_cast<u8*>(retro_atomic_load_acquire_ptr(&m_video_buffer_seen_ptr));
  }
  void SetSeenPtr(u8* ptr) { retro_atomic_store_release_ptr(&m_video_buffer_seen_ptr, ptr); }
  bool m_syncing_suspended = false;

  // The CPU thread: blocks have gone into the FIFO that the GPU loop was not signalled for,
  // and for how many slices.
  static constexpr u32 BURST_SIGNAL_AT = 0x400;
  static constexpr u32 BURST_SLICES = 16;
  bool m_burst_waits = false;
  u32 m_burst_slices = 0;
  Common::Event m_sync_wakeup_event;

  Config::ConfigChangedCallbackID m_config_callback_id;
  bool m_config_sync_gpu = false;
  int m_config_sync_gpu_max_distance = 0;
  int m_config_sync_gpu_min_distance = 0;
  float m_config_sync_gpu_overclock = 0.0f;

  Core::System& m_system;
};

bool AtBreakpoint(Core::System& system);
}  // namespace Fifo
