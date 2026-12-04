/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_ASYNC_REQUESTS_H
#define VIDEOCOMMON_ASYNC_REQUESTS_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Requests from the CPU thread to the video thread. The CPU thread is the only producer and the
 * video thread the only consumer, so the requests travel through a lock-free SPSC ring as
 * pointers: a blocking request lives on the caller's stack, and one that does not is built in a
 * slot taken in turn, so nothing is allocated. In passthrough, while one thread is both, a
 * request runs where it is made. */

typedef void (*async_request_fn)(void* data);

/* With the core, before anything else here, and gone with it */
void async_requests_init(void);
void async_requests_free(void);

/* Called by the video thread before it runs what it took, and by the CPU thread after it made
 * a request, to wake the video thread */
void async_requests_set_hooks(void (*before_pull)(void), void (*after_submit)(void));

/* The video thread: runs what was asked */
void async_requests_pull(void);

/* The CPU thread: runs fn on a copy of the size bytes at payload, without waiting for it */
void async_requests_push(async_request_fn fn, const void* payload, size_t size);

/* The CPU thread: runs fn(user) and waits for it to return; fn hands back any result through
 * user */
void async_requests_push_blocking(async_request_fn fn, void* user);

/* Only while the threads are being set up */
void async_requests_set_passthrough(bool enable);

RETRO_END_DECLS

#endif
