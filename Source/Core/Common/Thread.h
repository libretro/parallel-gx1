/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_THREAD_H
#define COMMON_THREAD_H

#include <stddef.h>

#include <boolean.h>
#include <rthreads/rthreads.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The host's id of the calling thread where it has one cheaply (Windows, macOS); 0 elsewhere */
int common_current_thread_id(void);

void common_set_current_thread_name(const char *name);

void common_lower_current_thread_priority(void);

/* A thread running entry(data) that nobody joins; false where none could be made */
bool common_start_detached_thread(void (*entry)(void *), void *data);

/* Joins *thread, if there is one, and forgets it */
void common_join_thread(sthread_t **thread);

#ifndef _WIN32
/* The calling thread's stack, lowest address and size */
void common_get_current_thread_stack(void **stack_addr, size_t *stack_size);
#endif

#ifdef __cplusplus
}

namespace Common
{
/* A thread entry that runs a member function on the object it is given */
template <auto F>
struct ThreadEntryOf;
template <typename C, void (C::*F)()>
struct ThreadEntryOf<F>
{
  static void Run(void* data) { (static_cast<C*>(data)->*F)(); }
};
template <auto F>
inline void ThreadEntry(void* data)
{
  ThreadEntryOf<F>::Run(data);
}
}  // namespace Common
#endif

#endif
