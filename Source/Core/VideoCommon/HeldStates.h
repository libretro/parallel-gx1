/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_HELD_STATES_H
#define VIDEOCOMMON_HELD_STATES_H

/* What the savestates of a frontend that runs ahead have on the GPU: it says when it is done with
 * each, so they hold the EFB's copies as they are and have the EFB copied there. Nothing is read
 * back for them, nor loaded again.
 *
 * All but held_state_release is the thread's that saves and loads, while the GPU's is parked, or
 * the video thread's own at the end of a frame. */

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct gfx_framebuffer;
struct gfx_texture;
struct gfx_texture_config;
struct tcache_entry;

/* As many as a frontend has at a time */
#define HELD_STATES 16
#define HELD_STATE_NONE 0xffffffffu

struct held_state
{
   retro_atomic_int_t status;
   /* the texture cache's, by their place in the state; it has a reference to each */
   struct tcache_entry **entries;
   u32 count;
   u32 capacity;
   /* the EFB's colour and depth, single sampled, the depth as fbm_depth_copy_format has it; kept
    * for the next state once this one is released */
   struct gfx_texture *efb[2];
   struct gfx_framebuffer *efb_framebuffers[2];
   u32 idle_frames;
};

/* The state that is saved or loaded now is held in that one, or HELD_STATE_NONE for one that has
 * everything in its bytes. For saving held_state_take gives one, HELD_STATE_NONE without any. */
u32 held_state_take(void);
bool held_state_is_there(u32 index);
void held_state_select(u32 index);
struct held_state *held_state_current(void);
u32 held_state_current_index(void);
/* Any thread: the frontend is done with it, or it was not saved after all */
void held_state_release(u32 index);

/* Holds an entry, false out of memory */
bool held_state_add(struct held_state *state, struct tcache_entry *entry);
/* The EFB's texture (0 the colour, 1 the depth) made for what is to be drawn there; NULL where it
 * cannot be */
struct gfx_framebuffer *held_state_efb(struct held_state *state, u32 which,
      const struct gfx_texture_config *config);

/* The video thread: lets go of what is released */
void held_states_frame_end(void);
/* All of them: the context goes */
void held_states_free(void);

RETRO_END_DECLS

#endif
