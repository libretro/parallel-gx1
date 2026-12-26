/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/HeldStates.h"

#include <stdlib.h>
#include <string.h>

#include "VideoCommon/Gfx.h"
#include "VideoCommon/TextureCache.h"

/* Room for the entries of most states, made with the first of them */
#define ENTRIES_START 256
/* The EFB's textures of one that is not used go after so many frames */
#define IDLE_FRAMES 60

enum held_status
{
   HELD_FREE = 0,
   HELD_TAKEN,
   HELD_RELEASED
};

static struct held_state s_states[HELD_STATES];
static struct held_state *s_current;

static void delete_efb(struct held_state *state)
{
   u32 i;
   for (i = 0; i < 2; i++)
   {
      gfx_framebuffer_delete(state->efb_framebuffers[i]);
      gfx_texture_delete(state->efb[i]);
      state->efb_framebuffers[i] = NULL;
      state->efb[i]              = NULL;
   }
}

static void let_go(struct held_state *state)
{
   while (state->count)
   {
      struct tcache_entry **const entry = &state->entries[--state->count];
      if ((*entry)->is_xfb_container)
         (*entry)->locks--;
      tcache_entry_set(entry, NULL);
   }
}

static void take_back_released(void)
{
   u32 i;
   for (i = 0; i < HELD_STATES; i++)
   {
      struct held_state *const state = &s_states[i];
      if (retro_atomic_load_acquire_int(&state->status) != HELD_RELEASED)
         continue;
      let_go(state);
      state->idle_frames = 0;
      retro_atomic_store_release_int(&state->status, HELD_FREE);
   }
}

u32 held_state_take(void)
{
   u32 found = HELD_STATE_NONE;
   u32 i;

   take_back_released();
   /* one that has its textures already before others */
   for (i = 0; i < HELD_STATES; i++)
   {
      if (retro_atomic_load_acquire_int(&s_states[i].status) != HELD_FREE)
         continue;
      if (found == HELD_STATE_NONE || (s_states[i].efb[0] && !s_states[found].efb[0]))
         found = i;
   }
   if (found == HELD_STATE_NONE)
      return HELD_STATE_NONE;

   if (!s_states[found].entries)
   {
      s_states[found].entries =
         (struct tcache_entry**)calloc(ENTRIES_START, sizeof(*s_states[found].entries));
      if (!s_states[found].entries)
         return HELD_STATE_NONE;
      s_states[found].capacity = ENTRIES_START;
   }
   retro_atomic_store_release_int(&s_states[found].status, HELD_TAKEN);
   return found;
}

bool held_state_is_there(u32 index)
{
   return index < HELD_STATES
      && retro_atomic_load_acquire_int(&s_states[index].status) == HELD_TAKEN;
}

void held_state_select(u32 index)
{
   s_current = index < HELD_STATES ? &s_states[index] : NULL;
}

struct held_state *held_state_current(void)
{
   return s_current;
}

u32 held_state_current_index(void)
{
   return s_current ? (u32)(s_current - s_states) : HELD_STATE_NONE;
}

void held_state_release(u32 index)
{
   if (held_state_is_there(index))
      retro_atomic_store_release_int(&s_states[index].status, HELD_RELEASED);
}

bool held_state_add(struct held_state *state, struct tcache_entry *entry)
{
   if (state->count == state->capacity)
   {
      const u32 capacity = state->capacity * 2;
      struct tcache_entry **const grown =
         (struct tcache_entry**)realloc(state->entries, capacity * sizeof(*grown));
      if (!grown)
         return false;
      state->entries  = grown;
      state->capacity = capacity;
   }
   state->entries[state->count] = NULL;
   tcache_entry_set(&state->entries[state->count++], entry);
   /* the one kind that is drawn to again: another is made for that */
   if (entry->is_xfb_container)
      entry->locks++;
   return true;
}

struct gfx_framebuffer *held_state_efb(struct held_state *state, u32 which,
      const struct gfx_texture_config *config)
{
   if (state->efb[which] && !gfx_texture_config_equal(&state->efb[which]->config, config))
      delete_efb(state);
   if (!state->efb[which])
   {
      state->efb[which] = gfx_create_texture(config, "Held EFB texture");
      if (state->efb[which])
         state->efb_framebuffers[which] = gfx_create_framebuffer(state->efb[which], NULL);
      if (!state->efb_framebuffers[which])
      {
         delete_efb(state);
         return NULL;
      }
   }
   return state->efb_framebuffers[which];
}

void held_states_frame_end(void)
{
   u32 i;
   take_back_released();
   for (i = 0; i < HELD_STATES; i++)
   {
      struct held_state *const state = &s_states[i];
      if (state->efb[0] && retro_atomic_load_acquire_int(&state->status) == HELD_FREE
            && ++state->idle_frames >= IDLE_FRAMES)
         delete_efb(state);
   }
}

void held_states_free(void)
{
   u32 i;
   for (i = 0; i < HELD_STATES; i++)
   {
      struct held_state *const state = &s_states[i];
      let_go(state);
      delete_efb(state);
      free(state->entries);
      state->entries     = NULL;
      state->capacity    = 0;
      state->idle_frames = 0;
      retro_atomic_store_release_int(&state->status, HELD_FREE);
   }
   s_current = NULL;
}
