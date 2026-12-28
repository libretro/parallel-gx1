/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/AsyncRequests.h"

#include <string.h>

#include <retro_atomic.h>
#include <retro_waitable_spsc.h>
#include <rthreads/retro_eventcount.h>

typedef struct async_request
{
   async_request_fn fn;
   void *data;
   /* set by a blocking request: its caller waits on it */
   retro_atomic_int_t *done;
} async_request_t;

/* At most ASYNC_QUEUE_REQUESTS wait in the ring and one runs, so a slot comes round again only
 * once the request built in it is done. */
#define ASYNC_QUEUE_REQUESTS 1024
#define ASYNC_SLOT_COUNT 2048
#define ASYNC_SLOT_PAYLOAD 40

typedef struct async_slot
{
   async_request_t request;
   union
   {
      unsigned long long align;
      double align_double;
      void *align_pointer;
      unsigned char bytes[ASYNC_SLOT_PAYLOAD];
   } payload;
} async_slot_t;

static async_slot_t s_slots[ASYNC_SLOT_COUNT];
static unsigned s_next_slot;
static retro_waitable_spsc_t s_queue;
static retro_eventcount_t s_completed;
static bool s_passthrough = true;
static void (*s_before_pull)(void);
static void (*s_after_submit)(void);

void async_requests_init(void)
{
   s_next_slot = 0;
   s_passthrough = true;
   retro_waitable_spsc_init(&s_queue, ASYNC_QUEUE_REQUESTS * sizeof(async_request_t*));
   retro_eventcount_init(&s_completed);
}

void async_requests_free(void)
{
   retro_eventcount_free(&s_completed);
   retro_waitable_spsc_free(&s_queue);
}

void async_requests_set_hooks(void (*before_pull)(void), void (*after_submit)(void))
{
   s_before_pull = before_pull;
   s_after_submit = after_submit;
}

void async_requests_pull(void)
{
   async_request_t *request;

   if (retro_spsc_read_avail(&s_queue.queue) < sizeof(async_request_t*))
      return;

   /* there is something: what was drawn so far goes first, for the request to see it */
   if (s_before_pull)
      s_before_pull();

   while (retro_waitable_spsc_read(&s_queue, &request, sizeof(request)) == sizeof(request))
   {
      retro_atomic_int_t *const done = request->done;
      request->fn(request->data);
      if (done)
      {
         /* the caller owns the request again from here on */
         retro_atomic_store_release_int(done, 1);
         retro_eventcount_notify(&s_completed);
      }
   }
}

static void async_requests_submit(async_request_t *request)
{
   /* waits only when the video thread is ASYNC_QUEUE_REQUESTS requests behind */
   while (!retro_waitable_spsc_wait_writable(&s_queue, sizeof(request), 1000000))
   {
   }
   retro_waitable_spsc_write(&s_queue, &request, sizeof(request));

   if (s_after_submit)
      s_after_submit();
}

void async_requests_push(async_request_fn fn, const void *payload, size_t size)
{
   async_slot_t *slot;

   if (s_passthrough)
   {
      fn((void*)payload);
      return;
   }
   slot = &s_slots[s_next_slot & (ASYNC_SLOT_COUNT - 1)];
   s_next_slot++;
   if (size)
      memcpy(slot->payload.bytes, payload, size);
   slot->request.fn = fn;
   slot->request.data = slot->payload.bytes;
   slot->request.done = NULL;
   async_requests_submit(&slot->request);
}

void async_requests_push_blocking(async_request_fn fn, void *user)
{
   retro_atomic_int_t done;
   async_request_t request;

   if (s_passthrough)
   {
      /* what it reads has what was drawn so far in it, as in async_requests_pull */
      if (s_before_pull)
         s_before_pull();
      fn(user);
      return;
   }
   retro_atomic_int_init(&done, 0);
   request.fn = fn;
   request.data = user;
   request.done = &done;
   async_requests_submit(&request);

   while (!retro_atomic_load_acquire_int(&done))
   {
      const int key = retro_eventcount_prepare_wait(&s_completed);
      if (retro_atomic_load_acquire_int(&done))
      {
         retro_eventcount_cancel_wait(&s_completed);
         break;
      }
      retro_eventcount_commit_wait(&s_completed, key);
   }
}

void async_requests_set_passthrough(bool enable)
{
   s_passthrough = enable;
}
