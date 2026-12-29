/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_TRAMPOLINE_INFO_H
#define CORE_POWERPC_JIT64COMMON_TRAMPOLINE_INFO_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"

/* Stores information we need to batch-patch a MOV with a call to the slow read/write path after
 * it faults. There will be hundreds of thousands of these structs live, so be wary of making this
 * too big. */
typedef struct trampoline_info
{
   /* The access: the instruction that faults */
   const u8 *address;

   /* Where its exception handler is, with memchecks: NULL for none */
   u8 *exceptionHandler;

   /* The start of the store operation that failed -- we will patch a JMP here */
   u8 *start;

   /* The trampoline made for it, when it first faulted; made once, as an access that is
    * not patched can fault again */
   const u8 *trampoline;

   /* The start + len = end of the store operation (points to the next instruction) */
   u16 len;

   /* SAFE_LOADSTORE_* */
   u8 flags;

   /* Memory access size (in bytes) */
   u8 accessSize : 4;

   /* true if this is a read op vs a write */
   u8 read : 1;

   /* true if this clears a line of the cache (jit64_clear_line) */
   u8 clear : 1;

   /* for read operations, true if needs sign-extension after load */
   u8 signExtend : 1;

   /* Set to true if we added the offset to the address and need to undo it */
   u8 offsetAddedToAddress : 1;

   /* The PPC PC for the current load/store block */
   u32 pc;

   /* Saved because we need these to make the ABI call in the trampoline */
   u32 registersInUse;

   /* The MOV operation */
   X64Reg nonAtomicSwapStoreSrc;

   /* src/dest for load/store */
   s32 offset;
   X64Reg op_reg;
   x64_oparg_t op_arg;

   /* The one noted before it in the same piece of code (trampoline_infos_t), or the next that is
    * free */
   u32 next;
} trampoline_info_t;

#define TRAMPOLINE_INFOS_PIECE_SHIFT 10
#define TRAMPOLINE_INFOS_CHUNK_SHIFT 16
#define TRAMPOLINE_INFOS_CHUNKS 64

/* Those of all of the code, in the order they are noted in, which is that of the code. Only a fault
 * looks for one: in the list of those in the same KiB of code. They are numbered from 1 on, 0 is
 * none, and never move: a chunk of memory more is all that more of them take. */
typedef struct trampoline_infos
{
   const u8 *code;
   size_t pieces;
   u32 *newest; /* by piece of the code */
   trampoline_info_t *chunks[TRAMPOLINE_INFOS_CHUNKS];
   u32 made;
   u32 first_free;
   trampoline_info_t unused; /* what there is no room for goes here */
} trampoline_infos_t;

RETRO_BEGIN_DECLS

/* For the size bytes of code, with none in it. infos is zeroes the first time. */
bool trampoline_infos_init(trampoline_infos_t *infos, const u8 *code, size_t size);
void trampoline_infos_free(trampoline_infos_t *infos);
void trampoline_infos_clear(trampoline_infos_t *infos);
/* Zeroed, but for the address */
trampoline_info_t *trampoline_infos_add(trampoline_infos_t *infos, const u8 *address);
/* NULL if there is none */
trampoline_info_t *trampoline_infos_find(trampoline_infos_t *infos, const u8 *address);
/* Those of the code from from to to, which is to be written over */
void trampoline_infos_forget(trampoline_infos_t *infos, const u8 *from, const u8 *to);

RETRO_END_DECLS

#endif
