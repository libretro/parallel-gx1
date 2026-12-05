// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

#ifdef __APPLE__
#include <mach/mach.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/DynamicLibrary.h"

namespace Common
{
#ifdef _WIN32
struct WindowsMemoryRegion;

struct WindowsMemoryFunctions
{
  Common::DynamicLibrary m_kernel32_handle;
  Common::DynamicLibrary m_api_ms_win_core_memory_l1_1_6_handle;
  void* m_address_UnmapViewOfFileEx = nullptr;
  void* m_address_VirtualAlloc2 = nullptr;
  void* m_address_MapViewOfFile3 = nullptr;
};
#endif

// This class represents a single fixed-size memory region where the individual memory pages are
// only actually allocated on first access. The memory will be zero on first access.
class LazyMemoryRegion final
{
public:
  LazyMemoryRegion();
  ~LazyMemoryRegion();
  LazyMemoryRegion(const LazyMemoryRegion&) = delete;
  LazyMemoryRegion(LazyMemoryRegion&&) = delete;
  LazyMemoryRegion& operator=(const LazyMemoryRegion&) = delete;
  LazyMemoryRegion& operator=(LazyMemoryRegion&&) = delete;

  ///
  /// Reserve a memory region.
  ///
  /// @param size The size of the region.
  ///
  /// @return The address the region was mapped at. Returns nullptr on failure.
  ///
  void* Create(size_t size);

  ///
  /// Reset the memory region back to zero, throwing away any mapped pages.
  /// This can only be called after a successful call to Create().
  ///
  void Clear();

  ///
  /// Release the memory previously reserved with Create(). After this call the pointer that was
  /// returned by Create() will become invalid.
  ///
  void Release();

  ///
  /// Ensure that the memory page at the given byte offset from the start of the memory region is
  /// writable. We use this on Windows as a workaround to only actually commit pages as they are
  /// written to. On other OSes this does nothing.
  ///
  /// @param offset The offset into the memory region that should be made writable if it isn't.
  ///
  void EnsureMemoryPageWritable(size_t offset)
  {
#ifdef _WIN32
    const size_t block_index = offset / BLOCK_SIZE;
    if (m_writable_block_handles[block_index] == nullptr)
      MakeMemoryBlockWritable(block_index);
#endif
  }

  void EnsureMemoryPagesWritable(size_t offset, size_t size)
  {
#ifdef _WIN32
    for (const auto end_offset = offset + size; offset < end_offset; offset += BLOCK_SIZE)
      EnsureMemoryPageWritable(offset);
#endif
  }

private:
  void* m_memory = nullptr;
  size_t m_size = 0;

#ifdef _WIN32
  void* m_zero_block = nullptr;
  constexpr static size_t BLOCK_SIZE = 8 * 1024 * 1024;  // size of allocated memory blocks
  WindowsMemoryFunctions m_memory_functions;
  std::vector<void*> m_writable_block_handles;

  void MakeMemoryBlockWritable(size_t offset);
#endif
};

}  // namespace Common

/* A block of anonymous RAM, with views mapped into it at will: several views can mirror the same
 * part of the block, which emulates memory mirrors. A plain struct and functions on it, as
 * everything here is to be. */
typedef struct mem_arena
{
#ifdef _WIN32
  /* What the reserved region is split into, in address order; room for REGIONS_START from the
   * time it is reserved */
  Common::WindowsMemoryRegion* regions;
  size_t num_regions;
  size_t regions_capacity;
  void* reserved_region;
  void* memory_handle;
  Common::WindowsMemoryFunctions memory_functions;
#elif defined(__APPLE__)
  vm_address_t shm_address;
  vm_size_t shm_size;
  mem_entry_name_port_t shm_entry;

  vm_address_t region_address;
  vm_size_t region_size;
#else
  int shm_fd;
  void* reserved_region;
  size_t reserved_region_size;
#endif
} mem_arena_t;

void mem_arena_construct(mem_arena_t* arena);
void mem_arena_destroy(mem_arena_t* arena);

/* Allocates the arena's one memory segment, size bytes: its 'physical' memory, which views are
 * then made of and released (mem_arena_create_view, mem_arena_release_view). base_name names the
 * shared memory, where the platform has names, with the process ID added. */
void mem_arena_grab_shm_segment(mem_arena_t* arena, size_t size, const char* base_name);

/* Releases the segment; not before all its views are released. */
void mem_arena_release_shm_segment(mem_arena_t* arena);

/* A view of size bytes of the segment, from offset; NULL on failure. */
void* mem_arena_create_view(mem_arena_t* arena, s64 offset, size_t size);

/* Unmaps a view mem_arena_create_view made, given its size; not while it is still mapped into
 * the reserved region. */
void mem_arena_release_view(mem_arena_t* arena, void* view, size_t size);

/* Reserves the arena's one 'virtual' memory region, memory_size bytes: the fastmem area emulated
 * code accesses directly. NULL on failure. */
u8* mem_arena_reserve_memory_region(mem_arena_t* arena, size_t memory_size);

/* Releases the region; not while any of it is mapped. */
void mem_arena_release_memory_region(mem_arena_t* arena);

/* Maps size bytes of the segment, from offset, into the reserved region at base, writeable or
 * only readable. Returns the address mapped, which should be base. */
void* mem_arena_map_in_memory_region(mem_arena_t* arena, s64 offset, size_t size, void* base,
                                     bool writeable);

/* Whether a mapping mem_arena_map_in_memory_region made, given its address and size, can be
 * written to; false on failure. */
bool mem_arena_change_mapping_protection(mem_arena_t* arena, void* view, size_t size,
                                         bool writeable);

/* Unmaps a mapping mem_arena_map_in_memory_region made, given its address and size. */
void mem_arena_unmap_from_memory_region(mem_arena_t* arena, void* view, size_t size);

/* The system's page size or required page alignment, whichever is larger. */
size_t mem_arena_page_size(const mem_arena_t* arena);
