/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HELD_LOG_H
#define CORE_HELD_LOG_H

/* What changes outside the savestates of a frontend that runs ahead (VideoCommon/HeldStates.h):
 * files of the host's, and memory too large to go into each. They stay where they are, and here is
 * how to take back each change since the oldest state that can still be gone back to. Loading a
 * state takes back those from after it, the newest first.
 *
 * A frontend that runs ahead with states it does not say it is done with has one at a time: the
 * last that was made, until it is loaded or held_logs_forget_unheld.
 *
 * The thread's that changes them, or the one's that loads a state while that waits. */

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/HeldStates.h"

RETRO_BEGIN_DECLS

struct held_change;
struct pointer_wrap;

typedef struct held_log_ops
{
   /* Takes the change back, once at most: what it takes can be used up. That is a change as well,
    * which a state from after both goes back over, so one is added for it where held_log_is_on. */
   void (*undo)(void *user, void *change);
   /* What it has besides its own memory; may be NULL */
   void (*forget)(void *user, void *change);
} held_log_ops_t;

/* Zeroed, but for ops and user, to start with */
typedef struct held_log
{
   const held_log_ops_t *ops;
   void *user;
   struct held_change *oldest;
   struct held_change *newest;
   /* A span of time that ends with each state that is made or loaded, numbered from 1; all logs
    * count together, so that one made after a state has none from before it */
   u64 era;
   u64 state_eras[HELD_STATES]; /* the first after each */
   u64 unheld_era;              /* the same for a state that is not held, or 0 */
   u32 unheld_time;             /* when that was: all before the last time are forgotten */
   struct held_change *undoing; /* while one is taken back */
   bool is_off;                 /* while they are taken back for good */
} held_log_t;

/* Whether a change has to be added */
bool held_log_is_on(const held_log_t *log);
/* Before it is made: size bytes for how to take it back, not initialized. NULL where there is no
 * memory, or it does not have to be. */
void *held_log_add(held_log_t *log, size_t size);
/* Takes the newest back out, where the change was not made after all */
void held_log_drop_newest(held_log_t *log);
/* A held state's part, which is all there is to it. False where nothing had to be taken back. */
bool held_log_do_state(held_log_t *log, struct pointer_wrap *p);
void held_log_free(held_log_t *log);
/* No log takes back what it has for a state that is not held: the game went on from there. Between
 * fields. */
void held_logs_forget_unheld(void);

RETRO_END_DECLS

#endif
