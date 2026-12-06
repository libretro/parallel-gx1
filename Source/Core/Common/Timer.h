/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_TIMER_H
#define COMMON_TIMER_H

#include <stdint.h>

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A stopwatch in milliseconds of the frontend's time: the frame clock, not the host's */
typedef struct common_timer
{
   uint64_t start_ms;
   uint64_t end_ms;
   bool running;
} common_timer_t;

uint64_t common_timer_now_ms(void);

void common_timer_start(common_timer_t *timer);
void common_timer_stop(common_timer_t *timer);
/* Up to now while running; 0 if never started */
uint64_t common_timer_elapsed_ms(const common_timer_t *timer);

/* The host's local time, in seconds since the Unix epoch */
uint64_t common_local_time_since_1970(void);
/* The host's wall clock: microseconds since the Unix epoch, UTC */
uint64_t common_wall_clock_us(void);

#ifdef __cplusplus
}
#endif

#endif
