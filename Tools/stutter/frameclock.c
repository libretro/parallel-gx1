/* frameclock: the frame clock (Common/FrameClock.c) on its own, with threads
 * that wait for frames.
 *
 *    frameclock [seed] [frames]
 *
 * Each thread waits for a frame, near or far, in one of the two ways there
 * are, and is gone from its wait only once that has come. The clock goes on to
 * the next frame while they are on their way into their waits; now and then
 * all of them are woken for nothing. After each frame, whoever waited for it
 * has to be out of its wait, or its thread was not woken: that is a failure
 * after 20 seconds. Then one thread waits for frames far apart, and must have
 * been woken once for each.
 *
 * frameclock.sh builds and runs it. C89, on Linux, macOS and Windows. */

#include <stdio.h>
#include <stdlib.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/FrameClock.h"

#define THREADS 6

typedef struct waiter
{
   sthread_t *thread;
   unsigned seed;
   unsigned farthest;
   /* the frame it waits for, or is about to */
   retro_atomic_64_t target;
   /* how often it slept */
   retro_atomic_int_t sleeps;
   retro_atomic_int_t waits;
} waiter_t;

static waiter_t waiters[THREADS];
static retro_atomic_int_t is_running;
static retro_eventcount_t is_out;

static unsigned any(unsigned *seed)
{
   *seed = *seed * 1103515245u + 12345u;
   return *seed >> 16;
}

static void fail(const char *what)
{
   printf("FAIL: %s, at frame %lu\n", what, (unsigned long)frame_clock_now());
   exit(1);
}

static void wait_for_frames(void *user)
{
   waiter_t *const w = (waiter_t*)user;
   while (retro_atomic_load_acquire_int(&is_running))
   {
      const uint64_t target = frame_clock_now() + 1 + any(&w->seed) % w->farthest;
      retro_atomic_store_release_64(&w->target, (int64_t)target);
      retro_eventcount_notify(&is_out);
      if (any(&w->seed) & 1)
      {
         if (!frame_clock_wait_until(target, &is_running))
            break;
      }
      else
      {
         while (frame_clock_now() < target && retro_atomic_load_acquire_int(&is_running))
         {
            const int key = frame_clock_prepare_wait(target);
            if (frame_clock_now() >= target || !retro_atomic_load_acquire_int(&is_running))
               frame_clock_cancel_wait();
            else
            {
               frame_clock_commit_wait(key);
               retro_atomic_fetch_add_int(&w->sleeps, 1);
            }
         }
      }
      if (retro_atomic_load_acquire_int(&is_running) && frame_clock_now() < target)
         fail("a wait ended before its frame");
      retro_atomic_fetch_add_int(&w->waits, 1);
   }
}

static int are_all_out(int count, uint64_t frame)
{
   int i;
   for (i = 0; i < count; i++)
   {
      if ((uint64_t)retro_atomic_load_acquire_64(&waiters[i].target) <= frame)
         return 0;
   }
   return 1;
}

/* Those that waited for this frame wait for another one */
static void check_frame(int count)
{
   const uint64_t frame = frame_clock_now();
   while (!are_all_out(count, frame))
   {
      const int key = retro_eventcount_prepare_wait(&is_out);
      if (are_all_out(count, frame))
         retro_eventcount_cancel_wait(&is_out);
      else if (!retro_eventcount_commit_wait_timeout(&is_out, key, 20000000)
            && !are_all_out(count, frame))
         fail("a thread was not woken");
   }
}

static void start(int count, unsigned seed, unsigned farthest)
{
   int i;
   retro_atomic_store_release_int(&is_running, 1);
   for (i = 0; i < count; i++)
   {
      waiters[i].seed     = seed * 7919u + (unsigned)i * 104729u;
      waiters[i].farthest = farthest;
      retro_atomic_store_release_64(&waiters[i].target, 0);
      retro_atomic_store_release_int(&waiters[i].sleeps, 0);
      retro_atomic_store_release_int(&waiters[i].waits, 0);
      waiters[i].thread = sthread_create(wait_for_frames, &waiters[i]);
   }
}

static void stop(int count)
{
   int i;
   retro_atomic_store_release_int(&is_running, 0);
   frame_clock_wake_all();
   for (i = 0; i < count; i++)
      sthread_join(waiters[i].thread);
}

int main(int argc, char **argv)
{
   unsigned seed         = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
   const unsigned frames = argc > 2 ? (unsigned)atoi(argv[2]) : 40000;
   unsigned long waits   = 0;
   unsigned i;
   int sleeps, waited;

   retro_eventcount_init(&is_out);
   retro_atomic_int_init(&is_running, 0);
   for (i = 0; i < THREADS; i++)
   {
      retro_atomic_64_init(&waiters[i].target, 0);
      retro_atomic_int_init(&waiters[i].sleeps, 0);
      retro_atomic_int_init(&waiters[i].waits, 0);
   }

   start(THREADS, seed, 4);
   for (i = 0; i < frames; i++)
   {
      if (any(&seed) % 16 == 0)
         frame_clock_wake_all();
      frame_clock_advance(16667);
      /* several at once too */
      if (any(&seed) % 4)
         check_frame(THREADS);
   }
   check_frame(THREADS);
   stop(THREADS);
   for (i = 0; i < THREADS; i++)
      waits += (unsigned long)retro_atomic_load_acquire_int(&waiters[i].waits);

   /* alone: no frame but its own wakes it */
   start(1, seed, 200);
   for (i = 0; i < frames; i++)
   {
      frame_clock_advance(16667);
      check_frame(1);
   }
   stop(1);
   sleeps = retro_atomic_load_acquire_int(&waiters[0].sleeps);
   waited = retro_atomic_load_acquire_int(&waiters[0].waits);
   /* the stop, and one the frame before the thread asked for its own may have been in */
   if (sleeps > waited + 2)
      fail("a thread is woken for frames it does not wait for");

   printf("PASS: seed %s, %lu waits, then %d with %d sleeps\n", argc > 1 ? argv[1] : "1", waits,
         waited, sleeps);
   retro_eventcount_free(&is_out);
   return 0;
}
