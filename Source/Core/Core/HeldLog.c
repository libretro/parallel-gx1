/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HeldLog.h"

#include <stdlib.h>
#include <string.h>

#include "Common/PointerWrap.h"

typedef struct held_change
{
   struct held_change *older;
   struct held_change *newer;
   /* The one that this took back, and the one that took this back */
   struct held_change *undone;
   struct held_change *undone_by;
   u64 era;
   bool is_used_up;
   union
   {
      double align_double;
      void *align_pointer;
      u64 align;
   } data[1]; /* and on */
} held_change_t;

static u64 s_last_era;
static u32 s_unheld_time;

static u64 unheld_era(const held_log_t *log)
{
   return log->unheld_time == s_unheld_time ? log->unheld_era : 0;
}

/* The first era a state can go back to, past the current one where none can */
static u64 oldest_era(const held_log_t *log)
{
   u64 oldest       = log->era + 1;
   const u64 unheld = unheld_era(log);
   u32 i;
   if (unheld && unheld < oldest)
      oldest = unheld;
   for (i = 0; i < HELD_STATES; i++)
   {
      if (log->state_eras[i] && log->state_eras[i] < oldest && held_state_is_there(i))
         oldest = log->state_eras[i];
   }
   return oldest;
}

static void take_out(held_log_t *log, held_change_t *change)
{
   if (change->older)
      change->older->newer = change->newer;
   else
      log->oldest = change->newer;
   if (change->newer)
      change->newer->older = change->older;
   else
      log->newest = change->older;
   if (change->undone)
      change->undone->undone_by = NULL;
   if (change->undone_by)
      change->undone_by->undone = NULL;
   if (log->ops->forget)
      log->ops->forget(log->user, change->data);
   free(change);
}

static void new_era(held_log_t *log)
{
   u64 oldest;
   log->era = ++s_last_era;
   oldest = oldest_era(log);
   while (log->oldest && log->oldest->era < oldest)
      take_out(log, log->oldest);
}

bool held_log_is_on(const held_log_t *log)
{
   return log->era && !log->is_off && oldest_era(log) <= log->era;
}

void *held_log_add(held_log_t *log, size_t size)
{
   held_change_t *change;
   if (!held_log_is_on(log))
      return NULL;
   change = (held_change_t*)malloc(offsetof(held_change_t, data) + size);
   if (!change)
      return NULL;
   change->is_used_up = false;
   change->era        = log->era;
   change->undone_by  = NULL;
   change->undone     = log->undoing;
   change->newer      = NULL;
   change->older      = log->newest;
   if (log->undoing)
      log->undoing->undone_by = change;
   if (log->newest)
      log->newest->newer = change;
   else
      log->oldest = change;
   log->newest = change;
   return change->data;
}

void held_log_drop_newest(held_log_t *log)
{
   if (log->newest)
      take_out(log, log->newest);
}

/* Whether it is to be taken back on the way to an era: one that was already is not, and neither is
 * what took back one from since then, as the two come to nothing */
static bool is_to_undo(const held_change_t *change, u64 era)
{
   bool is_odd = false;
   if (change->is_used_up)
      return false;
   for (; change && change->era >= era; change = change->undone)
      is_odd = !is_odd;
   return is_odd;
}

static void undo(held_log_t *log, held_change_t *change)
{
   log->undoing = change;
   log->ops->undo(log->user, change->data);
   log->undoing       = NULL;
   change->is_used_up = true;
}

/* Whether no state needs what is taken back on the way to an era: none from after it, and none
 * from before a change that is made again by it */
static bool is_for_good(const held_log_t *log, u64 era)
{
   const held_change_t *change;
   u32 i;
   for (i = 0; i < HELD_STATES; i++)
   {
      if (log->state_eras[i] > era && held_state_is_there(i))
         return false;
   }
   for (change = log->newest; change && change->era >= era; change = change->older)
   {
      if (change->undone && change->undone->era < era)
         return false;
   }
   return true;
}

static bool go_back(held_log_t *log, u64 era)
{
   held_change_t *change;
   bool is_undone = false;

   /* it is loaded once at most */
   if (unheld_era(log) >= era)
      log->unheld_era = 0;
   if (is_for_good(log, era))
   {
      log->is_off = true;
      while (log->newest && log->newest->era >= era)
      {
         if (is_to_undo(log->newest, era))
         {
            undo(log, log->newest);
            is_undone = true;
         }
         take_out(log, log->newest);
      }
      log->is_off = false;
      new_era(log);
      return is_undone;
   }

   new_era(log);
   /* those that are added are past the newest there is */
   for (change = log->newest; change && change->era >= era; change = change->older)
   {
      if (is_to_undo(change, era))
      {
         undo(log, change);
         is_undone = true;
      }
   }
   return is_undone;
}

bool held_log_do_state(held_log_t *log, pointer_wrap_t *p)
{
   u64 era = s_last_era + 1;
   POINTER_WRAP_DO(p, era);
   if (pointer_wrap_is_read(p))
      return go_back(log, era);
   if (p->mode == POINTER_WRAP_WRITE)
   {
      const u32 index = held_state_current_index();
      if (index < HELD_STATES)
         log->state_eras[index] = era;
      else
      {
         log->unheld_era  = era;
         log->unheld_time = s_unheld_time;
      }
      new_era(log);
   }
   return false;
}

void held_log_free(held_log_t *log)
{
   while (log->newest)
      take_out(log, log->newest);
   memset(log->state_eras, 0, sizeof(log->state_eras));
   log->unheld_era = 0;
}

void held_logs_forget_unheld(void)
{
   s_unheld_time++;
}
