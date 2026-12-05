// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// NOTE:
// These functions are primarily used by the interpreter versions of the LoadStore instructions.
// However, if a JITed instruction (for example lwz) wants to access a bad memory area that call
// may be redirected here (for example to Read_U32()).

#include "Core/HW/Memmap.h"

#include <bit>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <tuple>

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemArena.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/MemoryInterface.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WII_IPC.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/PixelEngine.h"

namespace Memory
{
MemoryManager::MemoryManager(Core::System& system)
    : m_page_size(static_cast<u32>(m_arena.GetPageSize())),
      m_guest_pages_per_host_page(m_page_size / PowerPC::HW_PAGE_SIZE),
      m_host_page_type(GetHostPageTypeForPageSize(m_page_size)), m_system(system)
{
}

MemoryManager::~MemoryManager()
{
  FreePageTables();
  delete m_mmio_mapping;
}

void MemoryManager::FreePageTables()
{
  u32 i;
  for (i = 0; i < PAGE_BLOCKS; i++)
  {
    if (!m_page_table_view_pool)
      std::free(m_page_table_views[i]);
    m_page_table_views[i] = nullptr;
    m_page_table_view_counts[i] = 0;
    std::free(m_large_readable_pages[i]);
    m_large_readable_pages[i] = nullptr;
    std::free(m_large_writeable_pages[i]);
    m_large_writeable_pages[i] = nullptr;
  }
  std::free(m_page_table_view_pool);
  m_page_table_view_pool = nullptr;
}

void MemoryManager::UnmapDBATViews()
{
  u32 i;
  for (i = 0; i < m_dbat_view_count; i++)
    m_arena.UnmapFromMemoryRegion(m_dbat_views[i].mapped_pointer, m_dbat_views[i].mapped_size);
  m_dbat_view_count = 0;
}

// The view of the page at logical_address; with create, its block allocated if need be.
LogicalMemoryView* MemoryManager::GetPageTableView(u32 logical_address, bool create)
{
  const u32 page = logical_address >> 12;
  LogicalMemoryView* block = m_page_table_views[page >> PAGE_BLOCK_SHIFT];
  if (!block)
  {
    if (!create)
      return nullptr;
    block = static_cast<LogicalMemoryView*>(
        std::calloc(PAGE_BLOCK_SIZE, sizeof(LogicalMemoryView)));
    if (!block)
      return nullptr;
    m_page_table_views[page >> PAGE_BLOCK_SHIFT] = block;
  }
  return &block[page & (PAGE_BLOCK_SIZE - 1)];
}

MemoryManager::HostPageType MemoryManager::GetHostPageTypeForPageSize(u32 page_size)
{
  if (!std::has_single_bit(page_size))
    return HostPageType::Unsupported;

  return page_size > PowerPC::HW_PAGE_SIZE ? HostPageType::LargePages : HostPageType::SmallPages;
}

void MemoryManager::InitMMIO(Core::System& system)
{
  delete m_mmio_mapping;
  m_mmio_mapping = new MMIO::Mapping();

  cp_register_mmio(&system.GetCommandProcessor(), m_mmio_mapping, 0x0C000000);
  pe_register_mmio(&system.GetPixelEngine(), m_mmio_mapping, 0x0C001000);
  vi_register_mmio(&system.GetVideoInterface(), m_mmio_mapping, 0x0C002000);
  pi_register_mmio(&system.GetProcessorInterface(), m_mmio_mapping, 0x0C003000);
  mi_register_mmio(&system.GetMemoryInterface(), m_mmio_mapping, 0x0C004000);
  dspi_register_mmio(&system.GetDSP(), m_mmio_mapping, 0x0C005000);
  system.GetDVDInterface().RegisterMMIO(m_mmio_mapping, 0x0C006000, false);
  si_register_mmio(&system.GetSerialInterface(), m_mmio_mapping, 0x0C006400);
  exi_register_mmio(&system.GetExpansionInterface(), m_mmio_mapping, 0x0C006800);
  ai_register_mmio(&system.GetAudioInterface(), m_mmio_mapping, 0x0C006C00);
  if (system.IsWii())
  {
    wii_ipc_register_mmio(&system.GetWiiIPC(), m_mmio_mapping, 0x0D000000);
    system.GetDVDInterface().RegisterMMIO(m_mmio_mapping, 0x0D006000, true);
    si_register_mmio(&system.GetSerialInterface(), m_mmio_mapping, 0x0D006400);
    exi_register_mmio(&system.GetExpansionInterface(), m_mmio_mapping, 0x0D006800);
    ai_register_mmio(&system.GetAudioInterface(), m_mmio_mapping, 0x0D006C00);
  }
}

void MemoryManager::Init()
{
  const auto get_mem1_size = [this] {
    if (Config::Get(Config::MAIN_RAM_OVERRIDE_ENABLE))
      return Config::Get(Config::MAIN_MEM1_SIZE);
    // The simulated memory size in the game's header was originally used to ask the Apploader to
    // simulate a smaller memory size than that in development systems. That is, it could make the
    // 48 MiB devkit act like a 24 MiB retail console during testing, or any other config.
    //
    // Dolphin is reusing this as a signal to automatically adjust the emulated memory size. The
    // upper bound is clamped to 64 MiB (maximum supported by Flipper's memory controller),
    // reflecting Apploader behaviour of clamping the simulated size to physical memory size. It is
    // never desired to emulate less than a retail console, so the lower bound is clapped to 24 MiB.
    const u32 size = m_system.GetSimulatedMemorySize();
    return size < MEM1_SIZE_RETAIL ? MEM1_SIZE_RETAIL : size > MEM1_SIZE_MAX ? MEM1_SIZE_MAX : size;
  };
  const auto get_mem2_size = [] {
    if (Config::Get(Config::MAIN_RAM_OVERRIDE_ENABLE))
      return Config::Get(Config::MAIN_MEM2_SIZE);
    return Memory::MEM2_SIZE_RETAIL;
  };
  m_ram_size_real = get_mem1_size();
  m_ram_size = MathUtil::NextPowerOf2(GetRamSizeReal());
  m_ram_mask = GetRamSize() - 1;
  m_fakevmem_size = 0x02000000;
  m_fakevmem_mask = GetFakeVMemSize() - 1;
  m_l1_cache_size = 0x00040000;
  m_l1_cache_mask = GetL1CacheSize() - 1;
  m_exram_size_real = get_mem2_size();
  m_exram_size = MathUtil::NextPowerOf2(GetExRamSizeReal());
  m_exram_mask = GetExRamSize() - 1;

  m_physical_regions[0] = PhysicalMemoryRegion{
      &m_ram, 0x00000000, GetRamSize(), PhysicalMemoryRegion::ALWAYS, 0, false};
  m_physical_regions[1] = PhysicalMemoryRegion{
      &m_l1_cache, 0xE0000000, GetL1CacheSize(), PhysicalMemoryRegion::ALWAYS, 0, false};
  m_physical_regions[2] = PhysicalMemoryRegion{
      &m_fake_vmem, 0x7E000000, GetFakeVMemSize(), PhysicalMemoryRegion::FAKE_VMEM, 0, false};
  m_physical_regions[3] = PhysicalMemoryRegion{
      &m_exram, 0x10000000, GetExRamSize(), PhysicalMemoryRegion::WII_ONLY, 0, false};

  const bool wii = m_system.IsWii();
  const bool mmu = m_system.IsMMUMode();

  // If MMU is turned off in GameCube mode, turn on fake VMEM hack.
  const bool fake_vmem = !wii && !mmu;

  u32 mem_size = 0;
  for (PhysicalMemoryRegion& region : m_physical_regions)
  {
    if (!wii && (region.flags & PhysicalMemoryRegion::WII_ONLY))
      continue;
    if (!fake_vmem && (region.flags & PhysicalMemoryRegion::FAKE_VMEM))
      continue;

    region.shm_position = mem_size;
    region.active = true;
    mem_size += region.size;
  }
  m_arena.GrabSHMSegment(mem_size, "dolphin-emu");

  memset(m_physical_page_mappings, 0, sizeof(m_physical_page_mappings));

  // Create an anonymous view of the physical memory
  for (const PhysicalMemoryRegion& region : m_physical_regions)
  {
    if (!region.active)
      continue;

    *region.out_pointer = (u8*)m_arena.CreateView(region.shm_position, region.size);

    if (!*region.out_pointer)
    {
      PanicAlert(
          "Memory::Init(): Failed to create view for physical region at 0x%08X (size 0x%08X).",
          region.physical_address, region.size);
      exit(0);
    }

    for (u32 i = 0; i < region.size; i += PowerPC::BAT_PAGE_SIZE)
    {
      const size_t index = (i + region.physical_address) >> PowerPC::BAT_INDEX_SHIFT;
      m_physical_page_mappings[index] = *region.out_pointer + i;
    }
  }

  m_physical_page_mappings_base = reinterpret_cast<u8*>(m_physical_page_mappings);
  m_logical_page_mappings_base = reinterpret_cast<u8*>(m_logical_page_mappings);
  /* every view is of a segment the system just made, which it fills with zeroes: the memory is
   * not written here, so no page is touched before the game touches it */

  INFO_LOG(MEMMAP, "Memory system initialized. RAM at %p", static_cast<const void*>(m_ram));
  m_is_initialized = true;
}

bool MemoryManager::IsAddressInFastmemArea(const u8* address) const
{
  return address >= m_fastmem_arena && address < m_fastmem_arena + m_fastmem_arena_size;
}

bool MemoryManager::InitFastmemArena()
{
  // Here we set up memory mappings for fastmem. The basic idea of fastmem is that we reserve 4 GiB
  // of virtual memory and lay out the addresses within that 4 GiB range just like the memory map of
  // the emulated system. This lets the JIT emulate PPC load/store instructions by translating a PPC
  // address to a host address as follows and then using a regular load/store instruction:
  //
  // RMEM = ppcState.msr.DR ? m_logical_base : m_physical_base
  // host_address = RMEM + u32(ppc_address_base + ppc_address_offset)
  //
  // If the resulting host address is backed by real memory, the memory access will simply work.
  // If not, a segfault handler will backpatch the JIT code to instead call functions in MMU.cpp.
  // This way, most memory accesses will be super fast. We do pay a performance penalty for memory
  // accesses that need special handling, but they're rare enough that it's very beneficial overall.
  //
  // Note: Jit64 (but not JitArm64) sometimes takes a shortcut when computing addresses and skips
  // the cast to u32 that you see in the pseudocode above. When this happens, ppc_address_base
  // is a 32-bit value stored in a 64-bit register (which effectively makes it behave like an
  // unsigned 32-bit value), and ppc_address_offset is a signed 32-bit integer encoded directly
  // into the load/store instruction. This can cause us to undershoot or overshoot the intended
  // 4 GiB range by at most 2 GiB in either direction. So, make sure we have 2 GiB of guard pages
  // on each side of each 4 GiB range.
  //
  // We need two 4 GiB ranges, one for PPC addresses with address translation disabled
  // (m_physical_base) and one for PPC addresses with address translation enabled (m_logical_base),
  // so our memory map ends up looking like this:
  //
  // 2 GiB guard
  // 4 GiB view for disabled address translation
  // 2 GiB guard
  // 4 GiB view for enabled address translation
  // 2 GiB guard

  constexpr size_t ppc_view_size = 0x1'0000'0000;
  constexpr size_t guard_size = 0x8000'0000;
  constexpr size_t memory_size = ppc_view_size * 2 + guard_size * 3;

  m_fastmem_arena = m_arena.ReserveMemoryRegion(memory_size);
  if (!m_fastmem_arena)
  {
    PanicAlert("Memory::InitFastmemArena(): Failed finding a memory base.");
    return false;
  }

  m_physical_base = m_fastmem_arena + guard_size;
  m_logical_base = m_fastmem_arena + ppc_view_size + guard_size * 2;

  for (const PhysicalMemoryRegion& region : m_physical_regions)
  {
    if (!region.active)
      continue;

    void* base = m_physical_base + region.physical_address;
    void* view = m_arena.MapInMemoryRegion(region.shm_position, region.size, base, true);

    if (base != view)
    {
      PanicAlert("Memory::InitFastmemArena(): Failed to map memory region at 0x%08X "
                 "(size 0x%08X) into physical fastmem region.",
                 region.physical_address, region.size);
      return false;
    }
  }

  /* every logical page's view, before the game maps any: blocks allocated in play otherwise */
  m_page_table_view_pool = static_cast<LogicalMemoryView*>(
      std::calloc(static_cast<size_t>(PAGE_BLOCKS) * PAGE_BLOCK_SIZE, sizeof(LogicalMemoryView)));
  if (m_page_table_view_pool)
  {
    u32 i;
    for (i = 0; i < PAGE_BLOCKS; i++)
      m_page_table_views[i] = m_page_table_view_pool + static_cast<size_t>(i) * PAGE_BLOCK_SIZE;
  }

  m_is_fastmem_arena_initialized = true;
  m_fastmem_arena_size = memory_size;
  return true;
}

void MemoryManager::UpdateDBATMappings(const PowerPC::BatTable& dbat_table)
{
  UnmapDBATViews();

  RemoveAllPageTableMappings();

  memset(m_logical_page_mappings, 0, sizeof(m_logical_page_mappings));

  for (u32 i = 0; i < PowerPC::BAT_PAGE_COUNT; ++i)
  {
    if (dbat_table[i] & PowerPC::BAT_PHYSICAL_BIT)
    {
      u32 logical_address = i << PowerPC::BAT_INDEX_SHIFT;
      u32 logical_size = PowerPC::BAT_PAGE_SIZE;
      u32 translated_address = dbat_table[i] & PowerPC::BAT_RESULT_MASK;

#ifndef IPHONEOS
      while (i + 1 < PowerPC::BAT_PAGE_COUNT)
      {
        if (!(dbat_table[i + 1] & PowerPC::BAT_PHYSICAL_BIT))
        {
          ++i;
          break;
        }

        if ((dbat_table[i + 1] & PowerPC::BAT_RESULT_MASK) != translated_address + logical_size)
          break;

        ++i;
        logical_size += PowerPC::BAT_PAGE_SIZE;
      }
#endif

      for (const auto& physical_region : m_physical_regions)
      {
        if (!physical_region.active)
          continue;

        u32 mapping_address = physical_region.physical_address;
        u32 mapping_end = mapping_address + physical_region.size;
        u32 intersection_start =
            mapping_address > translated_address ? mapping_address : translated_address;
        u32 intersection_end = mapping_end < translated_address + logical_size ?
                                   mapping_end :
                                   translated_address + logical_size;
        if (intersection_start < intersection_end)
        {
          // Found an overlapping region; map it.
          u32 mapped_logical_address = logical_address + intersection_start - translated_address;
          u32 mapped_size = intersection_end - intersection_start;

          if (m_is_fastmem_arena_initialized)
          {
            u32 position = physical_region.shm_position + intersection_start - mapping_address;
            u8* base = m_logical_base + mapped_logical_address;

            void* mapped_pointer = m_arena.MapInMemoryRegion(position, mapped_size, base, true);
            if (!mapped_pointer)
            {
              PanicAlert("Memory::UpdateDBATMappings(): Failed to map memory region at 0x%08X "
                         "(size 0x%08X) into logical fastmem region at 0x%08X.",
                         intersection_start, mapped_size, logical_address);
              continue;
            }
            if (m_dbat_view_count == MAX_DBAT_VIEWS)
            {
              // the view stays unmapped: accesses through it take the slow path
              ERROR_LOG(MEMMAP, "Too many DBAT views; 0x%08X not mapped.", logical_address);
              m_arena.UnmapFromMemoryRegion(mapped_pointer, mapped_size);
              continue;
            }
            m_dbat_views[m_dbat_view_count++] = LogicalMemoryView{mapped_pointer, mapped_size};
          }

          u32 bat_index = mapped_logical_address / PowerPC::BAT_PAGE_SIZE;
          u8* target_address = *physical_region.out_pointer + intersection_start - mapping_address;
          for (u32 j = 0; j < mapped_size / PowerPC::BAT_PAGE_SIZE; ++j)
            m_logical_page_mappings[bat_index + j] = target_address + j * PowerPC::BAT_PAGE_SIZE;
        }
      }
    }
  }
}

void MemoryManager::AddPageTableMapping(u32 logical_address, u32 translated_address, bool writeable)
{
  if (!m_is_fastmem_arena_initialized)
    return;

  switch (m_host_page_type)
  {
  case HostPageType::SmallPages:
    return AddHostPageTableMapping(logical_address, translated_address, writeable,
                                   PowerPC::HW_PAGE_SIZE);
  case HostPageType::LargePages:
    return TryAddLargePageTableMapping(logical_address, translated_address, writeable);
  default:
    return;
  }
}

void MemoryManager::TryAddLargePageTableMapping(u32 logical_address, u32 translated_address,
                                                bool writeable)
{
  const bool add_readable =
      TryAddLargePageTableMapping(logical_address, translated_address, m_large_readable_pages);

  const bool add_writeable =
      writeable &&
      TryAddLargePageTableMapping(logical_address, translated_address, m_large_writeable_pages);

  if (add_readable || add_writeable)
  {
    AddHostPageTableMapping(logical_address & ~(m_page_size - 1),
                            translated_address & ~(m_page_size - 1), add_writeable, m_page_size);
  }
}

bool MemoryManager::TryAddLargePageTableMapping(u32 logical_address, u32 translated_address,
                                                u32** table)
{
  // the host page's guest pages are consecutive in one block, as a host page is a power of two
  // guest pages, no more than a block
  const u32 host_page_guest_index = (logical_address & ~(m_page_size - 1)) >> 12;
  u32* block = table[host_page_guest_index >> PAGE_BLOCK_SHIFT];
  if (!block)
  {
    u32 i;
    block = static_cast<u32*>(std::malloc(PAGE_BLOCK_SIZE * sizeof(u32)));
    if (!block)
      return false;
    for (i = 0; i < PAGE_BLOCK_SIZE; i++)
      block[i] = INVALID_MAPPING;
    table[host_page_guest_index >> PAGE_BLOCK_SHIFT] = block;
  }

  u32* const entries = block + (host_page_guest_index & (PAGE_BLOCK_SIZE - 1));
  entries[(logical_address & (m_page_size - 1)) / PowerPC::HW_PAGE_SIZE] = translated_address;

  return CanCreateHostMappingForGuestPages(entries);
}

bool MemoryManager::CanCreateHostMappingForGuestPages(const u32* entries) const
{
  const u32 translated_address = entries[0];
  if ((translated_address & (m_page_size - 1)) != 0)
    return false;

  for (size_t i = 1; i < m_guest_pages_per_host_page; ++i)
  {
    if (entries[i] != translated_address + i * PowerPC::HW_PAGE_SIZE)
      return false;
  }

  return true;
}

void MemoryManager::AddHostPageTableMapping(u32 logical_address, u32 translated_address,
                                            bool writeable, u32 logical_size)
{
  for (const auto& physical_region : m_physical_regions)
  {
    if (!physical_region.active)
      continue;

    const u32 mapping_address = physical_region.physical_address;
    const u32 mapping_end = mapping_address + physical_region.size;
    const u32 intersection_start =
        mapping_address > translated_address ? mapping_address : translated_address;
    const u32 intersection_end = mapping_end < translated_address + logical_size ?
                                     mapping_end :
                                     translated_address + logical_size;
    if (intersection_start >= intersection_end)
      continue;

    // Found an overlapping region; map it.
    const u32 position = physical_region.shm_position + intersection_start - mapping_address;
    u8* const base = m_logical_base + logical_address + intersection_start - translated_address;
    const u32 mapped_size = intersection_end - intersection_start;

    LogicalMemoryView* const view = GetPageTableView(logical_address, true);
    if (!view)
      continue;
    if (view->mapped_pointer)
    {
      // Update the protection of an existing mapping.
      if (view->mapped_pointer == base && view->mapped_size == mapped_size)
      {
        if (!m_arena.ChangeMappingProtection(base, mapped_size, writeable))
        {
          PanicAlert("Memory::AddPageTableMapping(): Failed to change protection for memory "
                     "region at 0x%08X (size 0x%08X, logical fastmem region at 0x%08X).",
                     intersection_start, mapped_size, logical_address);
        }
        else
        {
          view->writeable = writeable;
        }
      }
    }
    else
    {
      // Create a new mapping.
      void* const mapped_pointer =
          m_arena.MapInMemoryRegion(position, mapped_size, base, writeable);
      if (!mapped_pointer)
      {
        PanicAlert("Memory::AddPageTableMapping(): Failed to map memory region at 0x%08X "
                   "(size 0x%08X) into logical fastmem region at 0x%08X.",
                   intersection_start, mapped_size, logical_address);
        continue;
      }
      *view = LogicalMemoryView{mapped_pointer, mapped_size, writeable};
      m_page_table_view_counts[(logical_address >> 12) >> PAGE_BLOCK_SHIFT]++;
    }
  }
}

void MemoryManager::RemovePageTableMappings(const u32* logical_addresses, size_t count)
{
  size_t i;
  switch (m_host_page_type)
  {
  case HostPageType::SmallPages:
    for (i = 0; i < count; i++)
      RemoveHostPageTableMapping(logical_addresses[i]);
    return;
  case HostPageType::LargePages:
    for (i = 0; i < count; i++)
      RemoveLargePageTableMapping(logical_addresses[i]);
    return;
  default:
    return;
  }
}

void MemoryManager::RemoveLargePageTableMapping(u32 logical_address)
{
  RemoveLargePageTableMapping(logical_address, m_large_readable_pages);
  RemoveLargePageTableMapping(logical_address, m_large_writeable_pages);

  RemoveHostPageTableMapping(logical_address & ~(m_page_size - 1));
}

void MemoryManager::RemoveLargePageTableMapping(u32 logical_address, u32** table)
{
  const u32 page = logical_address >> 12;
  u32* const block = table[page >> PAGE_BLOCK_SHIFT];
  if (block)
    block[page & (PAGE_BLOCK_SIZE - 1)] = INVALID_MAPPING;
}

void MemoryManager::RemoveHostPageTableMapping(u32 logical_address)
{
  LogicalMemoryView* const view = GetPageTableView(logical_address, false);
  if (!view || !view->mapped_pointer)
    return;
  m_arena.UnmapFromMemoryRegion(view->mapped_pointer, view->mapped_size);
  view->mapped_pointer = nullptr;
  view->mapped_size = 0;
  view->writeable = false;
  m_page_table_view_counts[(logical_address >> 12) >> PAGE_BLOCK_SHIFT]--;
}

/* Whether the host page with the logical address has a mapping from the page table, and if it
 * can be written to */
bool MemoryManager::IsPageTableMapped(u32 logical_address, bool* writeable)
{
  const LogicalMemoryView* const view =
      m_is_fastmem_arena_initialized ?
          GetPageTableView(logical_address & ~(m_page_size - 1), false) :
          nullptr;
  if (!view || !view->mapped_pointer)
    return false;
  *writeable = view->writeable;
  return true;
}

void MemoryManager::RemoveAllPageTableMappings()
{
  u32 i, j;
  for (i = 0; i < PAGE_BLOCKS; i++)
  {
    LogicalMemoryView* const block = m_page_table_views[i];
    if (block && m_page_table_view_counts[i])
    {
      for (j = 0; j < PAGE_BLOCK_SIZE; j++)
      {
        if (!block[j].mapped_pointer)
          continue;
        m_arena.UnmapFromMemoryRegion(block[j].mapped_pointer, block[j].mapped_size);
        block[j].mapped_pointer = nullptr;
        block[j].mapped_size = 0;
        block[j].writeable = false;
      }
      m_page_table_view_counts[i] = 0;
    }
    // the blocks are kept, emptied
    if (m_large_readable_pages[i])
    {
      for (j = 0; j < PAGE_BLOCK_SIZE; j++)
        m_large_readable_pages[i][j] = INVALID_MAPPING;
    }
    if (m_large_writeable_pages[i])
    {
      for (j = 0; j < PAGE_BLOCK_SIZE; j++)
        m_large_writeable_pages[i][j] = INVALID_MAPPING;
    }
  }
}

void MemoryManager::DoState(PointerWrap& p)
{
  const u32 current_ram_size = GetRamSize();
  const u32 current_l1_cache_size = GetL1CacheSize();
  const bool current_have_fake_vmem = !!m_fake_vmem;
  const u32 current_fake_vmem_size = current_have_fake_vmem ? GetFakeVMemSize() : 0;
  const bool current_have_exram = !!m_exram;
  const u32 current_exram_size = current_have_exram ? GetExRamSize() : 0;

  u32 state_ram_size = current_ram_size;
  u32 state_l1_cache_size = current_l1_cache_size;
  bool state_have_fake_vmem = current_have_fake_vmem;
  u32 state_fake_vmem_size = current_fake_vmem_size;
  bool state_have_exram = current_have_exram;
  u32 state_exram_size = current_exram_size;

  p.Do(state_ram_size);
  p.Do(state_l1_cache_size);
  p.Do(state_have_fake_vmem);
  p.Do(state_fake_vmem_size);
  p.Do(state_have_exram);
  p.Do(state_exram_size);

  // If we're loading a savestate and any of the above differs between the savestate and the current
  // state, cancel the load. This is technically possible to support but would require a bunch of
  // reinitialization of things that depend on these.
  if (state_ram_size != current_ram_size || state_l1_cache_size != current_l1_cache_size ||
      state_have_fake_vmem != current_have_fake_vmem ||
      state_fake_vmem_size != current_fake_vmem_size || state_have_exram != current_have_exram ||
      state_exram_size != current_exram_size)
  {
    Core::DisplayMessage("State is incompatible with current memory settings (MMU and/or memory "
                         "overrides). Aborting load state.");
    p.SetVerifyMode();
    return;
  }

  p.DoArray(m_ram, current_ram_size);
  p.DoArray(m_l1_cache, current_l1_cache_size);
  p.DoMarker("Memory RAM");
  if (current_have_fake_vmem)
    p.DoArray(m_fake_vmem, current_fake_vmem_size);
  p.DoMarker("Memory FakeVMEM");
  if (current_have_exram)
    p.DoArray(m_exram, current_exram_size);
  p.DoMarker("Memory EXRAM");
}

void MemoryManager::Shutdown()
{
  ShutdownFastmemArena();

  m_is_initialized = false;
  for (const PhysicalMemoryRegion& region : m_physical_regions)
  {
    if (!region.active)
      continue;

    m_arena.ReleaseView(*region.out_pointer, region.size);
    *region.out_pointer = nullptr;
  }
  m_arena.ReleaseSHMSegment();
  delete m_mmio_mapping;
  m_mmio_mapping = nullptr;
  INFO_LOG(MEMMAP, "Memory system shut down.");
}

void MemoryManager::ShutdownFastmemArena()
{
  if (!m_is_fastmem_arena_initialized)
    return;

  for (const PhysicalMemoryRegion& region : m_physical_regions)
  {
    if (!region.active)
      continue;

    u8* base = m_physical_base + region.physical_address;
    m_arena.UnmapFromMemoryRegion(base, region.size);
  }

  UnmapDBATViews();
  RemoveAllPageTableMappings();

  m_arena.ReleaseMemoryRegion();

  FreePageTables();

  m_fastmem_arena = nullptr;
  m_fastmem_arena_size = 0;
  m_physical_base = nullptr;
  m_logical_base = nullptr;

  m_is_fastmem_arena_initialized = false;
}

u8* MemoryManager::GetPointerForRange(u32 address, size_t size) const
{
  size_t available;
  u8* const pointer = GetPointerAndSize(address, &available);

  if (pointer == nullptr)
  {
    // The address isn't in a valid memory region.
    // A panic alert has already been raised by GetPointer, so let's not raise another one.
    return nullptr;
  }

  if (available < size)
  {
    // The start address is in a valid region, but the end address is beyond the end of that region.
    PanicAlert("Oversized range in GetPointerForRange. %" PRIx64 " bytes at %#010x", (u64)size,
               address);
    return nullptr;
  }

  return pointer;
}

void MemoryManager::CopyFromEmu(void* data, u32 address, size_t size) const
{
  if (size == 0)
    return;

  void* pointer = GetPointerForRange(address, size);
  if (!pointer)
  {
    PanicAlert("Invalid range in CopyFromEmu. %" PRIx64 " bytes from %#010x", (u64)size, address);
    return;
  }
  memcpy(data, pointer, size);
}

void MemoryManager::CopyToEmu(u32 address, const void* data, size_t size)
{
  if (size == 0)
    return;

  void* pointer = GetPointerForRange(address, size);
  if (!pointer)
  {
    PanicAlert("Invalid range in CopyToEmu. %" PRIx64 " bytes to %#010x", (u64)size, address);
    return;
  }
  memcpy(pointer, data, size);
}

void MemoryManager::Memset(u32 address, u8 value, size_t size)
{
  if (size == 0)
    return;

  void* pointer = GetPointerForRange(address, size);
  if (!pointer)
  {
    PanicAlert("Invalid range in Memset. %" PRIx64 " bytes at %#010x", (u64)size, address);
    return;
  }
  memset(pointer, value, size);
}

std::string MemoryManager::GetString(u32 em_address, size_t size)
{
  std::string result;

  if (size == 0)  // Null terminated string.
  {
    while (true)
    {
      const u8 value = Read_U8(em_address);
      if (value == 0)
        break;

      result.push_back(value);
      ++em_address;
    }
    return result;
  }
  else  // Fixed size string, potentially null terminated or null padded.
  {
    result.resize(size);
    CopyFromEmu(result.data(), em_address, size);
    size_t length = strnlen(result.data(), size);
    result.resize(length);
    return result;
  }
}

void MemoryManager::CopyStringFromEmu(char* out, u32 em_address, size_t size)
{
  CopyFromEmu(out, em_address, size);
  out[strnlen(out, size)] = '\0';
}

u8* MemoryManager::GetPointerAndSize(u32 address, size_t* size) const
{
  // TODO: Should we be masking off more bits here?  Can all devices access
  // EXRAM?
  address &= 0x3FFFFFFF;
  if (address < GetRamSizeReal())
  {
    *size = GetRamSizeReal() - address;
    return m_ram + address;
  }

  if (m_exram)
  {
    if ((address >> 28) == 0x1 && (address & 0x0fffffff) < GetExRamSizeReal())
    {
      *size = GetExRamSizeReal() - (address & GetExRamMask());
      return m_exram + (address & GetExRamMask());
    }
  }

  auto& ppc_state = m_system.GetPPCState();
  PanicAlert("Unknown Pointer %#010x PC %#010x LR %#010x", address, ppc_state.pc, LR(ppc_state));
  *size = 0;
  return nullptr;
}

u8 MemoryManager::Read_U8(u32 address) const
{
  u8 value = 0;
  CopyFromEmu(&value, address, sizeof(value));
  return value;
}

u16 MemoryManager::Read_U16(u32 address) const
{
  u16 value = 0;
  CopyFromEmu(&value, address, sizeof(value));
  return Common::swap16(value);
}

u32 MemoryManager::Read_U32(u32 address) const
{
  u32 value = 0;
  CopyFromEmu(&value, address, sizeof(value));
  return Common::swap32(value);
}

u64 MemoryManager::Read_U64(u32 address) const
{
  u64 value = 0;
  CopyFromEmu(&value, address, sizeof(value));
  return Common::swap64(value);
}

u32 MemoryManager::Read_U32_Swap(u32 address) const
{
  u32 value = 0;
  CopyFromEmu(&value, address, sizeof(value));
  return value;
}

void MemoryManager::Write_U8(u8 value, u32 address)
{
  CopyToEmu(address, &value, sizeof(value));
}

void MemoryManager::Write_U16(u16 value, u32 address)
{
  u16 swapped_value = Common::swap16(value);
  CopyToEmu(address, &swapped_value, sizeof(swapped_value));
}

void MemoryManager::Write_U32(u32 value, u32 address)
{
  u32 swapped_value = Common::swap32(value);
  CopyToEmu(address, &swapped_value, sizeof(swapped_value));
}

void MemoryManager::Write_U64(u64 value, u32 address)
{
  u64 swapped_value = Common::swap64(value);
  CopyToEmu(address, &swapped_value, sizeof(swapped_value));
}

void MemoryManager::Write_U32_Swap(u32 value, u32 address)
{
  CopyToEmu(address, &value, sizeof(value));
}

void MemoryManager::Write_U64_Swap(u64 value, u32 address)
{
  CopyToEmu(address, &value, sizeof(value));
}

}  // namespace Memory
