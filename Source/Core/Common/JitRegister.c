/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/JitRegister.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _MSC_VER
#include <compat/msvc.h>
#endif

#include "Common/RFile.h"

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

static RFILE *s_perf_map_file;
static bool s_is_enabled = false;

void common_jit_register_init(const char *perf_dir)
{
   const bool has_dir = perf_dir && perf_dir[0];
   if (has_dir || getenv("PERF_BUILDID_DIR"))
   {
      char filename[1024];
      snprintf(filename, sizeof(filename), "%s/perf-%d.map", has_dir ? perf_dir : "/tmp",
            (int)getpid());
      rfile_close(s_perf_map_file);
      s_perf_map_file = rfile_open(filename, "w");
      if (s_perf_map_file)
         s_is_enabled = true;
   }
}

void common_jit_register_shutdown(void)
{
   rfile_close(s_perf_map_file);
   s_perf_map_file = NULL;

   s_is_enabled = false;
}

bool common_jit_register_is_enabled(void)
{
   return s_is_enabled;
}

void common_jit_register(const void *start, const void *end, const char *format, ...)
{
   char entry[512];
   int len;
   int name_len;
   va_list args;

   /* Linux perf /tmp/perf-$pid.map: */
   if (!s_is_enabled || !s_perf_map_file)
      return;

   len = snprintf(entry, sizeof(entry), "%" PRIxPTR " %x ", (uintptr_t)start,
         (unsigned)((const char*)end - (const char*)start));
   if (len < 0 || len >= (int)sizeof(entry) - 1)
      return;
   va_start(args, format);
   name_len = vsnprintf(entry + len, sizeof(entry) - len - 1, format, args);
   va_end(args);
   if (name_len < 0)
      return;
   len += name_len;
   if (len > (int)sizeof(entry) - 2)
      len = (int)sizeof(entry) - 2;
   entry[len++] = '\n';
   rfile_write(s_perf_map_file, entry, len);
}
