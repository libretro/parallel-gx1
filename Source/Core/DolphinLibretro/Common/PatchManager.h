/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_PATCHMANAGER_H
#define DOLPHIN_LIBRETRO_PATCHMANAGER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The patch draws the game 16:9, so its picture goes out widescreen */
#define PATCH_MANAGER_WIDESCREEN 1u

/* The free memory below a GameCube executable, where a patch keeps code of its own and
 * Gecko codes go */
#define PATCH_MANAGER_LOW_MEMORY_BEGIN 0x80001800u
#define PATCH_MANAGER_LOW_MEMORY_END 0x80003000u

/* One 32-bit write, made only while the address holds the original word:
 * another revision of the game, or a word the game has replaced, is left alone.
 * A write to the free memory below the executable is always made: a savestate
 * taken with an earlier version of the patch gets the current code. */
typedef struct patch_manager_write
{
  uint32_t address;
  uint32_t value;
  uint32_t original;
} patch_manager_write_t;

/* An enhancement the user turns on with its core option, read at boot */
typedef struct patch_manager_patch
{
  const patch_manager_write_t *writes;
  const char *key;
  const char *label;
  const char *info;
  unsigned num_writes;
  unsigned flags;
} patch_manager_patch_t;

typedef struct patch_manager_game
{
  const patch_manager_patch_t *patches;
  const char *game_id;
  unsigned num_patches;
} patch_manager_game_t;

/* The built-in patches of the game with this six-character ID, NULL when it has none */
const patch_manager_game_t *patch_manager_find(const char *game_id);

/* The patches of game turned on, bit n for its patch n, chosen on the main thread before the
 * game boots; game NULL for none */
void patch_manager_select(const patch_manager_game_t *game, uint32_t enabled);

/* The patches turned on for the game with this ID, 0 for another game */
uint32_t patch_manager_selected(const char *game_id, const patch_manager_game_t **game);

/* Where the code of the patches turned on for the game begins in the free memory below the
 * executable, which Gecko codes fill from the other end; 0 when they keep none there */
uint32_t patch_manager_low_memory(const char *game_id);

#ifdef __cplusplus
}
#endif

#endif
