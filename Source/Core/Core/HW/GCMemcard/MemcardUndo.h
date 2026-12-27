/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_MEMCARD_UNDO_H
#define CORE_HW_MEMCARD_UNDO_H

/* A memory card's blocks as they were at each held state: a held_log of those that changed, each
 * once between two states */

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HeldLog.h"

RETRO_BEGIN_DECLS

typedef struct memcard_undo
{
   held_log_t log;
   u8 *data; /* the blocks, lent */
   u32 size;
   /* These were changed back; may be NULL */
   void (*changed)(void *user, u32 offset, u32 size);
   void *user;
   u64 kept_era; /* the log's that these are kept in */
   u32 kept_blocks[MEMCARD_MAX_BLOCKS / 32];
} memcard_undo_t;

void memcard_undo_init(memcard_undo_t *undo, u8 *data, u32 size,
      void (*changed)(void *user, u32 offset, u32 size), void *user);
/* Before these bytes change */
void memcard_undo_keep(memcard_undo_t *undo, u32 offset, u32 size);

RETRO_END_DECLS

#endif
