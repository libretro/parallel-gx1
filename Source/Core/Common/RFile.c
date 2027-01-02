/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>

#include "Common/RFile.h"

static retro_atomic_int_t s_is_read_only;

void rfile_set_read_only(bool is_read_only)
{
   retro_atomic_store_release_int(&s_is_read_only, is_read_only);
}

bool rfile_is_read_only(void)
{
   return retro_atomic_load_acquire_int(&s_is_read_only) != 0;
}

static char s_writable_folder[PATH_MAX_LENGTH];

void rfile_set_writable_folder(const char *path)
{
   strlcpy(s_writable_folder, path, sizeof(s_writable_folder));
}

bool rfile_may_write(const char *path)
{
   return !rfile_is_read_only() || (s_writable_folder[0]
         && !strncmp(path, s_writable_folder, strlen(s_writable_folder)));
}

/* Whether what is written to it is taken for done and is not */
static bool rfile_is_passed_over(RFILE *file)
{
   return rfile_is_read_only() && !(file && rfile_may_write(filestream_get_path(file)));
}

/* fopen() modes in filestream's terms */
static unsigned rfile_mode(const char *openmode, bool *append)
{
   bool read  = false;
   bool write = false;
   bool plus  = false;
   const char *p;

   *append = false;
   for (p = openmode; *p; p++)
   {
      switch (*p)
      {
         case 'r':
            read = true;
            break;
         case 'w':
            write = true;
            break;
         case 'a':
            *append = true;
            break;
         case '+':
            plus = true;
            break;
         default:
            break;
      }
   }
   if (*append)
      return RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING
         | (plus ? RETRO_VFS_FILE_ACCESS_READ : 0);
   if (read && plus)
      return RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;
   if (write)
      return plus ? RETRO_VFS_FILE_ACCESS_READ_WRITE : RETRO_VFS_FILE_ACCESS_WRITE;
   return RETRO_VFS_FILE_ACCESS_READ;
}

/* bulk: the file is read or written once, in one call, and closed, so the VFS keeps no buffer or
 * mapping for it */
static RFILE *rfile_open_hinted(const char *path, const char *mode, bool bulk)
{
   bool append;
   const bool may_write  = rfile_may_write(path);
   const unsigned access = rfile_mode(!may_write && mode[0] == 'r' ? "r" : mode, &append);
   const unsigned hints  = bulk ? RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK
      : access == RETRO_VFS_FILE_ACCESS_READ ? RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS
                                             : RETRO_VFS_FILE_ACCESS_HINT_NONE;
   RFILE *file;
   if (access != RETRO_VFS_FILE_ACCESS_READ && !may_write)
      return NULL;
   file = filestream_open(path, access, hints);
   /* as fopen's "a", a file not there yet is made */
   if (!file && append && !path_is_valid(path))
      file = filestream_open(path, access & ~RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, hints);
   if (file && append && filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END) < 0)
   {
      filestream_close(file);
      return NULL;
   }
   return file;
}

RFILE *rfile_open(const char *path, const char *mode)
{
   return rfile_open_hinted(path, mode, false);
}

bool rfile_close(RFILE *file)
{
   return !file || filestream_close(file) == 0;
}

bool rfile_read(RFILE *file, void *data, size_t len)
{
   if (!file)
      return false;
   if (!len)
      return true;
   return filestream_read(file, data, (int64_t)len) == (int64_t)len;
}

bool rfile_write(RFILE *file, const void *data, size_t len)
{
   if (rfile_is_passed_over(file))
      return true;
   if (!file)
      return false;
   if (!len)
      return true;
   return filestream_write(file, data, (int64_t)len) == (int64_t)len;
}

bool rfile_read_first(const char *path, void *data, size_t len)
{
   RFILE *file   = rfile_open_hinted(path, "rb", true);
   const bool ok = rfile_read(file, data, len);
   rfile_close(file);
   return ok;
}

bool rfile_append(const char *path, const void *data, size_t len)
{
   RFILE *file   = rfile_open_hinted(path, "ab", true); /* none while it is read only */
   const bool ok = rfile_write(file, data, len);
   return rfile_close(file) && ok;
}

uint64_t rfile_size(RFILE *file)
{
   int64_t size;
   if (!file)
      return 0;
   size = filestream_get_size(file);
   return size > 0 ? (uint64_t)size : 0;
}

bool rfile_seek(RFILE *file, int64_t offset, int whence)
{
   return file && filestream_seek(file, offset, whence) >= 0;
}

uint64_t rfile_tell(RFILE *file)
{
   int64_t pos;
   if (!file)
      return UINT64_MAX;
   pos = filestream_tell(file);
   return pos < 0 ? UINT64_MAX : (uint64_t)pos;
}

bool rfile_flush(RFILE *file)
{
   return file && filestream_flush(file) == 0;
}

bool rfile_truncate(RFILE *file, uint64_t size)
{
   if (rfile_is_passed_over(file))
      return true;
   return file && filestream_truncate(file, (int64_t)size) == 0;
}

bool rfile_save(const char *path, const void *data, size_t len)
{
   return !rfile_may_write(path) || filestream_write_file(path, data, (int64_t)len);
}

bool rfile_save_atomic(const char *path, const void *data, size_t len)
{
   return !rfile_may_write(path) || filestream_write_file_atomic(path, data, (int64_t)len);
}

bool rfile_save_lasting(const char *path, const void *data, size_t len)
{
   char temp_path[PATH_MAX_LENGTH];
   int result;
   if (!rfile_may_write(path))
      return true;
   if (!filestream_atomic_temp_name(temp_path, sizeof(temp_path), path))
      return false;
   result = filestream_finish_atomic_temp(path, temp_path,
         filestream_write_file(temp_path, data, (int64_t)len) && path_sync(temp_path));
   /* whole, but the old one could not be replaced: without that one it is all there is */
   if (result == 1 && path_is_valid(path))
      filestream_delete(temp_path);
   return result == 0;
}

bool rfile_loan_begin(rfile_loan_t *loan, const char *path)
{
   int64_t map_size = 0;
   const uint8_t *map;
   uint64_t size;

   loan->data  = NULL;
   loan->size  = 0;
   loan->owned = NULL;
   loan->file  = rfile_open(path, "rb");
   if (!loan->file)
      return false;

   map = filestream_get_mapped_ptr(loan->file, &map_size);
   if (map)
   {
      loan->data = map;
      loan->size = (uint64_t)map_size;
      return true;
   }

   size        = rfile_size(loan->file);
   loan->owned = (uint8_t*)malloc(size ? (size_t)size : 1);
   if (!loan->owned || !rfile_read(loan->file, loan->owned, (size_t)size))
   {
      rfile_loan_end(loan);
      return false;
   }
   loan->data = loan->owned;
   loan->size = size;
   return true;
}

void rfile_loan_end(rfile_loan_t *loan)
{
   free(loan->owned);
   loan->owned = NULL;
   loan->data  = NULL;
   loan->size  = 0;
   rfile_close(loan->file);
   loan->file  = NULL;
}
