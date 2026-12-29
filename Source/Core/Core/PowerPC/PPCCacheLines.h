/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A cache's blocks where they are, for what reads and writes them all the time */

#ifndef CORE_POWERPC_PPC_CACHE_LINES_H
#define CORE_POWERPC_PPC_CACHE_LINES_H

#include <retro_inline.h>

#include "Core/HW/Memmap.h"
#include "Core/PowerPC/PPCCache.h"

RETRO_BEGIN_DECLS

#define PPC_CACHE_SET_OF(addr) ((addr) >> 5 & (PPC_CACHE_SETS - 1))

/* The PLRU bits a way's use sets, and to what */
extern const u8 ppc_cache_plru_mask[8];
extern const u8 ppc_cache_plru_value[8];

static INLINE void ppc_cache_use(ppc_cache_t *cache, u32 set, u32 way)
{
   cache->plru[set] = (u8)((cache->plru[set] & ~ppc_cache_plru_mask[way])
         | ppc_cache_plru_value[way]);
}

/* Where the way of an address's block is kept, plus one, or 0 when it is not in the cache. A bit
 * of the address has which memory it is in: that behind the fake VMEM, MEM2, or else MEM1. */
static INLINE u8 *ppc_cache_lookup(const ppc_cache_t *cache, const memory_manager_t *memory,
      u32 addr)
{
   if (addr & 0x20000000u)
      return &cache->lookup_table_vmem[(addr & memory->fakevmem_mask) >> 5];
   if (addr & 0x10000000u)
      return &cache->lookup_table_ex[(addr & memory->exram_mask) >> 5];
   return &cache->lookup_table[(addr & memory->ram_mask) >> 5];
}

/* The address's block, which was not in the cache, loaded into it */
u8 *ppc_cache_load_line(ppc_cache_t *cache, memory_manager_t *memory, u32 addr, bool written);

/* The bytes of the address's block in the cache, for a read or a write of them, to use before the
 * cache's next change. With locked, NULL for one that is not in the cache. */
static INLINE u8 *ppc_cache_get_line(ppc_cache_t *cache, memory_manager_t *memory, u32 addr,
      bool written, bool locked)
{
   const u32 set = PPC_CACHE_SET_OF(addr);
   const u32 way = (u32)*ppc_cache_lookup(cache, memory, addr) - 1u;
   if (way >= PPC_CACHE_WAYS)
      return locked ? NULL : ppc_cache_load_line(cache, memory, addr, written);
   ppc_cache_use(cache, set, way);
   if (written)
      cache->modified[set] |= (u8)(1u << way);
   return (u8*)cache->data[set][way];
}

RETRO_END_DECLS

#endif
