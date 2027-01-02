/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_COMMON_LASTING_FILES_H
#define DOLPHIN_COMMON_LASTING_FILES_H

#include <retro_common_api.h>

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
/* Any thread: a file is being written, so those wait */
void lasting_files_touch(void);

RETRO_END_DECLS

#endif
