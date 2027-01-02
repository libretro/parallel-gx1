/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HeldFile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/LastingFiles.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"

/* What was at offset in a file that was file_size long, or that there was none */
typedef struct held_file_change
{
   u64 offset;
   u64 file_size;
   size_t size;
   bool is_there;
   /* the bytes come after it */
} held_file_change_t;

/* file: open, or NULL for one that is not there */
static void keep(held_file_t *held, RFILE *file, u64 offset, u64 size)
{
   const u64 file_size = file ? rfile_size(file) : 0;
   const u64 left      = offset < file_size ? file_size - offset : 0;
   held_file_change_t *change;

   if (size > left)
      size = left;
   change = (held_file_change_t*)held_log_add(&held->log, sizeof(*change) + (size_t)size);
   if (!change)
      return;
   change->offset    = offset;
   change->file_size = file_size;
   change->size      = (size_t)size;
   change->is_there  = file != NULL;
   if (size && (!rfile_seek(file, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START)
            || !rfile_read(file, change + 1, (size_t)size)))
      held_log_drop_newest(&held->log);
}

static bool put_back(RFILE *file, const held_file_change_t *change)
{
   if (change->size && (!rfile_seek(file, (int64_t)change->offset, RETRO_VFS_SEEK_POSITION_START)
            || !rfile_write(file, change + 1, change->size)))
      return false;
   return rfile_size(file) <= change->file_size || rfile_truncate(file, change->file_size);
}

static void undo(void *user, void *data)
{
   held_file_t *const held                = (held_file_t*)user;
   const held_file_change_t *const change = (const held_file_change_t*)data;
   RFILE *file                            = held->file;
   bool is_done;

   if (!file)
      file = rfile_open(held->path, "r+b");
   if (!change->is_there)
   {
      if (!file)
         return;
      keep(held, file, 0, UINT64_MAX);
      if (held->file)
         is_done = rfile_truncate(file, 0);
      else
      {
         rfile_close(file);
         file    = NULL;
         is_done = common_file_delete(held->path);
      }
   }
   else
   {
      keep(held, file, change->offset,
            rfile_size(file) > change->file_size ? UINT64_MAX : change->size);
      if (!file)
         file = rfile_open(held->path, "w+b");
      is_done = file && put_back(file, change);
   }
   if (!is_done)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Failed to take back a write to %s", held->path);
   if (held->file)
      rfile_flush(file);
   else
      rfile_close(file);
   if (file)
      held_file_written(held);
}

void held_file_init(held_file_t *held, const char *path)
{
   static const held_log_ops_t ops = { undo, NULL };
   size_t size;
   if (held->path)
      return;
   size       = strlen(path) + 1;
   held->path = (char*)malloc(size);
   if (!held->path)
      abort();
   memcpy(held->path, path, size);
   held->log.ops  = &ops;
   held->log.user = held;
}

void held_file_keep(held_file_t *held, u64 offset, u64 size)
{
   if (!held->path || !held_log_is_on(&held->log))
      return;
   if (held->file)
      keep(held, held->file, offset, size);
   else
   {
      RFILE *const file = rfile_open(held->path, "rb");
      keep(held, file, offset, size);
      rfile_close(file);
   }
}

void held_file_written(held_file_t *held)
{
   if (held->path)
      lasting_files_add_again(held->path, &held->turn);
}

void held_file_do_state(held_file_t *held, pointer_wrap_t *p)
{
   u64 position = p->mode == POINTER_WRAP_WRITE && held->file ? rfile_tell(held->file) : 0;
   held_log_do_state(&held->log, p);
   POINTER_WRAP_DO(p, position);
   if (pointer_wrap_is_read(p) && held->file)
      rfile_seek(held->file, (int64_t)position, RETRO_VFS_SEEK_POSITION_START);
}

/* From data on, size bytes, or none where there was no file */
static void take_shared(held_file_t *held, const char *name, const u8 *data, u32 size,
      bool is_there, u64 position)
{
   const bool is_open = held->file != NULL;
   char path[PATH_MAX_LENGTH];
   RFILE *file = NULL;

   snprintf(path, sizeof(path), "%s%s", common_file_user_path(D_TRIUSER_IDX), name);
   rfile_close(held->file);
   held_file_deinit(held);
   if (is_there || is_open)
   {
      file = rfile_open(path, "w+b");
      if (!file || (size && !rfile_write(file, data, size)))
         common_log(COMMON_LOG_LERROR, COMMON_LOG_CORE, __FILE__, __LINE__,
               "Failed to write the host's %s", path);
   }
   else if (common_file_exists(path))
      common_file_delete(path);
   held_file_init(held, path);
   if (is_open)
   {
      held->file = file;
      rfile_seek(file, (int64_t)position, RETRO_VFS_SEEK_POSITION_START);
   }
   else
      rfile_close(file);
}

void held_file_do_shared(held_file_t *held, const char *path, pointer_wrap_t *p)
{
   RFILE *const file = pointer_wrap_is_read(p) ? NULL
      : held->file ? held->file : rfile_open(path, "rb");
   u64 position  = file ? rfile_tell(file) : 0;
   u32 size      = file ? (u32)rfile_size(file) : 0;
   bool is_there = file != NULL;
   u8 *data;

   pointer_wrap_do_bool(p, &is_there);
   POINTER_WRAP_DO(p, position);
   POINTER_WRAP_DO(p, size);
   data = pointer_wrap_skip(p, size);
   if (p->mode == POINTER_WRAP_WRITE && data && size)
   {
      if (!rfile_seek(file, 0, RETRO_VFS_SEEK_POSITION_START) || !rfile_read(file, data, size))
         p->mode = POINTER_WRAP_MEASURE;
      rfile_seek(file, (int64_t)position, RETRO_VFS_SEEK_POSITION_START);
   }
   if (file != held->file)
      rfile_close(file);
   if (pointer_wrap_is_read(p) && !p->is_outdated && (data || !size))
      take_shared(held, path_basename(path), data, size, is_there, position);
}

void held_file_deinit(held_file_t *held)
{
   held_log_free(&held->log);
   free(held->path);
   memset(held, 0, sizeof(*held));
}
