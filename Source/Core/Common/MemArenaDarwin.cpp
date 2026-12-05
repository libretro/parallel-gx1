// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/MemArena.h"

#include <unistd.h>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"

void mem_arena_construct(mem_arena_t* arena)
{
  arena->shm_address = 0;
  arena->shm_size = 0;
  arena->shm_entry = MACH_PORT_NULL;
  arena->region_address = 0;
  arena->region_size = 0;
}

void mem_arena_destroy(mem_arena_t* arena)
{
  (void)arena;
}

void mem_arena_grab_shm_segment(mem_arena_t* arena, size_t size, const char* base_name)
{
  kern_return_t retval =
      vm_allocate(mach_task_self(), &arena->shm_address, size, VM_FLAGS_ANYWHERE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "GrabSHMSegment failed: vm_allocate returned %#x",
              static_cast<unsigned>(retval));

    arena->shm_address = 0;

    return;
  }

  memory_object_size_t entry_size = size;
  // Large anonymous mappings are split into 128 MB chunks. Without MAP_MEM_VM_SHARE,
  // mach_make_memory_entry_64 will only return an entry spanning the first chunk.
  // Attempting to map through that entry will fail if it extends beyond the 128 MB
  // boundary, which can happen when the sizes of MEM1/MEM2 are overridden.
  constexpr vm_prot_t prot = VM_PROT_READ | VM_PROT_WRITE | MAP_MEM_VM_SHARE;

  retval = mach_make_memory_entry_64(mach_task_self(), &entry_size, arena->shm_address, prot,
                                     &arena->shm_entry, MACH_PORT_NULL);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "GrabSHMSegment failed: mach_make_memory_entry_64 returned %#x",
              static_cast<unsigned>(retval));

    arena->shm_address = 0;
    arena->shm_entry = MACH_PORT_NULL;

    return;
  }

  arena->shm_size = size;
}

void mem_arena_release_shm_segment(mem_arena_t* arena)
{
  if (arena->shm_entry != MACH_PORT_NULL)
  {
    mach_port_deallocate(mach_task_self(), arena->shm_entry);
  }

  if (arena->shm_address != 0)
  {
    vm_deallocate(mach_task_self(), arena->shm_address, arena->shm_size);
  }

  arena->shm_address = 0;
  arena->shm_size = 0;
  arena->shm_entry = MACH_PORT_NULL;
}

void* mem_arena_create_view(mem_arena_t* arena, s64 offset, size_t size)
{
  if (arena->shm_address == 0)
  {
    ERROR_LOG(MEMMAP, "CreateView failed: no shared memory segment allocated");
    return nullptr;
  }

  vm_address_t address = 0;
  constexpr vm_prot_t prot = VM_PROT_READ | VM_PROT_WRITE;

  kern_return_t retval = vm_map(mach_task_self(), &address, size, 0, VM_FLAGS_ANYWHERE,
                                arena->shm_entry, offset, false, prot, prot, VM_INHERIT_DEFAULT);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "CreateView failed: vm_map returned %#x", static_cast<unsigned>(retval));
    return nullptr;
  }

  return reinterpret_cast<void*>(address);
}

void mem_arena_release_view(mem_arena_t* arena, void* view, size_t size)
{
  vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(view), size);
}

u8* mem_arena_reserve_memory_region(mem_arena_t* arena, size_t memory_size)
{
  vm_address_t address = 0;

  kern_return_t retval = vm_allocate(mach_task_self(), &address, memory_size, VM_FLAGS_ANYWHERE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "ReserveMemoryRegion: vm_allocate returned %#x",
              static_cast<unsigned>(retval));
    return nullptr;
  }

  retval = vm_protect(mach_task_self(), address, memory_size, true, VM_PROT_NONE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "ReserveMemoryRegion failed: vm_prot returned %#x",
              static_cast<unsigned>(retval));
    return nullptr;
  }

  arena->region_address = address;
  arena->region_size = memory_size;

  return reinterpret_cast<u8*>(arena->region_address);
}

void mem_arena_release_memory_region(mem_arena_t* arena)
{
  if (arena->region_address != 0)
  {
    vm_deallocate(mach_task_self(), arena->region_address, arena->region_size);
  }

  arena->region_address = 0;
  arena->region_size = 0;
}

void* mem_arena_map_in_memory_region(mem_arena_t* arena, s64 offset, size_t size, void* base,
                                     bool writeable)
{
  if (arena->shm_address == 0)
  {
    ERROR_LOG(MEMMAP, "MapInMemoryRegion failed: no shared memory segment allocated");
    return nullptr;
  }

  vm_address_t address = reinterpret_cast<vm_address_t>(base);
  vm_prot_t prot = VM_PROT_READ;
  if (writeable)
    prot |= VM_PROT_WRITE;

  kern_return_t retval = vm_map(mach_task_self(), &address, size, 0,
                                VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, arena->shm_entry, offset,
                                false, prot, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_DEFAULT);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "MapInMemoryRegion failed: vm_map returned %#x",
              static_cast<unsigned>(retval));
    return nullptr;
  }

  return reinterpret_cast<void*>(address);
}

bool mem_arena_change_mapping_protection(mem_arena_t* arena, void* view, size_t size,
                                         bool writeable)
{
  vm_address_t address = reinterpret_cast<vm_address_t>(view);
  vm_prot_t prot = VM_PROT_READ;
  if (writeable)
    prot |= VM_PROT_WRITE;

  kern_return_t retval = vm_protect(mach_task_self(), address, size, false, prot);
  if (retval != KERN_SUCCESS)
    ERROR_LOG(MEMMAP, "ChangeMappingProtection failed: vm_protect returned %#x",
              static_cast<unsigned>(retval));

  return retval == KERN_SUCCESS;
}

void mem_arena_unmap_from_memory_region(mem_arena_t* arena, void* view, size_t size)
{
  vm_address_t address = reinterpret_cast<vm_address_t>(view);

  kern_return_t retval =
      vm_allocate(mach_task_self(), &address, size, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "UnmapFromMemoryRegion failed: vm_allocate returned %#x",
              static_cast<unsigned>(retval));
    return;
  }

  retval = vm_protect(mach_task_self(), address, size, true, VM_PROT_NONE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "UnmapFromMemoryRegion failed: vm_prot returned %#x",
              static_cast<unsigned>(retval));
  }
}

size_t mem_arena_page_size(const mem_arena_t* arena)
{
  return getpagesize();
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

  vm_address_t memory = 0;

  kern_return_t retval = vm_allocate(mach_task_self(), &memory, size, VM_FLAGS_ANYWHERE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "Failed to allocate memory space: %#x", static_cast<unsigned>(retval));
    return nullptr;
  }

  region->memory = reinterpret_cast<void*>(memory);
  region->size = size;

  return region->memory;
}

void lazy_region_clear(lazy_region_t* region)
{
  ASSERT(region->memory);

  vm_address_t new_memory = reinterpret_cast<vm_address_t>(region->memory);

  kern_return_t retval =
      vm_allocate(mach_task_self(), &new_memory, region->size, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
  if (retval != KERN_SUCCESS)
  {
    ERROR_LOG(MEMMAP, "Failed to reallocate memory space: %#x", static_cast<unsigned>(retval));

    region->memory = nullptr;

    return;
  }

  region->memory = reinterpret_cast<void*>(new_memory);
}

void lazy_region_release(lazy_region_t* region)
{
  if (region->memory)
  {
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(region->memory), region->size);
  }

  region->memory = nullptr;
  region->size = 0;
}
