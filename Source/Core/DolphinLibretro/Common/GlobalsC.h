/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_GLOBALS_C_H
#define DOLPHIN_LIBRETRO_GLOBALS_C_H

#include <boolean.h>
#include <libretro.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CallGate.h"

RETRO_BEGIN_DECLS

/* The frontend's callbacks, set before retro_init */
extern retro_environment_t libretro_environ_cb;
extern retro_video_refresh_t libretro_video_cb;
extern struct retro_hw_render_callback libretro_hw_render;

extern bool libretro_emuthread_launched;

/* Any thread: the console powered off, so the frontend is asked to close the game from its own
 * thread, in the next retro_run. */
void libretro_request_shutdown(void);
/* The frontend's thread: whether a shutdown was asked for since the last call. */
bool libretro_take_shutdown_request(void);

/* retro_run may return with the field it started still running on the CPU thread, when that thread
 * is held up. Whatever pauses the CPU thread from the frontend's (a savestate, a cheat, a disc
 * change, unloading) first runs the GPU until that field ends, so the CPU thread is paused at a
 * field's end as it would be after a full retro_run, and never waiting on the GPU, which only this
 * thread runs. After it, a parked GPU thread goes on. */
void libretro_finish_field(void);
void libretro_resume_after_field(void);
/* What the frontend was told of the game before is forgotten: before the next one loads */
void libretro_reset_run(void);
/* The game is closed: what there was of a netplay session's host goes, and the player's own files
 * are written again */
void libretro_leave_session(void);
/* Whether he joined one with this game, in which it stays the host's */
bool libretro_is_guest(void);

/* Whether the field that is run is ahead of time and taken back afterwards, by loading a state from
 * before it: what it has the host do cannot be, and is done when it is run again. Changes between
 * fields only. */
extern retro_atomic_int_t libretro_field_is_taken_back;

static INLINE bool libretro_is_taken_back(void)
{
   return retro_atomic_load_acquire_int(&libretro_field_is_taken_back) != 0;
}

/* Whether the game is played with others: all of them have to give it the same, so nothing that
 * only one of them has. As of the last retro_run, or the host's state. */
extern retro_atomic_int_t libretro_session_is_on;

static INLINE bool libretro_is_in_session(void)
{
   return retro_atomic_load_acquire_int(&libretro_session_is_on) != 0;
}

/* Who joined a netplay session draws the picture with other settings than the host, so what the
 * game reads of it can differ: he is told when it reads any. */
enum
{
   LIBRETRO_PICTURE_SAME = 0,
   LIBRETRO_PICTURE_DIFFERS,
   LIBRETRO_PICTURE_DIFFERS_AND_READ
};
extern retro_atomic_int_t libretro_picture;

/* Any thread: the game is given something of the picture */
static INLINE void libretro_picture_is_read(void)
{
   if (retro_atomic_load_relaxed_int(&libretro_picture) == LIBRETRO_PICTURE_DIFFERS)
      retro_atomic_store_release_int(&libretro_picture, LIBRETRO_PICTURE_DIFFERS_AND_READ);
}

#define LIBRETRO_GBPLAYER_SUBSYSTEM 0x101

#define LIBRETRO_MAX_ACTIVE_MICROPHONES 4

extern struct retro_microphone_interface libretro_microphone_interface;
extern bool libretro_has_microphone_support;
extern bool libretro_gc_mic_button[4];
/* Open emulated USB microphones, polled by the frontend thread inside
 * libretro_microphone_poll_gate; the emulation thread adds and removes them. */
extern retro_atomic_ptr_t libretro_active_microphones[LIBRETRO_MAX_ACTIVE_MICROPHONES];
extern call_gate_t libretro_microphone_poll_gate;

RETRO_END_DECLS

#endif
