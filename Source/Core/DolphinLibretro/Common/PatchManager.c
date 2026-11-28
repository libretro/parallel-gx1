/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Built-in enhancement patches, offered per game as core options */

#include "DolphinLibretro/Common/PatchManager.h"

#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* 4:3 and 16:9 as single floats */
#define ASPECT_4_3 0x3FAAAAABu
#define ASPECT_16_9 0x3FE38E39u

/* G4BE08 (NTSC-U). The letterbox is the bars drawn over the picture each frame, the HUD's own
 * pair of bar sprites made at room start, and a letterbox mode that clips the 3D render to the
 * strip between them and has the screen effects cover that strip only: each test of the mode
 * reads it as off, and the water, which takes its copy of the screen from the strip without
 * testing, takes the full screen. The inventory, the merchant and the other sub-screens keep
 * the bars drawn each frame, which hide what those screens leave above and below their art:
 *   beq none; lwz r12,-0x7500(r13); lwz r12,0x5018(r12); andis. r12,r12,4; bne bars;
 * none: b <the no-bars exit>; bars: b <the bars>
 * The second write to the bars is for a savestate of an earlier version of the patch. */
#define G4BE08_NO_LETTERBOX                                                \
  {0x80002EC0u, 0x41820014u, 0x00000000u},                                 \
  {0x80002EC4u, 0x818D8B00u, 0x00000000u},                                 \
  {0x80002EC8u, 0x818C5018u, 0x00000000u},                                 \
  {0x80002ECCu, 0x758C0004u, 0x00000000u},                                 \
  {0x80002ED0u, 0x40820008u, 0x00000000u},                                 \
  {0x80002ED4u, 0x4816F028u, 0x00000000u},                                 \
  {0x80002ED8u, 0x4816EDA8u, 0x00000000u},                                 \
  {0x80171C7Cu, 0x4BE91244u, 0x41820280u}, /* bars: on sub-screens only */ \
  {0x80171C7Cu, 0x4BE91244u, 0x48000280u},                                 \
  {0x800BF2F0u, 0x60000000u, 0x4805AFF5u}, /* room start: no bar sprites */\
  {0x80123E2Cu, 0x480000A0u, 0x418200A0u}, /* scissor: the full screen */  \
  {0x800FA860u, 0x70090000u, 0x70090800u}, /* the letterbox mode tests */  \
  {0x80165E88u, 0x700B0000u, 0x700B0800u},                                 \
  {0x801789A8u, 0x70090000u, 0x70090800u},                                 \
  {0x80178DC8u, 0x70090000u, 0x70090800u},                                 \
  {0x8017CADCu, 0x70090000u, 0x70090800u},                                 \
  {0x80182FD4u, 0x70090000u, 0x70090800u},                                 \
  {0x8010163Cu, 0x38800000u, 0x38800038u}, /* water: copy from row 0 */    \
  {0x801EA438u, 0x00000000u, 0x42600000u},                                 \
  {0x801EA458u, 0xBF000000u, 0xBF2AAAABu}  /* and map the full height */

static const patch_manager_write_t g4be08_widescreen[] = {
    /* the screen's projection onto water, reflections and the other screen textures */
    {0x801EA030u, ASPECT_16_9, ASPECT_4_3},
    {0x801EA088u, ASPECT_16_9, ASPECT_4_3},
    {0x801EA2A0u, ASPECT_16_9, ASPECT_4_3},
    {0x801EA450u, ASPECT_16_9, ASPECT_4_3},
    {0x801EC138u, ASPECT_16_9, ASPECT_4_3},
    {0x801EC1B8u, ASPECT_16_9, ASPECT_4_3},
    {0x801EE6CCu, ASPECT_16_9, ASPECT_4_3},
    {0x801EEA78u, ASPECT_16_9, ASPECT_4_3},
    {0x801EEC68u, ASPECT_16_9, ASPECT_4_3},
    {0x801EEE14u, ASPECT_16_9, ASPECT_4_3},
    {0x801EFA48u, ASPECT_16_9, ASPECT_4_3},
    /* Before the 2D layer is drawn, the camera's aspect and the layer's horizontal scale are
     * set for what is on screen. The layer is drawn with the camera's projection. In play the
     * camera is 16:9 and 3/4 keeps the HUD at its shape. The inventory, the merchant and the
     * other sub-screens place 3D models over 2D art: they are drawn as the game drew them, 4:3
     * and scale 1, filling the screen. Anything else, the binoculars, a scope, the game over
     * screen, a cutscene's overlays, is 16:9 with 4/3 so that the layer covers the screen.
     *   lwz r12,-0x7500(r13); lwz r11,0x5018(r12); lis r10,0x3FAA; ori r10,r10,0xAAAB;
     *   andis. r0,r11,4; beq wide; lis r11,0x3F80; b set;
     * wide: andi. r0,r11,0x440; mr r11,r10; lis r10,0x3FE3; ori r10,r10,0x8E39; bne set;
     *   lbz r0,0x20(r12); cmpwi r0,3; bne set; lwz r0,0x170(r12); cmpwi r0,0; bne set;
     *   lis r11,0x3F40;
     * set: stw r10 to the camera's and the view frustum's six aspects, 0x801E699C,
     *   0x801EBB10, 0x801EE460, 0x801EE4A8, 0x801EE7E4, 0x801EE7E8; lis r12,0x802B;
     *   stw r11,0x173C(r12);
     *   b <2D layer draw> */
    {0x80002F00u, 0x818D8B00u, 0x00000000u},
    {0x80002F04u, 0x816C5018u, 0x00000000u},
    {0x80002F08u, 0x3D403FAAu, 0x00000000u},
    {0x80002F0Cu, 0x614AAAABu, 0x00000000u},
    {0x80002F10u, 0x75600004u, 0x00000000u},
    {0x80002F14u, 0x4182000Cu, 0x00000000u},
    {0x80002F18u, 0x3D603F80u, 0x00000000u},
    {0x80002F1Cu, 0x48000034u, 0x00000000u},
    {0x80002F20u, 0x71600440u, 0x00000000u},
    {0x80002F24u, 0x7D4B5378u, 0x00000000u},
    {0x80002F28u, 0x3D403FE3u, 0x00000000u},
    {0x80002F2Cu, 0x614A8E39u, 0x00000000u},
    {0x80002F30u, 0x40820020u, 0x00000000u},
    {0x80002F34u, 0x880C0020u, 0x00000000u},
    {0x80002F38u, 0x2C000003u, 0x00000000u},
    {0x80002F3Cu, 0x40820014u, 0x00000000u},
    {0x80002F40u, 0x800C0170u, 0x00000000u},
    {0x80002F44u, 0x2C000000u, 0x00000000u},
    {0x80002F48u, 0x40820008u, 0x00000000u},
    {0x80002F4Cu, 0x3D603F40u, 0x00000000u},
    {0x80002F50u, 0x3D80801Eu, 0x00000000u},
    {0x80002F54u, 0x914C699Cu, 0x00000000u},
    {0x80002F58u, 0x3D80801Fu, 0x00000000u},
    {0x80002F5Cu, 0x914CBB10u, 0x00000000u},
    {0x80002F60u, 0x3D80801Fu, 0x00000000u},
    {0x80002F64u, 0x914CE460u, 0x00000000u},
    {0x80002F68u, 0x3D80801Fu, 0x00000000u},
    {0x80002F6Cu, 0x914CE4A8u, 0x00000000u},
    {0x80002F70u, 0x3D80801Fu, 0x00000000u},
    {0x80002F74u, 0x914CE7E4u, 0x00000000u},
    {0x80002F78u, 0x3D80801Fu, 0x00000000u},
    {0x80002F7Cu, 0x914CE7E8u, 0x00000000u},
    {0x80002F80u, 0x3D80802Bu, 0x00000000u},
    {0x80002F84u, 0x916C173Cu, 0x00000000u},
    {0x80002F88u, 0x48118BA4u, 0x00000000u},
    {0x80122558u, 0x4BEE09A9u, 0x4BFF95D5u},
    G4BE08_NO_LETTERBOX};

static const patch_manager_write_t g4be08_no_letterbox[] = {G4BE08_NO_LETTERBOX};

static const patch_manager_patch_t g4be08_patches[] = {
    {g4be08_widescreen, "dolphin_patch_g4be08_widescreen", "Widescreen 16:9",
     "Draws the 3D scene 16:9, wider at the same height, with the HUD at its shape and no "
     "letterbox bars. Menus and full-screen art fill the screen. Restart content to take effect.",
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

uint32_t patch_manager_low_memory(const char *game_id)
{
  const patch_manager_game_t *game;
  const uint32_t enabled = patch_manager_selected(game_id, &game);
  uint32_t lowest = 0;
  unsigned i;
  unsigned w;

  for (i = 0; enabled && i < game->num_patches && i < 32; i++)
  {
    if (!(enabled & (1u << i)))
      continue;
    for (w = 0; w < game->patches[i].num_writes; w++)
    {
      const uint32_t address = game->patches[i].writes[w].address;
      if (address >= PATCH_MANAGER_LOW_MEMORY_BEGIN && address < PATCH_MANAGER_LOW_MEMORY_END &&
          (!lowest || address < lowest))
        lowest = address;
    }
  }
  return lowest;
}
