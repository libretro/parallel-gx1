// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/MemArena.h"

#include <cerrno>
#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "Common/Assert.h"
#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#if !defined MAP_NORESERVE && (defined __FreeBSD__ || defined __OpenBSD__ || defined __NetBSD__)
// BSD does not implement MAP_NORESERVE, so define the flag to nothing.
// See https://reviews.freebsd.org/rS273250
#define MAP_NORESERVE 0
#endif

void mem_arena_construct(mem_arena_t* arena)
{
  arena->shm_fd = 0;
  arena->reserved_region = NULL;
  arena->reserved_region_size = 0;
}

void mem_arena_destroy(mem_arena_t* arena)
{
  (void)arena;
}

void mem_arena_grab_shm_segment(mem_arena_t* arena, size_t size, const char* base_name)
{
  char file_name[256];
  snprintf(file_name, sizeof(file_name), "/%s.%d", base_name, static_cast<int>(getpid()));
  arena->shm_fd = shm_open(file_name, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (arena->shm_fd == -1)
  {
    ERROR_LOG(MEMMAP, "shm_open failed: %s", strerror(errno));
    return;
  }
  shm_unlink(file_name);
  if (ftruncate(arena->shm_fd, size) < 0)
    ERROR_LOG(MEMMAP, "Failed to allocate low memory space");
}

void mem_arena_release_shm_segment(mem_arena_t* arena)
{
  close(arena->shm_fd);
}

void* mem_arena_create_view(mem_arena_t* arena, s64 offset, size_t size)
{
  void* retval = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, arena->shm_fd, offset);
  if (retval == MAP_FAILED)
  {
    NOTICE_LOG(MEMMAP, "mmap failed");
    return nullptr;
  }
  else
  {
    return retval;
  }
}

void mem_arena_release_view(mem_arena_t* arena, void* view, size_t size)
{
  munmap(view, size);
}

u8* mem_arena_reserve_memory_region(mem_arena_t* arena, size_t memory_size)
{
  const int flags = MAP_ANON | MAP_PRIVATE;
  void* base = mmap(nullptr, memory_size, PROT_NONE, flags, -1, 0);
  if (base == MAP_FAILED)
  {
    PanicAlert("Failed to map enough memory space: %s", Common::LastStrerrorString().c_str());
    return nullptr;
  }
  arena->reserved_region = base;
  arena->reserved_region_size = memory_size;
  return static_cast<u8*>(base);
}

void mem_arena_release_memory_region(mem_arena_t* arena)
{
  if (arena->reserved_region)
  {
    munmap(arena->reserved_region, arena->reserved_region_size);
    arena->reserved_region = nullptr;
  }
}

void* mem_arena_map_in_memory_region(mem_arena_t* arena, s64 offset, size_t size, void* base,
                                     bool writeable)
{
  int prot = PROT_READ;
  if (writeable)
    prot |= PROT_WRITE;

  void* retval = mmap(base, size, prot, MAP_SHARED | MAP_FIXED, arena->shm_fd, offset);
  if (retval == MAP_FAILED)
  {
    NOTICE_LOG(MEMMAP, "mmap failed");
    return nullptr;
  }
  else
  {
    return retval;
  }
}

bool mem_arena_change_mapping_protection(mem_arena_t* arena, void* view, size_t size,
                                         bool writeable)
{
  int prot = PROT_READ;
  if (writeable)
    prot |= PROT_WRITE;

  int retval = mprotect(view, size, prot);
  if (retval != 0)
    NOTICE_LOG(MEMMAP, "mprotect failed");
  return retval == 0;
}

void mem_arena_unmap_from_memory_region(mem_arena_t* arena, void* view, size_t size)
{
  void* retval = mmap(view, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (retval == MAP_FAILED)
    NOTICE_LOG(MEMMAP, "mmap failed");
}

size_t mem_arena_page_size(const mem_arena_t* arena)
{
  return sysconf(_SC_PAGESIZE);
}

void lazy_region_construct(lazy_region_t* region)
{
  region->memory = NULL;
  region->size = 0;
}

void lazy_region_destroy(lazy_region_t* region)
{
  lazy_region_release(region);
}

void* lazy_region_create(lazy_region_t* region, size_t size)
{
  ASSERT(!region->memory);

  if (size == 0)
    return nullptr;

  void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (memory == MAP_FAILED)
  {
    NOTICE_LOG(MEMMAP, "Memory allocation of %" PRIu64 " bytes failed.", (u64)size);
    return nullptr;
  }

  region->memory = memory;
  region->size = size;

  return memory;
}

void lazy_region_clear(lazy_region_t* region)
{
  ASSERT(region->memory);

  void* new_memory = mmap(region->memory, region->size, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
  ASSERT(new_memory == region->memory);
}

void lazy_region_release(lazy_region_t* region)
{
  if (region->memory)
  {
    munmap(region->memory, region->size);
    region->memory = nullptr;
    region->size = 0;
  }
}
