/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCMemcard/MemcardUndo.h"

#include <string.h>

typedef struct memcard_block
{
   u32 offset;
   u32 size; /* less at the end of a card of an odd size */
   u8 data[MEMCARD_BLOCK_SIZE];
} memcard_block_t;

static bool keep_block(memcard_undo_t *undo, u32 offset)
{
   const u32 left              = undo->size - offset;
   memcard_block_t *const kept = (memcard_block_t*)held_log_add(&undo->log, sizeof(*kept));
   if (!kept)
      return false;
   kept->offset = offset;
   kept->size   = left < MEMCARD_BLOCK_SIZE ? left : MEMCARD_BLOCK_SIZE;
   memcpy(kept->data, &undo->data[offset], kept->size);
   return true;
}

static void undo_block(void *user, void *change)
{
   memcard_undo_t *const undo        = (memcard_undo_t*)user;
   const memcard_block_t *const kept = (const memcard_block_t*)change;
   if (!memcmp(&undo->data[kept->offset], kept->data, kept->size))
      return;
   keep_block(undo, kept->offset);
   memcpy(&undo->data[kept->offset], kept->data, kept->size);
   if (undo->changed)
      undo->changed(undo->user, kept->offset, kept->size);
}

void memcard_undo_init(memcard_undo_t *undo, u8 *data, u32 size,
      void (*changed)(void *user, u32 offset, u32 size), void *user)
{
   static const held_log_ops_t ops = { undo_block, NULL };
   undo->log.ops  = &ops;
   undo->log.user = undo;
   undo->data     = data;
   undo->size     = size;
   undo->changed  = changed;
   undo->user     = user;
}

void memcard_undo_keep(memcard_undo_t *undo, u32 offset, u32 size)
{
   u32 block = offset / MEMCARD_BLOCK_SIZE;
   if (!size || !held_log_is_on(&undo->log))
      return;
   if (undo->kept_era != undo->log.era)
   {
      memset(undo->kept_blocks, 0, sizeof(undo->kept_blocks));
      undo->kept_era = undo->log.era;
   }
   for (; block <= (offset + size - 1) / MEMCARD_BLOCK_SIZE && block < MEMCARD_MAX_BLOCKS
         && block * MEMCARD_BLOCK_SIZE < undo->size; block++)
   {
      const u32 bit = 1u << (block & 31);
      if (undo->kept_blocks[block >> 5] & bit)
         continue;
      if (!keep_block(undo, block * MEMCARD_BLOCK_SIZE))
         return;
      undo->kept_blocks[block >> 5] |= bit;
   }
}
