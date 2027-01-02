/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/LastingFiles.h"

#include <stdlib.h>
#include <string.h>

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "Common/Event.h"
#include "Common/Flag.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"
#include "Common/Thread.h"

/* About a second */
#define QUIET_FRAMES 60
/* As many at a time as take no memory in play */
#define SPARE_FILES 64

typedef struct lasting_file
{
   mpsc_stack_node_t node; /* first: it is cast back */
   char path[PATH_MAX_LENGTH];
   char *waiting; /* owned, as name is, or NULL: see lasting_files_add_before */
   char *name;
} lasting_file_t;

static sthread_t *s_thread;
static mpsc_stack_t s_files;  /* for the thread */
static mpsc_stack_t s_spares; /* for who adds one */
static common_event_t s_added;
static common_flag_t s_running;
static retro_atomic_64_t s_last_frame; /* of a write */
/* Goes on before the files are taken, and is never 0: as long as it is what it was when one was
 * added, that one is still to be taken */
static retro_atomic_size_t s_turn;

static void name_waiting(lasting_file_t *file, bool is_lasting)
{
   if (is_lasting && file->waiting && file->name && path_sync(file->waiting))
      filestream_rename(file->waiting, file->name);
   free(file->waiting);
   free(file->name);
   file->waiting = NULL;
   file->name    = NULL;
}

static void sync_files(void)
{
   mpsc_stack_node_t *node;
   retro_atomic_fetch_add_size(&s_turn, 2);
   node = mpsc_stack_reverse(mpsc_stack_drain(&s_files));
   while (node)
   {
      lasting_file_t *const file    = (lasting_file_t*)node;
      const char *const path        = file->path;
      bool is_lasting               = true;
      mpsc_stack_node_t *const next = node->next;
      const mpsc_stack_node_t *later;
      for (later = file->waiting ? NULL : next; later; later = later->next)
      {
         if (!strcmp(((const lasting_file_t*)later)->path, path))
            break;
      }
      if (!later && !(is_lasting = path_sync(path)))
         common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
               "The disk did not take all of %s", path);
      name_waiting(file, is_lasting);
      mpsc_stack_push(&s_spares, node);
      node = next;
   }
}

static void lasting_files_thread(void *data)
{
   bool running = true;
   (void)data;
   common_set_current_thread_name("File sync thread");
   while (running)
   {
      int64_t quiet_from;
      common_event_wait(&s_added);
      do
      {
         quiet_from = retro_atomic_load_acquire_64(&s_last_frame);
         running    = frame_clock_wait_until((uint64_t)quiet_from + QUIET_FRAMES, &s_running.val);
      } while (running && retro_atomic_load_acquire_64(&s_last_frame) != quiet_from);
      sync_files();
   }
}

/* Without the thread, which leaves none but spares */
static void free_files(void)
{
   mpsc_stack_node_t *node = mpsc_stack_drain(&s_spares);
   while (node)
   {
      mpsc_stack_node_t *const next = node->next;
      free(node);
      node = next;
   }
   common_event_free(&s_added);
}

void lasting_files_start(void)
{
   int i;
   if (s_thread)
      return;
   mpsc_stack_init(&s_files);
   mpsc_stack_init(&s_spares);
   for (i = 0; i < SPARE_FILES; i++)
   {
      lasting_file_t *const file = (lasting_file_t*)malloc(sizeof(*file));
      if (file)
         mpsc_stack_push(&s_spares, &file->node);
   }
   common_event_init(&s_added);
   common_flag_init(&s_running, true);
   retro_atomic_64_init(&s_last_frame, 0);
   /* odd, and not one that a file has from before */
   retro_atomic_store_release_size(&s_turn, (retro_atomic_load_acquire_size(&s_turn) + 2) | 1);
   s_thread = sthread_create(lasting_files_thread, NULL);
   if (!s_thread)
      free_files();
}

void lasting_files_stop(void)
{
   if (!s_thread)
      return;
   common_flag_set(&s_running, false);
   common_event_set(&s_added);
   frame_clock_wake_all();
   sthread_join(s_thread);
   s_thread = NULL;
   free_files();
}

/* All the spares are taken and the others put back: two threads never take the same one. Where
 * another has them all for that moment, one is made. */
static lasting_file_t *take_spare(void)
{
   mpsc_stack_node_t *const node = mpsc_stack_drain(&s_spares);
   mpsc_stack_node_t *rest;
   if (!node)
      return (lasting_file_t*)malloc(sizeof(lasting_file_t));
   rest = node->next;
   while (rest)
   {
      mpsc_stack_node_t *const next = rest->next;
      mpsc_stack_push(&s_spares, rest);
      rest = next;
   }
   return (lasting_file_t*)node;
}

static bool add_file(const char *path, char *waiting, char *name)
{
   lasting_file_t *file;
   if (!s_thread || rfile_is_read_only() || strlen(path) >= PATH_MAX_LENGTH
         || !(file = take_spare()))
      return false;
   strlcpy(file->path, path, sizeof(file->path));
   file->waiting = waiting;
   file->name    = name;
   lasting_files_touch();
   mpsc_stack_push(&s_files, &file->node);
   common_event_set(&s_added);
   return true;
}

void lasting_files_add(const char *path)
{
   add_file(path, NULL, NULL);
}

void lasting_files_add_before(const char *path, const char *waiting, const char *name)
{
   char *const owned_waiting = strdup(waiting);
   char *const owned_name    = strdup(name);
   if (add_file(path, owned_waiting, owned_name))
      return;
   free(owned_waiting);
   free(owned_name);
}

void lasting_files_add_again(const char *path, size_t *turn)
{
   /* before the file goes in: if its turn is over by then, it is only added once more */
   const size_t now = retro_atomic_load_acquire_size(&s_turn);
   if (now == *turn)
      lasting_files_touch();
   else if (add_file(path, NULL, NULL))
      *turn = now;
}

bool lasting_files_save(const char *path, const void *data, size_t len)
{
   if (filestream_matches_buf(path, data, len))
      return true;
   if (!rfile_save_atomic(path, data, len))
      return false;
   add_file(path, NULL, NULL);
   return true;
}

void lasting_files_touch(void)
{
   retro_atomic_store_release_64(&s_last_frame, (int64_t)frame_clock_now());
}
