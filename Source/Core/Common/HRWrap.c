/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/HRWrap.h"

#include <stdio.h>

#ifdef _MSC_VER
#include <compat/msvc.h>
#endif

common_hresult_text_t common_hr_text(HRESULT hr)
{
   common_hresult_text_t out;
   char message[256];
   DWORD len = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
         (DWORD)hr, 0, message, sizeof(message), NULL);
   while (len && (message[len - 1] == '\r' || message[len - 1] == '\n' || message[len - 1] == ' '))
      message[--len] = '\0';
   snprintf(out.text, sizeof(out.text), "%s (%#010x)", len ? message : "Unknown error",
         (unsigned)hr);
   return out;
}
