/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HELD_FILE_H
#define CORE_HELD_FILE_H

/* One of the host's files that is written while the game runs: with a held_log of what it had, a
 * state that is gone back to has it as it was, not there at all if so. */

#include <boolean.h>
#include <retro_common_api.h>
#include <stddef.h>

#include "Common/CommonTypes.h"
#include "Common/RFile.h"
#include "Core/HeldLog.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* Zeroed, it can do states already */
typedef struct held_file
{
   held_log_t log;
   RFILE *file; /* the user's, who sets it, while it is open for both; NULL while it is not */
   char *path;  /* owned */
   size_t turn; /* Common/LastingFiles.h's */
} held_file_t;

/* Before the first write; more than once does nothing. It stays where it is from then on. */
void held_file_init(held_file_t *held, const char *path);
/* Before size bytes at offset are written, or it is made. UINT64_MAX is all there are from there,
 * for one that is cut off. The position is anywhere after. */
void held_file_keep(held_file_t *held, u64 offset, u64 size);
/* After they are, and are with the system: the file is flushed or closed. It is on the disk before
 * long. */
void held_file_written(held_file_t *held);
/* A held state's part, which has where an open file is as well */
void held_file_do_state(held_file_t *held, struct pointer_wrap *p);
/* For a state that is shared: the whole file of that name, which one is made for where there is
 * none yet. Loaded by who joins a session it is another from then on, in the Triforce's folder as
 * that is now, and open where it was; the host passes it over. */
void held_file_do_shared(held_file_t *held, const char *path, struct pointer_wrap *p);
/* The file itself is the user's to close */
void held_file_deinit(held_file_t *held);

RETRO_END_DECLS

#endif
