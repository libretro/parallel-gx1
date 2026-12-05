// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/CPUCoreBase.h"

#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/PowerPC/CachedInterpreter/CachedInterpreter.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"

#ifdef _M_X86_64
#include "Core/PowerPC/Jit64/Jit.h"
#endif

#ifdef _M_ARM_64
#include "Core/PowerPC/JitArm64/Jit.h"
#endif

#ifdef _M_X86_64
#define CPU_CORE_JIT64(call)                                                                       \
  case CPU_CORE_JIT64:                                                                             \
    return static_cast<Jit64*>(core)->call;
#else
#define CPU_CORE_JIT64(call)
#endif

#ifdef _M_ARM_64
#define CPU_CORE_JITARM64(call)                                                                    \
  case CPU_CORE_JITARM64:                                                                          \
    return static_cast<JitArm64*>(core)->call;
#else
#define CPU_CORE_JITARM64(call)
#endif

/* The call made on the core this is */
#define CPU_CORE_CALL(call)                                                                        \
  switch (core->kind)                                                                              \
  {                                                                                                \
  case CPU_CORE_INTERPRETER:                                                                       \
    return static_cast<Interpreter*>(core)->call;                                                  \
  case CPU_CORE_CACHED_INTERPRETER:                                                                \
    return static_cast<CachedInterpreter*>(core)->call;                                            \
  case CPU_CORE_FIFO_PLAYER:                                                                       \
    return static_cast<FifoPlayerCPUCore*>(core)->call;                                            \
    CPU_CORE_JIT64(call)                                                                           \
    CPU_CORE_JITARM64(call)                                                                        \
  default:                                                                                         \
    break;                                                                                         \
  }

void cpu_core_init(cpu_core_t* core)
{
  CPU_CORE_CALL(Init())
}

void cpu_core_shutdown(cpu_core_t* core)
{
  CPU_CORE_CALL(Shutdown())
}

void cpu_core_clear_cache(cpu_core_t* core)
{
  CPU_CORE_CALL(ClearCache())
}

void cpu_core_run(cpu_core_t* core)
{
  CPU_CORE_CALL(Run())
}

void cpu_core_single_step(cpu_core_t* core)
{
  CPU_CORE_CALL(SingleStep())
}

const char* cpu_core_name(const cpu_core_t* core_const)
{
  cpu_core_t* const core = const_cast<cpu_core_t*>(core_const);
  switch (core->kind)
  {
  case CPU_CORE_INTERPRETER:
    return static_cast<Interpreter*>(core)->GetName();
  case CPU_CORE_CACHED_INTERPRETER:
    return static_cast<CachedInterpreter*>(core)->GetName();
  case CPU_CORE_FIFO_PLAYER:
    return static_cast<FifoPlayerCPUCore*>(core)->GetName();
#ifdef _M_X86_64
  case CPU_CORE_JIT64:
    return static_cast<Jit64*>(core)->GetName();
#endif
#ifdef _M_ARM_64
  case CPU_CORE_JITARM64:
    return static_cast<JitArm64*>(core)->GetName();
#endif
  default:
    return "";
  }
}
