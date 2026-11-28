/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Built-in enhancement patches, offered per game as core options */

#include "DolphinLibretro/Common/PatchManager.h"

#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* 4:3 and 16:9 as single floats */
#define ASPECT_4_3 0x3FAAAAABu
#define ASPECT_16_9 0x3FE38E39u

/* G4BE08 (NTSC-U). The letterbox is three things: the bars drawn over the
 * picture each frame, the HUD's own pair of bar sprites made at room start,
 * and the scissor that clips the 3D render to the strip between them. */
#define G4BE08_NO_LETTERBOX                                                \
  {0x80171C7Cu, 0x48000280u, 0x41820280u}, /* bars: the no-bars exit */    \
  {0x80123E2Cu, 0x480000A0u, 0x418200A0u}, /* scissor: the full screen */  \
  {0x800BF2F0u, 0x60000000u, 0x4805AFF5u}  /* room start: no bar sprites */

static const patch_manager_write_t g4be08_widescreen[] = {
    /* the camera's, the view frustum's and the screen effects' projections */
    {0x801E699Cu, ASPECT_16_9, ASPECT_4_3},
    {0x801EBB10u, ASPECT_16_9, ASPECT_4_3},
    {0x801EE460u, ASPECT_16_9, ASPECT_4_3},
    {0x801EE4A8u, ASPECT_16_9, ASPECT_4_3},
    {0x801EE7E4u, ASPECT_16_9, ASPECT_4_3},
    {0x801EE7E8u, ASPECT_16_9, ASPECT_4_3},
    /* the HUD screen matrix's horizontal scale, 1 to 3/4: HUD and 2D art keep their shape */
    {0x802B173Cu, 0x3F400000u, 0x3F800000u},
    G4BE08_NO_LETTERBOX};

static const patch_manager_write_t g4be08_no_letterbox[] = {G4BE08_NO_LETTERBOX};

static const patch_manager_patch_t g4be08_patches[] = {
    {g4be08_widescreen, "dolphin_patch_g4be08_widescreen", "Widescreen 16:9",
     "Draws the 3D scene 16:9, wider at the same height, with the HUD and 2D art at their "
     "shape and no letterbox bars. Restart content to take effect.",
     COUNT(g4be08_widescreen), PATCH_MANAGER_WIDESCREEN},
    {g4be08_no_letterbox, "dolphin_patch_g4be08_no_letterbox", "Remove Letterbox",
     "Removes the black bars in gameplay and in-engine cutscenes, showing the full 4:3 picture "
     "drawn under them. Restart content to take effect.",
     COUNT(g4be08_no_letterbox), 0},
};

/* Sorted by game ID */
static const patch_manager_game_t games[] = {
    {g4be08_patches, "G4BE08", COUNT(g4be08_patches)},
};

static const patch_manager_game_t *s_selected_game;
static uint32_t s_selected;

const patch_manager_game_t *patch_manager_find(const char *game_id)
{
  size_t lo = 0;
  size_t hi = COUNT(games);

  if (!game_id)
    return NULL;
  while (lo < hi)
  {
    const size_t mid = (lo + hi) / 2;
    const int cmp = strncmp(game_id, games[mid].game_id, 6);
    if (!cmp)
      return &games[mid];
    if (cmp < 0)
      hi = mid;
    else
      lo = mid + 1;
  }
  return NULL;
}

void patch_manager_select(const patch_manager_game_t *game, uint32_t enabled)
{
  s_selected_game = game;
  s_selected = game ? enabled : 0;
}

uint32_t patch_manager_selected(const char *game_id, const patch_manager_game_t **game)
{
  *game = s_selected_game;
  if (!s_selected_game || !game_id || strncmp(game_id, s_selected_game->game_id, 6))
    return 0;
  return s_selected;
}
