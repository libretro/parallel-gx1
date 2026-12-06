/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_HRWRAP_H
#define COMMON_HRWRAP_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An HRESULT as text, "message (0x........)", returned whole: C++ callers pass
 * common_hr_text(hr).text to a printf-style log or alert; C callers keep the struct in a
 * local first. */
typedef struct common_hresult_text
{
   char text[384];
} common_hresult_text_t;

common_hresult_text_t common_hr_text(HRESULT hr);

#ifdef __cplusplus
}
#endif

#endif
