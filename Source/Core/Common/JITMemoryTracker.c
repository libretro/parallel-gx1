/* Copyright 2022 DolphiniOS Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/JITMemoryTracker.h"

#include <stdlib.h>

#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"

typedef struct common_jit_region
{
   quiesce_node_t node; /* first: the free callback casts it back */
   void *start_ptr;
   size_t size;
   int nest_counter;
} common_jit_region_t;

static void free_region(quiesce_node_t *node)
{
   free(node);
}

/* Only inside the tracker's quiesce. */
static common_jit_region_t *find_region(common_jit_tracker_t *tracker, void *ptr)
{
   common_jit_region_t *containing = NULL;
   size_t i;
   for (i = 0; i < COMMON_JIT_TRACKER_MAX_REGIONS; i++)
   {
      common_jit_region_t *info =
            (common_jit_region_t*)retro_atomic_load_acquire_ptr(&tracker->regions[i]);
      char *region_end;
      if (!info)
         continue;
      if (info->start_ptr == ptr)
         return info;
      region_end = (char*)info->start_ptr + info->size;
      if (!containing && (char*)ptr >= (char*)info->start_ptr && (char*)ptr <= region_end)
         containing = info;
   }
   return containing;
}

void common_jit_tracker_register(common_jit_tracker_t *tracker, void *ptr, size_t size)
{
   common_jit_region_t *info;
   bool known;
   size_t i;

   quiesce_enter(&tracker->quiesce);
   known = find_region(tracker, ptr) != NULL;
   quiesce_exit(&tracker->quiesce);
   if (known)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "JITMemoryTracker: region %p already registered", ptr);
      return;
   }

   info = (common_jit_region_t*)calloc(1, sizeof(*info));
   if (!info)
      return;
   info->start_ptr = ptr;
   info->size      = size;
   for (i = 0; i < COMMON_JIT_TRACKER_MAX_REGIONS; i++)
   {
      if (!retro_atomic_load_acquire_ptr(&tracker->regions[i]) &&
            retro_atomic_cas_ptr(&tracker->regions[i], NULL, info))
         return;
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "JITMemoryTracker: more than %u JIT regions", (unsigned)COMMON_JIT_TRACKER_MAX_REGIONS);
   free(info);
}

void common_jit_tracker_unregister(common_jit_tracker_t *tracker, void *ptr)
{
   size_t i;
   for (i = 0; i < COMMON_JIT_TRACKER_MAX_REGIONS; i++)
   {
      common_jit_region_t *info =
            (common_jit_region_t*)retro_atomic_load_acquire_ptr(&tracker->regions[i]);
      if (info && info->start_ptr == ptr && retro_atomic_cas_ptr(&tracker->regions[i], info, NULL))
      {
         quiesce_retire(&tracker->quiesce, &info->node, free_region);
         return;
      }
   }
}

void common_jit_tracker_write_enable_execute_disable(common_jit_tracker_t *tracker, void *ptr)
{
   common_jit_region_t *info;
   quiesce_enter(&tracker->quiesce);
   info = find_region(tracker, ptr);

   if (info)
   {
      if (info->nest_counter == 0)
         common_unwrite_protect_memory(info->start_ptr, info->size, false);

      info->nest_counter++;
   }
   quiesce_exit(&tracker->quiesce);
}

void common_jit_tracker_write_disable_execute_enable(common_jit_tracker_t *tracker, void *ptr)
{
   common_jit_region_t *info;
   quiesce_enter(&tracker->quiesce);
   info = find_region(tracker, ptr);

   if (info)
   {
      info->nest_counter--;

      if (info->nest_counter < 0)
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "JITMemoryTracker: Nest counter underflow for region %p", ptr);
      else if (info->nest_counter == 0)
         common_write_protect_memory(info->start_ptr, info->size, true);
   }
   quiesce_exit(&tracker->quiesce);
}
