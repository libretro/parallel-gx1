/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_CPU_CORE_BASE_H
#define CORE_POWERPC_CPU_CORE_BASE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which CPU core it is: the calls below branch on it to that core's own function */
enum cpu_core_kind
{
   CPU_CORE_INTERPRETER = 0,
   CPU_CORE_CACHED_INTERPRETER,
   CPU_CORE_JIT64,
   CPU_CORE_JITARM64,
   CPU_CORE_FIFO_PLAYER
};

/* What every CPU core starts with */
typedef struct cpu_core
{
   uint8_t kind; /* enum cpu_core_kind */
} cpu_core_t;

void cpu_core_init(cpu_core_t *core);
void cpu_core_shutdown(cpu_core_t *core);
void cpu_core_clear_cache(cpu_core_t *core);
void cpu_core_run(cpu_core_t *core);
void cpu_core_single_step(cpu_core_t *core);
const char *cpu_core_name(const cpu_core_t *core);

#ifdef __cplusplus
}
#endif

#endif
