/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/MsgHandler.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include <retro_atomic.h>

#ifdef _WIN32
#include <windows.h>
#endif
#ifdef _MSC_VER
#include <compat/msvc.h>
#endif

/* Default non library dependent panic alert */
static bool default_msg_handler(const char *caption, const char *text, bool yes_no, int style)
{
#ifdef _WIN32
   wchar_t wide_text[1024];
   wchar_t wide_caption[32];
   UINT window_style = MB_ICONINFORMATION;
   if (style == COMMON_MSG_QUESTION)
      window_style = MB_ICONQUESTION;
   if (style == COMMON_MSG_WARNING)
      window_style = MB_ICONWARNING;

   if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, wide_text, 1024))
      wide_text[0] = 0;
   if (!MultiByteToWideChar(CP_UTF8, 0, caption, -1, wide_caption, 32))
      wide_caption[0] = 0;
   return IDYES == MessageBoxW(NULL, wide_text, wide_caption,
         window_style | (yes_no ? MB_YESNO : MB_OK));
#else
   (void)caption;
   (void)yes_no;
   (void)style;
   fprintf(stderr, "%s\n", text);

   /* Return no to any question (which will in general crash the emulator) */
   return false;
#endif
}

static common_msg_alert_handler_t s_msg_handler = default_msg_handler;
/* Any thread alerts, and the settings change them on the frontend's */
static retro_atomic_int_t s_alert_disabled;
static retro_atomic_int_t s_abort_on_panic_alert;

static const char *get_caption(int style)
{
   switch (style)
   {
      case COMMON_MSG_INFORMATION:
         return "Information";
      case COMMON_MSG_QUESTION:
         return "Question";
      case COMMON_MSG_WARNING:
         return "Warning";
      case COMMON_MSG_CRITICAL:
         return "Critical";
      default:
         break;
   }
   return "Unhandled caption";
}

static int get_message_alert_log_level(int style)
{
   switch (style)
   {
      case COMMON_MSG_CRITICAL:
         return COMMON_LOG_LERROR;
      case COMMON_MSG_WARNING:
         return COMMON_LOG_LWARNING;
      default:
         break;
   }
   return COMMON_LOG_LINFO;
}

void common_register_msg_alert_handler(common_msg_alert_handler_t handler)
{
   s_msg_handler = handler;
}

void common_set_enable_alert(bool enable)
{
   retro_atomic_store_relaxed_int(&s_alert_disabled, !enable);
}

void common_set_abort_on_panic_alert(bool should_abort)
{
   retro_atomic_store_relaxed_int(&s_abort_on_panic_alert, should_abort);
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   char message[1024];
   const char *caption = get_caption(style);
   va_list ap;

   va_start(ap, format);
   vsnprintf(message, sizeof(message), format, ap);
   va_end(ap);

   /* logged at the caller's file and line */
   common_log(get_message_alert_log_level(style), log_type, file, line, "%s: %s", caption,
         message);

   /* Panic alerts. */
   if (style == COMMON_MSG_WARNING
         && retro_atomic_load_relaxed_int(&s_abort_on_panic_alert))
      abort();

   /* Don't ignore questions, especially AskYesNo, PanicYesNo could be ignored */
   if (s_msg_handler &&
         (!retro_atomic_load_relaxed_int(&s_alert_disabled) || style == COMMON_MSG_QUESTION
               || style == COMMON_MSG_CRITICAL))
      return s_msg_handler(caption, message, yes_no, style);

   return true;
}
