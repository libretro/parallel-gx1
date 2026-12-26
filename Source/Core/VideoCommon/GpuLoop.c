/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/GpuLoop.h"

void gpu_loop_init(gpu_loop_t *loop)
{
   retro_atomic_int_init(&loop->armed, 0);
   retro_atomic_int_init(&loop->arming, 0);
   retro_atomic_int_init(&loop->signal, 0);
   retro_atomic_int_init(&loop->dry, 1);
   retro_atomic_int_init(&loop->end, 0);
   retro_atomic_int_init(&loop->in_run, 0);
   retro_eventcount_init(&loop->work);
   retro_eventcount_init(&loop->caught);
   loop->timed_out = 0;
}

void gpu_loop_free(gpu_loop_t *loop)
{
   retro_eventcount_free(&loop->work);
   retro_eventcount_free(&loop->caught);
}

void gpu_loop_arm(gpu_loop_t *loop)
{
   if (retro_atomic_load_acquire_int(&loop->armed))
      return;
   if (!retro_atomic_cas_int(&loop->arming, 0, 1))
   {
      /* another thread is arming it, a few stores: it notifies when done */
      for (;;)
      {
         const int key = retro_eventcount_prepare_wait(&loop->caught);
         if (!retro_atomic_load_acquire_int(&loop->arming))
         {
            retro_eventcount_cancel_wait(&loop->caught);
            return;
         }
         retro_eventcount_commit_wait(&loop->caught, key);
      }
   }
   if (!retro_atomic_load_acquire_int(&loop->armed))
   {
      /* the step runs once with nothing signalled, and until it has,
       * the loop has not caught up */
      retro_atomic_store_release_int(&loop->end, 0);
      retro_atomic_store_release_int(&loop->dry, 0);
      retro_atomic_store_release_int(&loop->signal, 1);
      retro_atomic_store_release_int(&loop->armed, 1);
   }
   retro_atomic_store_release_int(&loop->arming, 0);
   retro_eventcount_notify(&loop->caught);
}

void gpu_loop_run(gpu_loop_t *loop, void (*step)(void *user), void *user,
      int64_t wedge_us)
{
   gpu_loop_arm(loop);
   loop->timed_out = 0;
   retro_atomic_store_release_int(&loop->in_run, 1);

   /* a step at least: a run armed ahead of it may be asked to end before it starts */
   do
   {
      int key;

      /* dry goes down before the signal is taken: with the two read
       * together, a waiter never sees a signal taken and its work not
       * yet looked for */
      retro_atomic_store_release_int(&loop->dry, 0);
      retro_atomic_exchange_int(&loop->signal, 0);
      step(user);
      if (retro_atomic_load_seq_cst_int(&loop->signal))
         continue;
      retro_atomic_store_release_int(&loop->dry, 1);
      retro_eventcount_notify(&loop->caught);

      /* park until there is work or the run is to return: check, prepare
       * the wait, check again, commit */
      key = retro_eventcount_prepare_wait(&loop->work);
      if (retro_atomic_load_seq_cst_int(&loop->signal) ||
            retro_atomic_load_acquire_int(&loop->end))
         retro_eventcount_cancel_wait(&loop->work);
      else if (!wedge_us)
         retro_eventcount_commit_wait(&loop->work, key);
      else if (!retro_eventcount_commit_wait_timeout(&loop->work, key, wedge_us))
      {
         loop->timed_out = 1;
         break;
      }
   } while (!retro_atomic_load_acquire_int(&loop->end));

   /* not armed: caught up for everyone, until the next run is due */
   retro_atomic_store_release_int(&loop->in_run, 0);
   retro_atomic_store_release_int(&loop->dry, 1);
   retro_atomic_exchange_int(&loop->signal, 0);
   retro_atomic_store_release_int(&loop->armed, 0);
   retro_eventcount_notify(&loop->caught);
}

int gpu_loop_timed_out(const gpu_loop_t *loop)
{
   return loop->timed_out;
}

void gpu_loop_signal(gpu_loop_t *loop)
{
   /* signalled already and no step has started since: the common case */
   if (retro_atomic_load_seq_cst_int(&loop->signal))
      return;
   retro_atomic_exchange_int(&loop->signal, 1);
   retro_eventcount_notify(&loop->work);
}

void gpu_loop_end(gpu_loop_t *loop)
{
   if (!retro_atomic_load_acquire_int(&loop->armed))
      return;
   retro_atomic_exchange_int(&loop->end, 1);
   retro_eventcount_notify(&loop->work);
}

int gpu_loop_running(const gpu_loop_t *loop)
{
   return retro_atomic_load_acquire_int(&loop->armed) &&
          !retro_atomic_load_acquire_int(&loop->end);
}

int gpu_loop_caught_up(const gpu_loop_t *loop)
{
   if (!retro_atomic_load_acquire_int(&loop->armed))
      return 1;
   /* the signal first: a step that takes it has put dry down before */
   return !retro_atomic_load_seq_cst_int((retro_atomic_int_t*)&loop->signal)
         && retro_atomic_load_seq_cst_int((retro_atomic_int_t*)&loop->dry);
}

void gpu_loop_wait(gpu_loop_t *loop)
{
   while (!gpu_loop_caught_up(loop))
   {
      const int key = retro_eventcount_prepare_wait(&loop->caught);
      if (gpu_loop_caught_up(loop))
      {
         retro_eventcount_cancel_wait(&loop->caught);
         break;
      }
      retro_eventcount_commit_wait(&loop->caught, key);
   }
}

void gpu_loop_wait_until(gpu_loop_t *loop, int (*done)(void *user), void *user)
{
   while (!done(user))
   {
      const int key = retro_eventcount_prepare_wait(&loop->caught);
      if (done(user))
      {
         retro_eventcount_cancel_wait(&loop->caught);
         break;
      }
      retro_eventcount_commit_wait(&loop->caught, key);
   }
}

void gpu_loop_notify(gpu_loop_t *loop)
{
   retro_eventcount_notify(&loop->caught);
}

void gpu_loop_give_up(gpu_loop_t *loop)
{
   if (!retro_atomic_load_acquire_int(&loop->armed))
      return;
   retro_atomic_exchange_int(&loop->end, 1);
   retro_eventcount_notify(&loop->work);
   if (!retro_atomic_load_acquire_int(&loop->in_run))
   {
      /* armed and never run: nobody is coming to run it */
      retro_atomic_store_release_int(&loop->dry, 1);
      retro_atomic_store_release_int(&loop->armed, 0);
      retro_eventcount_notify(&loop->caught);
      return;
   }
   gpu_loop_wait(loop);
}
