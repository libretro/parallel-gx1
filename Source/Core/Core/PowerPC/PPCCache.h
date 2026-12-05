// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"

typedef struct jit_interface jit_interface_t;
typedef struct memory_manager memory_manager_t;
class PointerWrap;
namespace PowerPC
{
struct PowerPCState;
}

namespace PowerPC
{
constexpr u32 CACHE_SETS = 128;
constexpr u32 CACHE_WAYS = 8;
// size of an instruction cache block in words
constexpr u32 CACHE_BLOCK_SIZE = 8;

constexpr u32 CACHE_EXRAM_BIT = 0x10000000;
constexpr u32 CACHE_VMEM_BIT = 0x20000000;

struct Cache
{
  u32 data[CACHE_SETS][CACHE_WAYS][CACHE_BLOCK_SIZE] = {};

  // Stores the 32-byte aligned address of the start of each cache block. This consists of the cache
  // set and tag. Real hardware only needs to store the tag, but also including the set simplifies
  // debugging and getting the actual address in the cache, without changing behavior (as the set
  // portion of the address is by definition the same for all addresses in a set).
  u32 addrs[CACHE_SETS][CACHE_WAYS] = {};

  u8 plru[CACHE_SETS] = {};
  u8 valid[CACHE_SETS] = {};
  u8 modified[CACHE_SETS] = {};

  // Note: This is only for performance purposes; this same data could be computed at runtime
  // from the tags and valid fields (and that's how it's done on the actual cache)
  // Each 32-byte block's way + 1, 0 where it is not cached: the tables, in one block of pages,
  // start as the system's zeroed pages, touched only where a block is cached.
  u8* lookup_table = nullptr;
  u8* lookup_table_ex = nullptr;
  u8* lookup_table_vmem = nullptr;
  size_t m_lookup_size = 0;

  Cache() = default;
  ~Cache();
  Cache(const Cache&) = delete;
  Cache& operator=(const Cache&) = delete;

  void Store(memory_manager_t& memory, u32 addr);
  void Invalidate(memory_manager_t& memory, u32 addr);
  void Flush(memory_manager_t& memory, u32 addr);
  void Touch(memory_manager_t& memory, u32 addr, bool store);

  void FlushAll(memory_manager_t& memory);

  // The way addr's block is in, loaded first if it is not; its set is (addr >> 5) & 0x7f
  u32 GetCache(memory_manager_t& memory, u32 addr, bool locked);

  void Read(memory_manager_t& memory, u32 addr, void* buffer, u32 len, bool locked);
  void Write(memory_manager_t& memory, u32 addr, const void* buffer, u32 len, bool locked);

  void Init(memory_manager_t& memory);
  void Reset();
  void ClearLookups(memory_manager_t& memory);

  void DoState(memory_manager_t& memory, PointerWrap& p);
};

struct InstructionCache : public Cache
{
  Config::ConfigChangedCallbackID m_config_callback_id{};
  bool m_has_config_callback = false;

  bool m_disable_icache = false;

  InstructionCache() = default;
  ~InstructionCache();
  u32 ReadInstruction(memory_manager_t& memory, PowerPC::PowerPCState& ppc_state, u32 addr);
  // What ReadInstruction would give, with the cache left as it is
  u32 PeekInstruction(memory_manager_t& memory, const PowerPC::PowerPCState& ppc_state,
                      u32 addr) const;
  void Invalidate(memory_manager_t& memory, jit_interface_t* jit_interface, u32 addr);
  void Init(memory_manager_t& memory);
  void Reset(jit_interface_t* jit_interface);
  void RefreshConfig();
};
}  // namespace PowerPC
