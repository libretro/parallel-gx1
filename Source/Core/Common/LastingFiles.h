/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_COMMON_LASTING_FILES_H
#define DOLPHIN_COMMON_LASTING_FILES_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stddef.h>

RETRO_BEGIN_DECLS

/* Files that the system puts on the disk whenever it likes, and a power loss takes until then. A
 * thread waits for the disk to have those it is told of, once none was written for about a second,
 * so that nothing the game waits for is in its way. */

/* Around a game, with no other thread there yet or any more. The end comes once the disk has all
 * of them. Either can be called again. */
void lasting_files_start(void);
void lasting_files_stop(void);

/* Any thread: the file at path was written and closed, or what was written to it is with the
 * system. It may be moved or deleted until its turn. Nothing where no file is to be written
 * (rfile_is_read_only). */
void lasting_files_add(const char *path);
/* The same for one that is written again and again, which is in there once until its turn. turn is
 * the file's, 0 at first, and one thread's at a time. */
void lasting_files_add_again(const char *path, size_t *turn);
/* Once the disk has all of the file at path, the one at waiting gets name instead */
void lasting_files_add_before(const char *path, const char *waiting, const char *name);
/* Any thread: rfile_save_atomic(), and added; nothing where the file has just that */
bool lasting_files_save(const char *path, const void *data, size_t len);
/* Any thread: a file is being written, so those wait */
void lasting_files_touch(void);

RETRO_END_DECLS

#endif
