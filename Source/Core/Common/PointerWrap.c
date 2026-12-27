/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/PointerWrap.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/ParallelFor.h"

#if COMMON_LOG_HAS_DEBUG
/* A verify mode mismatch, as a debug assert reports it */
static void pointer_wrap_verify_failed(const void *data, const void *saved,
      uint32_t size)
{
   /* As DEBUG_ASSERT_MSG words it */
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
                         "An error occurred.\n\n"
                         "Savestate verification failure: buf %p != %p (size %u).\n"
                         "\n\n"
                         "  Condition: %s\n  File: %s\n  Line: %d\n  Function: %s\n\n"
                         "Ignore and continue?",
                         data, saved, (unsigned)size, "!memcmp(data, *ptr_current, size)", __FILE__,
                         __LINE__, "pointer_wrap_do"))
      Crash();
}
#endif

void pointer_wrap_do(pointer_wrap_t *p, void *data, uint32_t size)
{
   uint8_t *const current = *p->ptr_current;

   if (p->mode != POINTER_WRAP_MEASURE && size > (size_t)(p->ptr_end - current))
      p->mode = POINTER_WRAP_MEASURE;

   switch (p->mode)
   {
      case POINTER_WRAP_READ:
         memcpy(data, current, size);
         break;
      case POINTER_WRAP_WRITE:
         memcpy(current, data, size);
         break;
      case POINTER_WRAP_MEASURE:
         break;
      case POINTER_WRAP_VERIFY:
#if COMMON_LOG_HAS_DEBUG
         if (memcmp(data, current, size))
            pointer_wrap_verify_failed(data, current, size);
#endif
         break;
   }
   *p->ptr_current = current + size;
}

/* What a core copies at a time, and what is compared at a time */
#define MEMORY_CHUNK 0x40000u
#define MEMORY_PAGE 0x1000u

struct memory_job
{
   uint8_t *to;
   const uint8_t *from;
   /* For a held state, a byte for each chunk: whether it is all zero, and not in the state */
   uint8_t *is_zero;
   uint32_t size;
   bool is_read;
};

static bool is_all_zero(const uint8_t *data, uint32_t size)
{
   static const uint8_t none[sizeof(uint64_t)];
   if (size < sizeof(none))
      return !memcmp(data, none, size);
   return !memcmp(data, none, sizeof(none))
      && !memcmp(data, data + sizeof(none), size - sizeof(none));
}

static void copy_changed(uint8_t *to, const uint8_t *from, uint32_t size)
{
   uint32_t at;
   for (at = 0; at < size; at += MEMORY_PAGE)
   {
      const uint32_t left = size - at < MEMORY_PAGE ? size - at : MEMORY_PAGE;
      if (memcmp(to + at, from + at, left))
         memcpy(to + at, from + at, left);
   }
}

static void copy_chunk(void *ctx, size_t index)
{
   const struct memory_job *const job = (const struct memory_job*)ctx;
   const uint32_t at                  = (uint32_t)index * MEMORY_CHUNK;
   const uint32_t left                = job->size - at;
   const uint32_t size                = left < MEMORY_CHUNK ? left : MEMORY_CHUNK;

   if (!job->is_zero)
      memcpy(job->to + at, job->from + at, size);
   else if (!job->is_read)
   {
      job->is_zero[index] = is_all_zero(job->from + at, size);
      if (!job->is_zero[index])
         copy_changed(job->to + at, job->from + at, size);
   }
   else if (!job->is_zero[index])
      copy_changed(job->to + at, job->from + at, size);
   else if (!is_all_zero(job->to + at, size))
      memset(job->to + at, 0, size);
}

void pointer_wrap_do_memory(pointer_wrap_t *p, void *data, uint32_t size)
{
   const uint32_t count = (size + MEMORY_CHUNK - 1) / MEMORY_CHUNK;
   struct memory_job job;
   uint8_t *saved;

   if (p->mode == POINTER_WRAP_VERIFY)
   {
      pointer_wrap_do(p, data, size);
      return;
   }
   job.is_zero = p->is_held ? pointer_wrap_skip(p, count) : NULL;
   saved       = pointer_wrap_skip(p, size);
   if (p->mode == POINTER_WRAP_MEASURE)
      return;
   job.is_read = p->mode == POINTER_WRAP_READ;
   job.to      = job.is_read ? (uint8_t*)data : saved;
   job.from    = job.is_read ? saved : (const uint8_t*)data;
   job.size    = size;
   parallel_for(count, copy_chunk, &job);
}

struct unused_memory_job
{
   uint8_t *saved;
   uint32_t size;
   bool is_read;
   retro_atomic_int_t is_used;
};

static void do_unused_chunk(void *ctx, size_t index)
{
   struct unused_memory_job *const job = (struct unused_memory_job*)ctx;
   const uint32_t at                   = (uint32_t)index * MEMORY_CHUNK;
   const uint32_t left                 = job->size - at;
   const uint32_t size                 = left < MEMORY_CHUNK ? left : MEMORY_CHUNK;
   if (!job->is_read)
      memset(job->saved + at, 0, size);
   else if (!retro_atomic_load_acquire_int(&job->is_used) && !is_all_zero(job->saved + at, size))
      retro_atomic_store_release_int(&job->is_used, 1);
}

bool pointer_wrap_do_unused_memory(pointer_wrap_t *p, uint32_t size)
{
   const uint32_t count = (size + MEMORY_CHUNK - 1) / MEMORY_CHUNK;
   uint8_t *const start = *p->ptr_current;
   bool is_used         = false;
   struct unused_memory_job job;
   uint8_t *is_zero;

   is_zero   = p->is_held ? pointer_wrap_skip(p, count) : NULL;
   job.saved = pointer_wrap_skip(p, size);
   if (p->mode != POINTER_WRAP_READ && p->mode != POINTER_WRAP_WRITE)
      return false;
   job.size    = size;
   job.is_read = p->mode == POINTER_WRAP_READ;
   retro_atomic_int_init(&job.is_used, 0);
   if (!is_zero)
   {
      parallel_for(count, do_unused_chunk, &job);
      is_used = retro_atomic_load_acquire_int(&job.is_used) != 0;
   }
   else if (job.is_read)
      is_used = memchr(is_zero, 0, count) != NULL;
   else
      memset(is_zero, 1, count);
   if (is_used)
      *p->ptr_current = start;
   return is_used;
}

void pointer_wrap_do_bool(pointer_wrap_t *p, bool *x)
{
   uint8_t stable = (uint8_t)*x;
   pointer_wrap_do(p, &stable, 1);
   if (pointer_wrap_is_read(p))
      *x = stable != 0;
}

void pointer_wrap_do_atomic_int(pointer_wrap_t *p, retro_atomic_int_t *x)
{
   int32_t value = (int32_t)retro_atomic_load_relaxed_int(x);
   pointer_wrap_do(p, &value, sizeof(value));
   if (pointer_wrap_is_read(p))
      retro_atomic_store_relaxed_int(x, (int)value);
}

void pointer_wrap_do_offset(pointer_wrap_t *p, uint8_t **x, uint8_t *base)
{
   ptrdiff_t offset = *x - base;
   pointer_wrap_do(p, &offset, sizeof(offset));
   if (pointer_wrap_is_read(p))
      *x = base + offset;
}

void pointer_wrap_do_cstring(pointer_wrap_t *p, char *buffer, uint32_t size)
{
   uint32_t length = pointer_wrap_is_read(p) ? 0 : (uint32_t)strlen(buffer);
   uint8_t *bytes;

   pointer_wrap_do(p, &length, sizeof(length));
   bytes = pointer_wrap_skip(p, length);
   if (!bytes || p->mode == POINTER_WRAP_MEASURE)
      return;

   if (p->mode == POINTER_WRAP_READ)
   {
      const uint32_t kept = length < size ? length : size - 1;
      memcpy(buffer, bytes, kept);
      buffer[kept] = '\0';
   }
   else if (p->mode == POINTER_WRAP_WRITE)
      memcpy(bytes, buffer, length);
#if COMMON_LOG_HAS_DEBUG
   else if (memcmp(buffer, bytes, length))
      pointer_wrap_verify_failed(buffer, bytes, length);
#endif
}

uint8_t *pointer_wrap_skip(pointer_wrap_t *p, uint32_t size)
{
   uint8_t *const current = *p->ptr_current;
   if (p->mode != POINTER_WRAP_MEASURE && size > (size_t)(p->ptr_end - current))
   {
      p->mode = POINTER_WRAP_MEASURE;
      return NULL;
   }
   *p->ptr_current = current + size;
   return current;
}

uint8_t *pointer_wrap_do_external(pointer_wrap_t *p, uint32_t *count)
{
   uint8_t *current;
   pointer_wrap_do(p, count, sizeof(*count));
   current          = *p->ptr_current;
   *p->ptr_current += *count;
   if (p->mode != POINTER_WRAP_MEASURE && *p->ptr_current > p->ptr_end)
      p->mode = POINTER_WRAP_MEASURE;
   return current;
}

void pointer_wrap_do_cookie(pointer_wrap_t *p, const char *part, uint32_t cookie)
{
   uint32_t found = cookie;
   pointer_wrap_do(p, &found, sizeof(found));

   if (pointer_wrap_is_read(p) && found != cookie)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Error: After \"%s\", found %u (%#x) instead of save marker %u (%#x). "
                       "Aborting savestate load...",
                       part, (unsigned)found, (unsigned)found, (unsigned)cookie, (unsigned)cookie);
      p->mode = POINTER_WRAP_MEASURE;
   }
}
