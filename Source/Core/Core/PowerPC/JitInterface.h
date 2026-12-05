// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>

#include "Common/CommonTypes.h"
#include "Core/MachineContext.h"

typedef struct cpu_core cpu_core_t;
class PointerWrap;
class JitBase;

namespace Core
{
class System;
}  // namespace Core
namespace PowerPC
{
enum class CPUCore;
}

class JitInterface
{
public:
  explicit JitInterface(Core::System& system);
  JitInterface(const JitInterface&) = delete;
  JitInterface(JitInterface&&) = delete;
  JitInterface& operator=(const JitInterface&) = delete;
  JitInterface& operator=(JitInterface&&) = delete;
  ~JitInterface();

  void DoState(PointerWrap& p);

  cpu_core_t* InitJitCore(PowerPC::CPUCore core);
  cpu_core_t* GetCore() const;

#ifdef _ARCH_32
  constexpr bool WantsPageTableMappings() const { return false; }
#else
  bool WantsPageTableMappings() const;
#endif

  void UpdateMembase();

  // Memory Utilities
  bool HandleFault(uintptr_t access_address, SContext* ctx);
  bool HandleStackFault();
  void RestoreFastmemAccesses();

  // Clearing CodeCache
  void ClearCache();

  // This clear is "safe" in the sense that it's okay to run from
  // inside a JIT'ed block: it clears the instruction cache, but not
  // the JIT'ed code.
  void ClearSafe();

  // The emulated instruction cache was emptied: the code is fetched again, and what is fetched
  // can differ from what the blocks were made from. Okay to run from inside a JIT'ed block.
  void SuspendAll();

  // If "forced" is true, a recompile is being requested on code that hasn't been modified.
  void InvalidateICache(u32 address, u32 size, bool forced);
  void InvalidateICacheLine(u32 address);
  void InvalidateICacheLines(u32 address, u32 count);
  static void InvalidateICacheLineFromJIT(JitInterface& jit_interface, u32 address);
  static void InvalidateICacheLinesFromJIT(JitInterface& jit_interface, u32 address, u32 count);

  enum class ExceptionType
  {
    FIFOWrite,
    PairedQuantize,
    SpeculativeConstants
  };
  void CompileExceptionCheck(ExceptionType type);
  static void CompileExceptionCheckFromJIT(JitInterface& jit_interface, ExceptionType type);

  /// used for the page fault unit test, don't use outside of tests!

  void Shutdown();

private:
  void DestroyJit();

  JitBase* m_jit = nullptr;
  Core::System& m_system;
};
