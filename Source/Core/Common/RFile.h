/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_RFILE_H
#define COMMON_RFILE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

/* The little libretro-common's filestream leaves to its callers, for files opened as with
 * fopen(): everything else is filestream_* on the RFILE. */

/* mode as fopen() has it ("rb", "wb", "ab", "r+b", "w+b"...); "a" positions at the end once, at
 * open. Read-only files are mapped where the platform can: reads copy straight out of the page
 * cache, and filestream_get_mapped_ptr() and filestream_view() lend without copying. NULL on
 * failure. */
RFILE *rfile_open(const char *path, const char *mode);

/* NULL is let be; false where the close failed */
bool rfile_close(RFILE *file);

/* All len octets, or false; len 0 is true. A NULL file fails. */
bool rfile_read(RFILE *file, void *data, size_t len);
bool rfile_write(RFILE *file, const void *data, size_t len);

/* The first len octets of the file at path, or false; rfile_save() writes one whole */
bool rfile_read_first(const char *path, void *data, size_t len);
/* data added at the end of the file at path, made where it is not there */
bool rfile_append(const char *path, const void *data, size_t len);

/* A file written whole, and the same with the one that was there until all of it is: false on
 * error */
bool rfile_save(const char *path, const void *data, size_t len);
bool rfile_save_atomic(const char *path, const void *data, size_t len);
/* As rfile_save_atomic(), and it is on the disk before it takes the other's place, so a power loss
 * leaves one or the other. It waits for the disk: not for a thread the game waits for. */
bool rfile_save_lasting(const char *path, const void *data, size_t len);

/* An instance of the core that only runs ahead for another, which has the same files, leaves them
 * as they are: nothing is opened to be made, and what is written, here or with Common/FileUtil.h,
 * is taken for done and is not. */
void rfile_set_read_only(bool is_read_only);
bool rfile_is_read_only(void);
/* But for what is in this folder of its own: path starts with it, separator and all. "" for none.
 * Before it is read only. */
void rfile_set_writable_folder(const char *path);
bool rfile_may_write(const char *path);

/* 0 for a NULL file or on error */
uint64_t rfile_size(RFILE *file);

/* NULL-safe, as filestream's are not: false (or UINT64_MAX) for a NULL file or on error.
 * whence is a RETRO_VFS_SEEK_POSITION_*. */
bool rfile_seek(RFILE *file, int64_t offset, int whence);
uint64_t rfile_tell(RFILE *file);
bool rfile_flush(RFILE *file);
bool rfile_truncate(RFILE *file, uint64_t size);

/* A whole file to read: lent where it is mapped, else read into memory owned here. */
typedef struct rfile_loan
{
   RFILE *file;
   const uint8_t *data;
   uint64_t size;
   uint8_t *owned;
} rfile_loan_t;

bool rfile_loan_begin(rfile_loan_t *loan, const char *path);
void rfile_loan_end(rfile_loan_t *loan);

RETRO_END_DECLS

#endif
