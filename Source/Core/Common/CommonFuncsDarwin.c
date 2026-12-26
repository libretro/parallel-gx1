/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/CommonFuncs.h"

#include <stdio.h>
#include <sys/types.h>
#include <sys/sysctl.h>

common_macos_version_t common_get_macos_version(void)
{
   common_macos_version_t version = {0, 0, 0};
   char text[32] = "";
   size_t size = sizeof(text) - 1;
   int parts[3] = {0, 0, 0};
   if (sysctlbyname("kern.osproductversion", text, &size, NULL, 0) == 0)
      sscanf(text, "%d.%d.%d", &parts[0], &parts[1], &parts[2]);
   version.major = parts[0];
   version.minor = parts[1];
   version.patch = parts[2];
   return version;
}
