/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HeldMemory.h"

#include <string.h>

typedef struct held_block
{
   u32 offset;
   u32 size; /* less at the end of one of an odd size */
   u8 data[HELD_MEMORY_BLOCK_SIZE];
} held_block_t;

static bool keep_block(held_memory_t *memory, u32 offset)
{
   const u32 left           = memory->size - offset;
   held_block_t *const kept = (held_block_t*)held_log_add(&memory->log, sizeof(*kept));
   if (!kept)
      return false;
   kept->offset = offset;
   kept->size   = left < HELD_MEMORY_BLOCK_SIZE ? left : HELD_MEMORY_BLOCK_SIZE;
   memcpy(kept->data, &memory->data[offset], kept->size);
   return true;
}

static void undo_block(void *user, void *change)
{
   held_memory_t *const memory    = (held_memory_t*)user;
   const held_block_t *const kept = (const held_block_t*)change;
   if (!memcmp(&memory->data[kept->offset], kept->data, kept->size))
      return;
   keep_block(memory, kept->offset);
   memcpy(&memory->data[kept->offset], kept->data, kept->size);
   if (memory->changed)
      memory->changed(memory->user, kept->offset, kept->size);
}

void held_memory_init(held_memory_t *memory, u8 *data, u32 size,
      void (*changed)(void *user, u32 offset, u32 size), void *user)
{
   static const held_log_ops_t ops = { undo_block, NULL };
   memory->log.ops  = &ops;
   memory->log.user = memory;
   memory->data     = data;
   memory->size     = size;
   memory->changed  = changed;
   memory->user     = user;
}

void held_memory_keep(held_memory_t *memory, u32 offset, u32 size)
{
   u32 block = offset / HELD_MEMORY_BLOCK_SIZE;
   if (!size)
      return;
   if (memory->kept_era != memory->log.era)
   {
      memset(memory->kept_blocks, 0, sizeof(memory->kept_blocks));
      memory->kept_era = memory->log.era;
   }
   for (; block <= (offset + size - 1) / HELD_MEMORY_BLOCK_SIZE && block < HELD_MEMORY_MAX_BLOCKS
         && block * HELD_MEMORY_BLOCK_SIZE < memory->size; block++)
   {
      const u32 bit = 1u << (block & 31);
      if (memory->kept_blocks[block >> 5] & bit)
         continue;
      if (!held_log_is_on(&memory->log))
         return;
      if (!keep_block(memory, block * HELD_MEMORY_BLOCK_SIZE))
         return;
      memory->kept_blocks[block >> 5] |= bit;
   }
}
