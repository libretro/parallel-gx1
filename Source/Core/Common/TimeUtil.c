/* Copyright 2024 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
/* localtime_r and gmtime_r */
#define _POSIX_C_SOURCE 200112L
#endif

#include "Common/TimeUtil.h"

#include <errno.h>
#include <string.h>

#include "Common/Logging/LogC.h"

bool common_local_time(time_t t, struct tm *local_time)
{
#ifdef _WIN32
   if (localtime_s(local_time, &t) != 0)
#else
   if (!localtime_r(&t, local_time))
#endif
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
            "Failed to convert time to local time: %s", strerror(errno));
      return false;
   }
   return true;
}

bool common_gm_time(time_t t, struct tm *out)
{
#ifdef _WIN32
   return gmtime_s(out, &t) == 0;
#else
   return gmtime_r(&t, out) != NULL;
#endif
}
