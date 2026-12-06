/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Timer.h"

#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/time.h>
#endif

#include "Common/FrameClock.h"

/* Elapsed time is the frontend's: the frame clock, not the host's. */
uint64_t common_timer_now_ms(void)
{
   return frame_clock_time_us() / 1000;
}

void common_timer_start(common_timer_t *timer)
{
   timer->start_ms = common_timer_now_ms();
   timer->end_ms   = 0;
   timer->running  = true;
}

void common_timer_stop(common_timer_t *timer)
{
   timer->end_ms  = common_timer_now_ms();
   timer->running = false;
}

uint64_t common_timer_elapsed_ms(const common_timer_t *timer)
{
   const uint64_t end = timer->running ? common_timer_now_ms() : timer->end_ms;
   /* Can handle up to 1 rollover event (underflow produces correct result)
    * If started never, will return 0 */
   return end - timer->start_ms;
}

uint64_t common_local_time_since_1970(void)
{
   time_t sys_time, tz_diff, tz_dst;
   struct tm *gm_time;
   time(&sys_time);
   gm_time = localtime(&sys_time);

   /* Account for DST where needed */
   if (gm_time->tm_isdst == 1)
      tz_dst = 3600;
   else
      tz_dst = 0;

   /* Lazy way to get local time in sec */
   gm_time = gmtime(&sys_time);
   tz_diff = sys_time - mktime(gm_time);

   return (uint64_t)(sys_time + tz_diff + tz_dst);
}

uint64_t common_wall_clock_us(void)
{
#ifdef _WIN32
   FILETIME ft;
   uint64_t ticks;
   GetSystemTimeAsFileTime(&ft);
   ticks = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
   /* 100 ns ticks since 1601-01-01 */
   return (ticks - 116444736000000000ULL) / 10;
#else
   struct timeval tv;
   gettimeofday(&tv, NULL);
   return (uint64_t)tv.tv_sec * 1000000 + (uint64_t)tv.tv_usec;
#endif
}
