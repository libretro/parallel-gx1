// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/MemArena.h"

#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <windows.h>

#include "Common/Align.h"
#include "Common/Assert.h"
#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/DynamicLibrary.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"

using PVirtualAlloc2 = PVOID(WINAPI*)(HANDLE Process, PVOID BaseAddress, SIZE_T Size,
                                      ULONG AllocationType, ULONG PageProtection,
                                      MEM_EXTENDED_PARAMETER* ExtendedParameters,
                                      ULONG ParameterCount);

using PMapViewOfFile3 = PVOID(WINAPI*)(HANDLE FileMapping, HANDLE Process, PVOID BaseAddress,
                                       ULONG64 Offset, SIZE_T ViewSize, ULONG AllocationType,
                                       ULONG PageProtection,
                                       MEM_EXTENDED_PARAMETER* ExtendedParameters,
                                       ULONG ParameterCount);

using PUnmapViewOfFileEx = BOOL(WINAPI*)(PVOID BaseAddress, ULONG UnmapFlags);

using PIsApiSetImplemented = BOOL(APIENTRY*)(PCSTR Contract);

namespace Common
{
enum
{
  SINGLE_PAGE_SIZE = 0x1000,
  REGIONS_START = 16384
};

struct WindowsMemoryRegion
{
  u8* m_start;
  size_t m_size;
  bool m_is_mapped;
};

// The libraries InitWindowsMemoryFunctions opened, closed once nothing calls into them
static void FreeWindowsMemoryFunctions(WindowsMemoryFunctions* functions)
{
  common_dynamic_library_close(&functions->m_api_ms_win_core_memory_l1_1_6_handle);
  common_dynamic_library_close(&functions->m_kernel32_handle);
  functions->m_address_UnmapViewOfFileEx = nullptr;
  functions->m_address_VirtualAlloc2 = nullptr;
  functions->m_address_MapViewOfFile3 = nullptr;
}

static bool InitWindowsMemoryFunctions(WindowsMemoryFunctions* functions)
{
  common_dynamic_library_t kernel_base = {};
  if (!common_dynamic_library_open(&kernel_base, "KernelBase.dll"))
    return false;

  void* const ptr_IsApiSetImplemented =
      common_dynamic_library_symbol(&kernel_base, "IsApiSetImplemented");
  const bool implemented =
      ptr_IsApiSetImplemented && reinterpret_cast<PIsApiSetImplemented>(ptr_IsApiSetImplemented)(
                                     "api-ms-win-core-memory-l1-1-6");
  common_dynamic_library_close(&kernel_base);
  if (!implemented)
    return false;

  common_dynamic_library_open(&functions->m_api_ms_win_core_memory_l1_1_6_handle,
                              "api-ms-win-core-memory-l1-1-6.dll");
  common_dynamic_library_open(&functions->m_kernel32_handle, "Kernel32.dll");
  if (!functions->m_api_ms_win_core_memory_l1_1_6_handle.handle ||
      !functions->m_kernel32_handle.handle)
  {
    common_dynamic_library_close(&functions->m_api_ms_win_core_memory_l1_1_6_handle);
    common_dynamic_library_close(&functions->m_kernel32_handle);
    return false;
  }

  void* const address_VirtualAlloc2 = common_dynamic_library_symbol(
      &functions->m_api_ms_win_core_memory_l1_1_6_handle, "VirtualAlloc2FromApp");
  void* const address_MapViewOfFile3 = common_dynamic_library_symbol(
      &functions->m_api_ms_win_core_memory_l1_1_6_handle, "MapViewOfFile3FromApp");
  void* const address_UnmapViewOfFileEx =
      common_dynamic_library_symbol(&functions->m_kernel32_handle, "UnmapViewOfFileEx");
  if (address_VirtualAlloc2 && address_MapViewOfFile3 && address_UnmapViewOfFileEx)
  {
    functions->m_address_VirtualAlloc2 = address_VirtualAlloc2;
    functions->m_address_MapViewOfFile3 = address_MapViewOfFile3;
    functions->m_address_UnmapViewOfFileEx = address_UnmapViewOfFileEx;
    return true;
  }

  // at least one function is not available, use legacy logic
  common_dynamic_library_close(&functions->m_api_ms_win_core_memory_l1_1_6_handle);
  common_dynamic_library_close(&functions->m_kernel32_handle);
  return false;
}

static DWORD GetHighDWORD(u64 value)
{
  return static_cast<DWORD>(value >> 32);
}

static DWORD GetLowDWORD(u64 value)
{
  return static_cast<DWORD>(value);
}

}  // namespace Common

using namespace Common;

static void mem_arena_insert_region(mem_arena_t* arena, size_t index, u8* start, size_t size);
static void mem_arena_erase_regions(mem_arena_t* arena, size_t index, size_t count);
static bool mem_arena_coalesce_free_regions(mem_arena_t* arena, size_t index, const u8* end);
static Common::WindowsMemoryRegion* mem_arena_ensure_split_region(mem_arena_t* arena,
                                                                  void* start_address, size_t size);
static bool mem_arena_join_regions_after_unmap(mem_arena_t* arena, void* start_address, size_t size,
                                               bool join);

// A free region at index, those from there on moved up
static void mem_arena_insert_region(mem_arena_t* arena, size_t index, u8* start, size_t size)
{
  if (arena->num_regions == arena->regions_capacity)
  {
    const size_t capacity = arena->regions_capacity ? arena->regions_capacity * 2 : REGIONS_START;
    WindowsMemoryRegion* const grown = static_cast<WindowsMemoryRegion*>(
        std::realloc(arena->regions, capacity * sizeof(WindowsMemoryRegion)));
    if (!grown)
      std::abort();
    arena->regions = grown;
    arena->regions_capacity = capacity;
  }
  std::memmove(&arena->regions[index + 1], &arena->regions[index],
               (arena->num_regions - index) * sizeof(WindowsMemoryRegion));
  arena->regions[index].m_start = start;
  arena->regions[index].m_size = size;
  arena->regions[index].m_is_mapped = false;
  arena->num_regions++;
}

static void mem_arena_erase_regions(mem_arena_t* arena, size_t index, size_t count)
{
  std::memmove(&arena->regions[index], &arena->regions[index + count],
               (arena->num_regions - index - count) * sizeof(WindowsMemoryRegion));
  arena->num_regions -= count;
}

void mem_arena_construct(mem_arena_t* arena)
{
  arena->regions = NULL;
  arena->num_regions = 0;
  arena->regions_capacity = 0;
  arena->reserved_region = NULL;
  arena->memory_handle = NULL;
  // Check if VirtualAlloc2 and MapViewOfFile3 are available, which provide functionality to reserve
  // a memory region no other allocation may occupy while still allowing us to allocate and map
  // stuff within it. If they're not available we'll instead fall back to the 'legacy' logic and
  // just hope that nothing allocates in our address range.
  InitWindowsMemoryFunctions(&arena->memory_functions);
}

void mem_arena_destroy(mem_arena_t* arena)
{
  mem_arena_release_memory_region(arena);
  mem_arena_release_shm_segment(arena);
  FreeWindowsMemoryFunctions(&arena->memory_functions);
}

void mem_arena_grab_shm_segment(mem_arena_t* arena, size_t size, const char* base_name)
{
  char name[256];
  snprintf(name, sizeof(name), "%s.%lu", base_name,
           static_cast<unsigned long>(GetCurrentProcessId()));
  arena->memory_handle =
      CreateFileMapping(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, GetHighDWORD(size),
                        GetLowDWORD(size), UTF8ToTStr(name).c_str());
}

void mem_arena_release_shm_segment(mem_arena_t* arena)
{
  if (!arena->memory_handle)
    return;
  CloseHandle(arena->memory_handle);
  arena->memory_handle = nullptr;
}

void* mem_arena_create_view(mem_arena_t* arena, s64 offset, size_t size)
{
  const u64 off = static_cast<u64>(offset);
  return MapViewOfFileEx(arena->memory_handle, FILE_MAP_ALL_ACCESS, GetHighDWORD(off),
                         GetLowDWORD(off), size, nullptr);
}

void mem_arena_release_view(mem_arena_t* arena, void* view, size_t size)
{
  UnmapViewOfFile(view);
}

u8* mem_arena_reserve_memory_region(mem_arena_t* arena, size_t memory_size)
{
  if (arena->reserved_region)
  {
    PanicAlert("Tried to reserve a second memory region from the same MemArena.");
    return nullptr;
  }

  u8* base;
  if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
  {
    base = static_cast<u8*>(reinterpret_cast<PVirtualAlloc2>(
        arena->memory_functions.m_address_VirtualAlloc2)(nullptr, nullptr, memory_size,
                                                         MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                                         PAGE_NOACCESS, nullptr, 0));
    if (base)
    {
      arena->reserved_region = base;
      mem_arena_insert_region(arena, 0, base, memory_size);
    }
    else
    {
      PanicAlert("Failed to map enough memory space: %s", common_last_error_string().str);
    }
  }
  else
  {
    NOTICE_LOG(MEMMAP, "VirtualAlloc2 and/or MapViewFromFile3 unavailable. "
                       "Falling back to legacy memory mapping.");
    base = static_cast<u8*>(VirtualAlloc(nullptr, memory_size, MEM_RESERVE, PAGE_READWRITE));
    if (base)
      VirtualFree(base, 0, MEM_RELEASE);
    else
      PanicAlert("Failed to find enough memory space: %s", common_last_error_string().str);
  }

  return base;
}

void mem_arena_release_memory_region(mem_arena_t* arena)
{
  if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle &&
      arena->reserved_region)
  {
    // user should have unmapped everything by this point, check if that's true and yell if not
    // (it indicates a bug in the emulated memory mapping logic)
    size_t mapped_region_count = 0;
    size_t i;
    for (i = 0; i < arena->num_regions; i++)
    {
      if (arena->regions[i].m_is_mapped)
        ++mapped_region_count;
    }

    if (mapped_region_count > 0)
    {
      PanicAlert("Error while releasing fastmem region: %" PRIu64 " regions are still mapped!",
                 (u64)mapped_region_count);
    }

    // one placeholder again, the single pages left split by UnmapFromMemoryRegion joined
    if (mapped_region_count == 0 && arena->num_regions)
    {
      mem_arena_coalesce_free_regions(arena, 0,
                                      arena->regions[arena->num_regions - 1].m_start +
                                          arena->regions[arena->num_regions - 1].m_size);
    }

    // then free memory
    VirtualFree(arena->reserved_region, 0, MEM_RELEASE);
    arena->reserved_region = nullptr;
    std::free(arena->regions);
    arena->regions = nullptr;
    arena->num_regions = 0;
    arena->regions_capacity = 0;
  }
}

// The free region at index and the free ones after it, up to end, joined into one placeholder;
// false when the system would not
static bool mem_arena_coalesce_free_regions(mem_arena_t* arena, size_t index, const u8* end)
{
  WindowsMemoryRegion* const regions = arena->regions;
  size_t last = index;
  size_t total = regions[index].m_size;

  while (regions[index].m_start + total < end && last + 1 < arena->num_regions &&
         !regions[last + 1].m_is_mapped)
  {
    last++;
    total += regions[last].m_size;
  }
  if (last == index)
    return true;
  if (!VirtualFree(regions[index].m_start, total, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS))
  {
    NOTICE_LOG(MEMMAP, "Region coalescing failed: %s", common_last_error_string().str);
    return false;
  }
  regions[index].m_size = total;
  mem_arena_erase_regions(arena, index + 1, last - index);
  return true;
}

static Common::WindowsMemoryRegion* mem_arena_ensure_split_region(mem_arena_t* arena,
                                                                  void* start_address, size_t size)
{
  u8* const address = static_cast<u8*>(start_address);
  size_t index, lo, hi;
  u8* mapping_address;
  size_t mapping_size, size_before, minimum_size;

  if (!arena->num_regions)
  {
    NOTICE_LOG(MEMMAP, "Tried to map a memory region without reserving a memory block first.");
    return nullptr;
  }

  // the last region that starts at or before the given address
  lo = 0;
  hi = arena->num_regions;
  while (lo < hi)
  {
    const size_t mid = lo + (hi - lo) / 2;
    if (address < arena->regions[mid].m_start)
      hi = mid;
    else
      lo = mid + 1;
  }
  if (lo == 0)
  {
    // this should never happen, implies that the given address is before the start of the
    // reserved memory block
    NOTICE_LOG(MEMMAP, "Invalid address %p given to map.", static_cast<const void*>(address));
    return nullptr;
  }
  index = lo - 1;

  if (arena->regions[index].m_is_mapped)
  {
    NOTICE_LOG(MEMMAP,
               "Address to map %p with a size of 0x%" PRIx64 " overlaps with existing mapping "
               "at %p.",
               static_cast<const void*>(address), (u64)size,
               static_cast<const void*>(arena->regions[index].m_start));
    return nullptr;
  }

  // single pages unmapped are left split: joined here when what is mapped needs more than one
  if (arena->regions[index].m_start + arena->regions[index].m_size < address + size)
  {
    if (!mem_arena_coalesce_free_regions(arena, index, address + size))
      return nullptr;
  }

  mapping_address = arena->regions[index].m_start;
  mapping_size = arena->regions[index].m_size;
  if (mapping_address == address)
  {
    // if this region is already split up correctly we don't have to do anything
    if (mapping_size == size)
      return &arena->regions[index];

    // if this region is smaller than the requested size we can't map
    if (mapping_size < size)
    {
      NOTICE_LOG(MEMMAP,
                 "Not enough free space at address %p to map 0x%" PRIx64 " bytes (0x%" PRIx64
                 " available).",
                 static_cast<const void*>(mapping_address), (u64)size, (u64)mapping_size);
      return nullptr;
    }

    // split region
    if (!VirtualFree(address, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
    {
      NOTICE_LOG(MEMMAP, "Region splitting failed: %s", common_last_error_string().str);
      return nullptr;
    }

    // update tracked mappings and return the first of the two
    arena->regions[index].m_size = size;
    mem_arena_insert_region(arena, index + 1, address + size, mapping_size - size);
    return &arena->regions[index];
  }

  ASSERT(mapping_address < address);

  // is there enough space to map this?
  size_before = static_cast<size_t>(address - mapping_address);
  minimum_size = size + size_before;
  if (mapping_size < minimum_size)
  {
    NOTICE_LOG(MEMMAP,
               "Not enough free space at address %p to map memory region (need 0x%" PRIx64 " "
               "bytes, but only 0x%" PRIx64 " available).",
               static_cast<const void*>(address), (u64)minimum_size, (u64)mapping_size);
    return nullptr;
  }

  // split region
  if (!VirtualFree(address, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
  {
    NOTICE_LOG(MEMMAP, "Region splitting failed: %s", common_last_error_string().str);
    return nullptr;
  }

  // two regions now, or three with what is left after: the one mapped is the second
  arena->regions[index].m_size = size_before;
  if (mapping_size != minimum_size)
    mem_arena_insert_region(arena, index + 1, address + size, mapping_size - minimum_size);
  mem_arena_insert_region(arena, index + 1, address, size);
  return &arena->regions[index + 1];
}

void* mem_arena_map_in_memory_region(mem_arena_t* arena, s64 offset, size_t size, void* base,
                                     bool writeable)
{
  void* result;

  if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
  {
    WindowsMemoryRegion* const region = mem_arena_ensure_split_region(arena, base, size);
    if (!region)
    {
      PanicAlert("Splitting memory region failed.");
      return nullptr;
    }

    result = reinterpret_cast<PMapViewOfFile3>(arena->memory_functions.m_address_MapViewOfFile3)(
        arena->memory_handle, nullptr, base, offset, size, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE,
        nullptr, 0);
    if (result)
    {
      region->m_is_mapped = true;
    }
    else
    {
      PanicAlert("Mapping memory region failed: %s", common_last_error_string().str);

      // revert the split, if any
      mem_arena_join_regions_after_unmap(arena, base, size, true);

      return nullptr;
    }
  }
  else
  {
    result = MapViewOfFileEx(arena->memory_handle, FILE_MAP_ALL_ACCESS, 0, (DWORD)((u64)offset),
                             size, base);

    if (!result)
      return nullptr;
  }

  if (!writeable)
  {
    // If we want to use PAGE_READONLY for now while still being able to switch to PAGE_READWRITE
    // later, we have to call MapViewOfFile with PAGE_READWRITE and then switch to PAGE_READONLY.
    mem_arena_change_mapping_protection(arena, base, size, writeable);
  }

  return result;
}

bool mem_arena_change_mapping_protection(mem_arena_t* arena, void* view, size_t size,
                                         bool writeable)
{
  DWORD old_protect;
  const int retval =
      VirtualProtect(view, size, writeable ? PAGE_READWRITE : PAGE_READONLY, &old_protect);
  if (retval == 0)
    PanicAlert("VirtualProtect failed: %s", common_last_error_string().str);
  return retval != 0;
}

// The region at the address is free again; joined with the free ones beside it if join
static bool mem_arena_join_regions_after_unmap(mem_arena_t* arena, void* start_address, size_t size,
                                               bool join)
{
  u8* const address = static_cast<u8*>(start_address);
  size_t index, lo, hi, first, count, total_size;

  if (!arena->num_regions)
  {
    NOTICE_LOG(MEMMAP, "Tried to unmap a memory region without reserving a memory block first.");
    return false;
  }

  // there should be a mapping that matches the request exactly, find it
  lo = 0;
  hi = arena->num_regions;
  while (lo < hi)
  {
    const size_t mid = lo + (hi - lo) / 2;
    if (arena->regions[mid].m_start < address)
      lo = mid + 1;
    else
      hi = mid;
  }
  index = lo;
  if (index == arena->num_regions || arena->regions[index].m_start != address ||
      arena->regions[index].m_size != size)
  {
    // didn't find it, we were given bogus input
    NOTICE_LOG(MEMMAP, "Invalid address/size given to unmap.");
    return false;
  }
  arena->regions[index].m_is_mapped = false;
  if (!join)
    return true;

  // with the free one before it and the free one after it, whichever there are
  first = index;
  count = 1;
  total_size = size;
  if (index > 0 && !arena->regions[index - 1].m_is_mapped)
  {
    first = index - 1;
    count++;
    total_size += arena->regions[index - 1].m_size;
  }
  if (index + 1 < arena->num_regions && !arena->regions[index + 1].m_is_mapped)
  {
    count++;
    total_size += arena->regions[index + 1].m_size;
  }
  if (count == 1)
    return true;
  if (!VirtualFree(arena->regions[first].m_start, total_size,
                   MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS))
  {
    NOTICE_LOG(MEMMAP, "Region coalescing failed: %s", common_last_error_string().str);
    return false;
  }
  arena->regions[first].m_size = total_size;
  mem_arena_erase_regions(arena, first + 1, count - 1);
  return true;
}

void mem_arena_unmap_from_memory_region(mem_arena_t* arena, void* view, size_t size)
{
  if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
  {
    if (reinterpret_cast<PUnmapViewOfFileEx>(arena->memory_functions.m_address_UnmapViewOfFileEx)(
            view, MEM_PRESERVE_PLACEHOLDER))
    {
      // A single page, as the game's page table maps them, stays split: the next mapping there
      // replaces its placeholder as it is, with no call to split it and none here to join it.
      // EnsureSplitRegionForMapping joins them when something larger is mapped over them.
      if (!mem_arena_join_regions_after_unmap(arena, view, size, size > SINGLE_PAGE_SIZE))
        PanicAlert("Joining memory region failed.");
    }
    else
    {
      PanicAlert("Unmapping memory region failed: %s", common_last_error_string().str);
    }
    return;
  }

  UnmapViewOfFile(view);
}

size_t mem_arena_page_size(const mem_arena_t* arena)
{
  SYSTEM_INFO si;
  GetSystemInfo(&si);

  if (!arena->memory_functions.m_address_MapViewOfFile3)
  {
    // In this case, we can only map pages that are 64K aligned.
    // See https://devblogs.microsoft.com/oldnewthing/20031008-00/?p=42223
    return si.dwPageSize > 64 * 1024 ? size_t(si.dwPageSize) : size_t(64 * 1024);
  }

  return si.dwPageSize;
}

void lazy_region_construct(lazy_region_t* region)
{
  region->memory = NULL;
  region->size = 0;
  region->zero_block = NULL;
  region->writable_block_handles = NULL;
  region->num_writable_blocks = 0;
  InitWindowsMemoryFunctions(&region->memory_functions);
}

void lazy_region_destroy(lazy_region_t* region)
{
  lazy_region_release(region);
  FreeWindowsMemoryFunctions(&region->memory_functions);
}

void* lazy_region_create(lazy_region_t* region, size_t size)
{
  ASSERT(!region->memory);

  if (size == 0)
    return nullptr;

  if (!region->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
    return nullptr;

  // reserve block of memory
  const size_t memory_size = Common::AlignUp(size, LAZY_REGION_BLOCK_SIZE);
  const size_t block_count = memory_size / LAZY_REGION_BLOCK_SIZE;
  u8* memory = static_cast<u8*>(reinterpret_cast<PVirtualAlloc2>(
      region->memory_functions.m_address_VirtualAlloc2)(nullptr, nullptr, memory_size,
                                                        MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                                        PAGE_NOACCESS, nullptr, 0));
  if (!memory)
  {
    NOTICE_LOG(MEMMAP, "Memory reservation of %" PRIu64 " bytes failed.", (u64)size);
    return nullptr;
  }

  // split into individual block-sized regions
  for (size_t i = 0; i < block_count - 1; ++i)
  {
    if (!VirtualFree(memory + i * LAZY_REGION_BLOCK_SIZE, LAZY_REGION_BLOCK_SIZE,
                     MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
    {
      NOTICE_LOG(MEMMAP, "Region splitting failed: %s", common_last_error_string().str);

      // release every split block as well as the remaining unsplit one
      for (size_t j = 0; j < i + 1; ++j)
        VirtualFree(memory + j * LAZY_REGION_BLOCK_SIZE, 0, MEM_RELEASE);

      return nullptr;
    }
  }

  region->memory = memory;
  region->size = memory_size;

  // allocate a single block of real memory in the page file
  HANDLE zero_block = CreateFileMapping(INVALID_HANDLE_VALUE, nullptr, PAGE_READONLY,
                                        GetHighDWORD(LAZY_REGION_BLOCK_SIZE),
                                        GetLowDWORD(LAZY_REGION_BLOCK_SIZE), nullptr);
  if (zero_block == nullptr)
  {
    NOTICE_LOG(MEMMAP, "CreateFileMapping() failed for zero block: %s",
               common_last_error_string().str);
    lazy_region_release(region);
    return nullptr;
  }

  region->zero_block = zero_block;

  // map the zero page into every block
  for (size_t i = 0; i < block_count; ++i)
  {
    void* result =
        reinterpret_cast<PMapViewOfFile3>(region->memory_functions.m_address_MapViewOfFile3)(
            zero_block, nullptr, memory + i * LAZY_REGION_BLOCK_SIZE, 0, LAZY_REGION_BLOCK_SIZE,
            MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, nullptr, 0);
    if (!result)
    {
      NOTICE_LOG(MEMMAP, "Mapping the zero block failed: %s", common_last_error_string().str);
      lazy_region_release(region);
      return nullptr;
    }
  }

  region->writable_block_handles = static_cast<void**>(std::calloc(block_count, sizeof(void*)));
  if (!region->writable_block_handles)
  {
    lazy_region_release(region);
    return nullptr;
  }
  region->num_writable_blocks = block_count;

  return memory;
}

void lazy_region_clear(lazy_region_t* region)
{
  ASSERT(region->memory);
  u8* const memory = static_cast<u8*>(region->memory);

  // reset every writable block back to the zero block
  for (size_t i = 0; i < region->num_writable_blocks; ++i)
  {
    if (region->writable_block_handles[i] == nullptr)
      continue;

    // unmap the writable block
    if (!reinterpret_cast<PUnmapViewOfFileEx>(region->memory_functions.m_address_UnmapViewOfFileEx)(
            memory + i * LAZY_REGION_BLOCK_SIZE, MEM_PRESERVE_PLACEHOLDER))
    {
      PanicAlert("Failed to unmap the writable block: %s", common_last_error_string().str);
    }

    // free the writable block
    if (!CloseHandle(region->writable_block_handles[i]))
    {
      PanicAlert("Failed to free the writable block: %s", common_last_error_string().str);
    }
    region->writable_block_handles[i] = nullptr;

    // map the zero block
    void* map_result =
        reinterpret_cast<PMapViewOfFile3>(region->memory_functions.m_address_MapViewOfFile3)(
            region->zero_block, nullptr, memory + i * LAZY_REGION_BLOCK_SIZE, 0,
            LAZY_REGION_BLOCK_SIZE, MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, nullptr, 0);
    if (!map_result)
    {
      PanicAlert("Failed to re-map the zero block: %s", common_last_error_string().str);
    }
  }
}

void lazy_region_release(lazy_region_t* region)
{
  if (region->memory)
  {
    // unmap all pages and release the not-zero block handles
    u8* const memory = static_cast<u8*>(region->memory);
    for (size_t i = 0; i < region->num_writable_blocks; ++i)
    {
      reinterpret_cast<PUnmapViewOfFileEx>(region->memory_functions.m_address_UnmapViewOfFileEx)(
          memory + i * LAZY_REGION_BLOCK_SIZE, MEM_PRESERVE_PLACEHOLDER);
      if (region->writable_block_handles[i])
      {
        CloseHandle(region->writable_block_handles[i]);
        region->writable_block_handles[i] = nullptr;
      }
    }
  }
  if (region->zero_block)
  {
    CloseHandle(region->zero_block);
    region->zero_block = nullptr;
  }
  if (region->memory)
  {
    u8* const memory = static_cast<u8*>(region->memory);
    const size_t block_count = region->size / LAZY_REGION_BLOCK_SIZE;
    for (size_t i = 0; i < block_count; ++i)
      VirtualFree(memory + i * LAZY_REGION_BLOCK_SIZE, 0, MEM_RELEASE);
    region->memory = nullptr;
    region->size = 0;
  }
  std::free(region->writable_block_handles);
  region->writable_block_handles = NULL;
  region->num_writable_blocks = 0;
}

void lazy_region_make_block_writable(lazy_region_t* region, size_t block_index)
{
  u8* const memory = static_cast<u8*>(region->memory);

  // unmap the zero block
  if (!reinterpret_cast<PUnmapViewOfFileEx>(region->memory_functions.m_address_UnmapViewOfFileEx)(
          memory + block_index * LAZY_REGION_BLOCK_SIZE, MEM_PRESERVE_PLACEHOLDER))
  {
    PanicAlert("Failed to unmap the zero block: %s", common_last_error_string().str);
    return;
  }

  // allocate a fresh block to map
  HANDLE block = CreateFileMapping(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                   GetHighDWORD(LAZY_REGION_BLOCK_SIZE),
                                   GetLowDWORD(LAZY_REGION_BLOCK_SIZE), nullptr);
  if (block == nullptr)
  {
    PanicAlert("CreateFileMapping() failed for writable block: %s", common_last_error_string().str);
    return;
  }

  // map the new block
  void* map_result =
      reinterpret_cast<PMapViewOfFile3>(region->memory_functions.m_address_MapViewOfFile3)(
          block, nullptr, memory + block_index * LAZY_REGION_BLOCK_SIZE, 0, LAZY_REGION_BLOCK_SIZE,
          MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0);
  if (!map_result)
  {
    PanicAlert("Failed to map the writable block: %s", common_last_error_string().str);
    CloseHandle(block);
    return;
  }

  region->writable_block_handles[block_index] = block;
}
