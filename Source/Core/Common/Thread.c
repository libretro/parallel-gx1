/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if defined(__linux__) && !defined(_GNU_SOURCE)
/* pthread_getattr_np */
#define _GNU_SOURCE
#endif

#include "Common/Thread.h"

#ifdef _WIN32
#include <windows.h>
#include <processthreadsapi.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#ifdef __APPLE__
#include <mach/mach.h>
#elif defined BSD4_4 || defined __FreeBSD__ || defined __OpenBSD__
#include <pthread_np.h>
#elif defined __NetBSD__
#include <sched.h>
#elif defined __HAIKU__
#include <OS.h>
#endif

#if defined(_MSC_VER)
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL __thread
#endif

int common_current_thread_id(void)
{
#ifdef _WIN32
   return (int)GetCurrentThreadId();
#elif defined __APPLE__
   return (int)mach_thread_self();
#else
   return 0;
#endif
}

void common_set_current_thread_name(const char *name)
{
   sthread_setname(name);
}

void common_lower_current_thread_priority(void)
{
#ifdef _WIN32
   SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
   /* Linux keeps a nice value per thread: this one only */
   setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 5);
#endif
}

bool common_start_detached_thread(void (*entry)(void *), void *data)
{
   sthread_t *thread = sthread_create(entry, data);
   if (!thread)
      return false;
   sthread_detach(thread);
   return true;
}

void common_join_thread(sthread_t **thread)
{
   if (*thread)
   {
      sthread_join(*thread);
      *thread = NULL;
   }
}

#ifndef _WIN32

/* A thread's stack does not move: asked once per thread, as glibc's
 * pthread_getattr_np allocates. */
static THREAD_LOCAL void *s_stack_addr;
static THREAD_LOCAL size_t s_stack_size;

void common_get_current_thread_stack(void **out_stack_addr, size_t *out_stack_size)
{
   void *stack_addr;
   size_t stack_size;
   pthread_t self;
#if defined __OpenBSD__
   stack_t stack;
#elif !defined __APPLE__
   pthread_attr_t attr;
#endif

   if (s_stack_size)
   {
      *out_stack_addr = s_stack_addr;
      *out_stack_size = s_stack_size;
      return;
   }

   self = pthread_self();

#ifdef __APPLE__
   stack_size = pthread_get_stacksize_np(self);
   stack_addr = (char*)pthread_get_stackaddr_np(self) - stack_size;
#elif defined __OpenBSD__
   pthread_stackseg_np(self, &stack);

   stack_addr = (char*)stack.ss_sp - stack.ss_size;
   stack_size = stack.ss_size;
#else
#ifdef __FreeBSD__
   pthread_attr_init(&attr);
   pthread_attr_get_np(self, &attr);
#else
   /* Linux and NetBSD */
   pthread_getattr_np(self, &attr);
#endif

   pthread_attr_getstack(&attr, &stack_addr, &stack_size);

   pthread_attr_destroy(&attr);
#endif

   s_stack_addr    = stack_addr;
   s_stack_size    = stack_size;
   *out_stack_addr = stack_addr;
   *out_stack_size = stack_size;
}

#endif
