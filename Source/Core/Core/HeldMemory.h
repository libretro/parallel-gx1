/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HELD_MEMORY_H
#define CORE_HELD_MEMORY_H

/* A memory that stays out of the held states, and is written in few places: a memory card, or
 * ARAM. Its blocks as they were at each state are in a held_log of those that changed, each once
 * between two states. */

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/HeldLog.h"

RETRO_BEGIN_DECLS

#define HELD_MEMORY_BLOCK_SIZE 0x2000u
/* Of 16 MiB, which is the largest there is */
#define HELD_MEMORY_MAX_BLOCKS 2048u

typedef struct held_memory
{
   held_log_t log;
   u8 *data; /* lent */
   u32 size;
   /* These were changed back; may be NULL */
   void (*changed)(void *user, u32 offset, u32 size);
   void *user;
   u64 kept_era; /* the log's that these are kept in */
   u32 kept_blocks[HELD_MEMORY_MAX_BLOCKS / 32];
} held_memory_t;

void held_memory_init(held_memory_t *memory, u8 *data, u32 size,
      void (*changed)(void *user, u32 offset, u32 size), void *user);
/* Before these bytes change */
void held_memory_keep(held_memory_t *memory, u32 offset, u32 size);

RETRO_END_DECLS

#endif
