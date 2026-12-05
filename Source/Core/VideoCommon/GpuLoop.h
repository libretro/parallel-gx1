/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef GPU_LOOP_H
#define GPU_LOOP_H

#include <stdint.h>

#include <retro_atomic.h>
#include <retro_common_api.h>
#include <rthreads/retro_eventcount.h>

RETRO_BEGIN_DECLS

/* The loop the thread that runs the GPU sits in: it runs a step whenever
 * it is signalled, and parks on an eventcount when a step that followed
 * the last signal found nothing to do. Nothing in it is a lock, and
 * nothing waits on a clock but the wedge guard the caller asks for.
 *
 * One thread runs the loop at a time. Any thread signals it, ends it, or
 * waits for it to have run dry; a loop that is not armed counts as dry,
 * so nobody waits for a run nobody is going to make.
 *
 *   signal   work was signalled and no step has started since
 *   dry      the last step started after the last signal it saw and
 *            found nothing; with no signal up, the loop has caught up
 *   end      the run is to return
 *   armed    a run is going, or one is due: waiters wait for it
 */
typedef struct gpu_loop
{
   retro_atomic_int_t armed;
   retro_atomic_int_t arming;
   retro_atomic_int_t signal;
   retro_atomic_int_t dry;
   retro_atomic_int_t end;
   retro_atomic_int_t in_run;
   retro_eventcount_t work;   /* the loop parks here */
   retro_eventcount_t caught; /* those waiting for it to catch up park here */
   int timed_out;             /* the thread that runs it: the last run's */
} gpu_loop_t;

void gpu_loop_init(gpu_loop_t *loop);
void gpu_loop_free(gpu_loop_t *loop);

/* A run is due: waiters wait for it from here. Any thread; a run arms
 * itself. */
void gpu_loop_arm(gpu_loop_t *loop);

/* Runs step until gpu_loop_end, once at least, parking while there is nothing to do.
 * wedge_us not 0: a park that long with no signal ends the run too, and
 * gpu_loop_timed_out says so after; a guard, never a pace. */
void gpu_loop_run(gpu_loop_t *loop, void (*step)(void *user), void *user,
      int64_t wedge_us);
int gpu_loop_timed_out(const gpu_loop_t *loop);

/* There is work: at least one step starts after this. Never waits. */
void gpu_loop_signal(gpu_loop_t *loop);

/* The run returns after the step it is in, if one is armed. Never waits;
 * a step may call it. */
void gpu_loop_end(gpu_loop_t *loop);

/* Armed and not asked to end. */
int gpu_loop_running(const gpu_loop_t *loop);

/* Nothing signalled is left undone, or no run is armed. */
int gpu_loop_caught_up(const gpu_loop_t *loop);

/* Until the loop has caught up. */
void gpu_loop_wait(gpu_loop_t *loop);

/* Until done says so: asked again each time the loop runs dry, is armed
 * or returns, and on gpu_loop_notify. */
void gpu_loop_wait_until(gpu_loop_t *loop, int (*done)(void *user), void *user);
void gpu_loop_notify(gpu_loop_t *loop);

/* For the end of everything: a loop armed that no thread runs is let go,
 * one that runs is ended and waited for. */
void gpu_loop_give_up(gpu_loop_t *loop);

RETRO_END_DECLS

#endif
