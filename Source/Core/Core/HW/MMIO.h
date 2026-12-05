// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Core/HW/GPFifo.h"

namespace Core
{
class System;
}

/* There are three main MMIO blocks on the Wii (only one on the GameCube):
 *  - 0x0C00xxxx: GameCube MMIOs (CP, PE, VI, PI, MI, DSP, DVD, SI, EI, AI, GP)
 *  - 0x0D00xxxx: Wii MMIOs and GC mirrors (IPC, DVD, SI, EI, AI)
 *  - 0x0D80xxxx: Mirror of 0x0D00xxxx.
 *
 * Since the third block is a mirror of the second one, there are only two blocks internally: one
 * for GC, one for Wii. */
#define MMIO_NUM_BLOCKS 2
#define MMIO_BLOCK_SIZE 0x10000
#define MMIO_NUM_MMIOS (MMIO_NUM_BLOCKS * MMIO_BLOCK_SIZE)

/* Whether a physical address is in the MMIO range. Most games use a virtual memory mapping (via
 * BATs set in the IPL) that matches the physical one for MMIOs. FIFO writes are not MMIO
 * accesses: they go through the gather pipe. */
static inline bool mmio_is_address(u32 address, bool is_wii)
{
  if (address == GATHER_PIPE_PHYSICAL_ADDRESS)
    return false; /* WG Pipe */
  if ((address & 0xFFFF0000) == 0x0C000000)
    return true; /* GameCube MMIOs */

  if (is_wii)
  {
    return ((address & 0xFFFF0000) == 0x0D000000) || /* Wii MMIOs */
           ((address & 0xFFFF0000) == 0x0D800000);   /* Mirror of Wii MMIOs */
  }

  return false;
}

/* The internal unique ID of an MMIO address: (block_id << 16) | lower_16_bits(address), the
 * block ID being bit 24 (CC vs. CD). */
static inline u32 mmio_unique_id(u32 address)
{
  DEBUG_ASSERT_MSG(MEMMAP,
                   ((address & 0xFFFF0000) == 0x0C000000) ||
                       ((address & 0xFFFF0000) == 0x0D000000) ||
                       ((address & 0xFFFF0000) == 0x0D800000),
                   "Trying to get the ID of a non-existing MMIO address.");

  return (((address >> 24) & 1) << 16) | (address & 0xFFFF);
}

/* The low and high halves of a 32-bit register (a u32, or a retro_atomic_int_t shared between
 * threads: the halves are its storage, as the CPU sees it). */
static inline u16* mmio_low_part(void* reg)
{
  return (u16*)reg;
}
static inline u16* mmio_high_part(void* reg)
{
  return (u16*)reg + 1;
}

/* The kinds of handler, the first zero: a handler of an address nothing registered. */
enum
{
  MMIO_HANDLER_INVALID = 0,
  MMIO_HANDLER_CONSTANT,
  MMIO_HANDLER_DIRECT,
  MMIO_HANDLER_NOP,
  MMIO_HANDLER_COMPLEX
};

/* A complex read or write: called with the context it was registered with (the index, object or
 * register it works on). */
typedef u8 (*mmio_read8_fn_t)(Core::System* system, uintptr_t ctx, u32 addr);
typedef u16 (*mmio_read16_fn_t)(Core::System* system, uintptr_t ctx, u32 addr);
typedef u32 (*mmio_read32_fn_t)(Core::System* system, uintptr_t ctx, u32 addr);
typedef void (*mmio_write8_fn_t)(Core::System* system, uintptr_t ctx, u32 addr, u8 val);
typedef void (*mmio_write16_fn_t)(Core::System* system, uintptr_t ctx, u32 addr, u16 val);
typedef void (*mmio_write32_fn_t)(Core::System* system, uintptr_t ctx, u32 addr, u32 val);

/* A handler, and the method it is registered with: plain data, a kind, the value or pointer of
 * the simple kinds, and for a complex one a function and its context. All zero is invalid (made
 * a logging complex one on first use). The fields are named alike in every width, for the JITs'
 * emitters. */
typedef struct mmio_read8_s
{
  mmio_read8_fn_t fn;
  uintptr_t ctx;
  const u8* ptr;
  u32 mask;
  u8 value;
  u8 kind;
} mmio_read8_t;
typedef struct mmio_read16_s
{
  mmio_read16_fn_t fn;
  uintptr_t ctx;
  const u16* ptr;
  u32 mask;
  u16 value;
  u8 kind;
} mmio_read16_t;
typedef struct mmio_read32_s
{
  mmio_read32_fn_t fn;
  uintptr_t ctx;
  const u32* ptr;
  u32 mask;
  u32 value;
  u8 kind;
} mmio_read32_t;
typedef struct mmio_write8_s
{
  mmio_write8_fn_t fn;
  uintptr_t ctx;
  u8* ptr;
  u32 mask;
  u8 kind;
} mmio_write8_t;
typedef struct mmio_write16_s
{
  mmio_write16_fn_t fn;
  uintptr_t ctx;
  u16* ptr;
  u32 mask;
  u8 kind;
} mmio_write16_t;
typedef struct mmio_write32_s
{
  mmio_write32_fn_t fn;
  uintptr_t ctx;
  u32* ptr;
  u32 mask;
  u8 kind;
} mmio_write32_t;

/* The handlers of every MMIO address, per access: indexed by mmio_unique_id(addr) / the access
 * size, assuming aligned accesses. The system's zeroed pages: a handler nothing registered costs
 * nothing until it is used. */
typedef struct mmio_mapping
{
  mmio_read8_t* read8;
  mmio_read16_t* read16;
  mmio_read32_t* read32;
  mmio_write8_t* write8;
  mmio_write16_t* write16;
  mmio_write32_t* write32;
} mmio_mapping_t;

/* NULL when out of memory */
mmio_mapping_t* mmio_mapping_new(void);
void mmio_mapping_free(mmio_mapping_t* mmio);

/* Constant: a read whose value is always the same. */
mmio_read8_t mmio_constant8(u8 value);
mmio_read16_t mmio_constant16(u16 value);
mmio_read32_t mmio_constant32(u32 value);

/* Nop: a write that has no effect and logs nothing. */
mmio_write8_t mmio_nop8(void);
mmio_write16_t mmio_nop16(void);
mmio_write32_t mmio_nop32(void);

/* Direct: a read or write of the variable at ptr, the value masked (0xFFFFFFFF for none). */
mmio_read8_t mmio_direct_read8(const u8* ptr, u32 mask);
mmio_read16_t mmio_direct_read16(const u16* ptr, u32 mask);
mmio_read32_t mmio_direct_read32(const u32* ptr, u32 mask);
mmio_write8_t mmio_direct_write8(u8* ptr, u32 mask);
mmio_write16_t mmio_direct_write16(u16* ptr, u32 mask);
mmio_write32_t mmio_direct_write32(u32* ptr, u32 mask);

/* Complex: fn called for the read or write, with ctx. */
mmio_read8_t mmio_complex_read8(mmio_read8_fn_t fn, uintptr_t ctx);
mmio_read16_t mmio_complex_read16(mmio_read16_fn_t fn, uintptr_t ctx);
mmio_read32_t mmio_complex_read32(mmio_read32_fn_t fn, uintptr_t ctx);
mmio_write8_t mmio_complex_write8(mmio_write8_fn_t fn, uintptr_t ctx);
mmio_write16_t mmio_complex_write16(mmio_write16_fn_t fn, uintptr_t ctx);
mmio_write32_t mmio_complex_write32(mmio_write32_fn_t fn, uintptr_t ctx);

/* Invalid: log an error (and read 0). What an address nothing registered does. */
mmio_read8_t mmio_invalid_read8(void);
mmio_read16_t mmio_invalid_read16(void);
mmio_read32_t mmio_invalid_read32(void);
mmio_write8_t mmio_invalid_write8(void);
mmio_write16_t mmio_invalid_write16(void);
mmio_write32_t mmio_invalid_write32(void);

/* To smaller: an access made of two of half its size, to the handlers of high_part_addr and of
 * low_part_addr (the one after it, as every caller registers them). Registered for 32 bits when
 * it is handled as 16, say. */
mmio_read16_t mmio_read_to_smaller16(mmio_mapping_t* mmio, u32 high_part_addr, u32 low_part_addr);
mmio_read32_t mmio_read_to_smaller32(mmio_mapping_t* mmio, u32 high_part_addr, u32 low_part_addr);
mmio_write16_t mmio_write_to_smaller16(mmio_mapping_t* mmio, u32 high_part_addr, u32 low_part_addr);
mmio_write32_t mmio_write_to_smaller32(mmio_mapping_t* mmio, u32 high_part_addr, u32 low_part_addr);

/* To larger: a read of the twice as large register at larger_addr, shifted right by shift (a
 * multiple of 8 below 32). */
mmio_read8_t mmio_read_to_larger8(mmio_mapping_t* mmio, u32 larger_addr, u32 shift);
mmio_read16_t mmio_read_to_larger16(mmio_mapping_t* mmio, u32 larger_addr, u32 shift);

/* The handler of an address, per access */
static inline mmio_read8_t* mmio_read8_handler(mmio_mapping_t* mmio, u32 addr)
{
  return &mmio->read8[mmio_unique_id(addr)];
}
static inline mmio_read16_t* mmio_read16_handler(mmio_mapping_t* mmio, u32 addr)
{
  return &mmio->read16[mmio_unique_id(addr) / 2];
}
static inline mmio_read32_t* mmio_read32_handler(mmio_mapping_t* mmio, u32 addr)
{
  return &mmio->read32[mmio_unique_id(addr) / 4];
}
static inline mmio_write8_t* mmio_write8_handler(mmio_mapping_t* mmio, u32 addr)
{
  return &mmio->write8[mmio_unique_id(addr)];
}
static inline mmio_write16_t* mmio_write16_handler(mmio_mapping_t* mmio, u32 addr)
{
  return &mmio->write16[mmio_unique_id(addr) / 2];
}
static inline mmio_write32_t* mmio_write32_handler(mmio_mapping_t* mmio, u32 addr)
{
  return &mmio->write32[mmio_unique_id(addr) / 4];
}

/* Registration: the read and write methods of an address. */
static inline void mmio_register8(mmio_mapping_t* mmio, u32 addr, mmio_read8_t read,
                                  mmio_write8_t write)
{
  *mmio_read8_handler(mmio, addr) = read;
  *mmio_write8_handler(mmio, addr) = write;
}
static inline void mmio_register16(mmio_mapping_t* mmio, u32 addr, mmio_read16_t read,
                                   mmio_write16_t write)
{
  *mmio_read16_handler(mmio, addr) = read;
  *mmio_write16_handler(mmio, addr) = write;
}
static inline void mmio_register32(mmio_mapping_t* mmio, u32 addr, mmio_read32_t read,
                                   mmio_write32_t write)
{
  *mmio_read32_handler(mmio, addr) = read;
  *mmio_write32_handler(mmio, addr) = write;
}

/* The method of a handler, for code that does what it does (the JITs): constant, direct or
 * complex for a read, nop, direct or complex for a write; an invalid one made first if none was
 * registered. */
const mmio_read8_t* mmio_read8_method(mmio_mapping_t* mmio, u32 addr);
const mmio_read16_t* mmio_read16_method(mmio_mapping_t* mmio, u32 addr);
const mmio_read32_t* mmio_read32_method(mmio_mapping_t* mmio, u32 addr);
const mmio_write8_t* mmio_write8_method(mmio_mapping_t* mmio, u32 addr);
const mmio_write16_t* mmio_write16_method(mmio_mapping_t* mmio, u32 addr);
const mmio_write32_t* mmio_write32_method(mmio_mapping_t* mmio, u32 addr);

/* An access to a handler nothing registered: it is made invalid, then used. */
u8 mmio_handler_read8_invalid(mmio_read8_t* h, Core::System* system, u32 addr);
u16 mmio_handler_read16_invalid(mmio_read16_t* h, Core::System* system, u32 addr);
u32 mmio_handler_read32_invalid(mmio_read32_t* h, Core::System* system, u32 addr);
void mmio_handler_write8_invalid(mmio_write8_t* h, Core::System* system, u32 addr, u8 val);
void mmio_handler_write16_invalid(mmio_write16_t* h, Core::System* system, u32 addr, u16 val);
void mmio_handler_write32_invalid(mmio_write32_t* h, Core::System* system, u32 addr, u32 val);

/* An access through a handler */
static inline u8 mmio_handler_read8(mmio_read8_t* h, Core::System* system, u32 addr)
{
  switch (h->kind)
  {
  case MMIO_HANDLER_CONSTANT:
    return h->value;
  case MMIO_HANDLER_DIRECT:
    return (u8)(*h->ptr & h->mask);
  case MMIO_HANDLER_COMPLEX:
    return h->fn(system, h->ctx, addr);
  default:
    return mmio_handler_read8_invalid(h, system, addr);
  }
}
static inline u16 mmio_handler_read16(mmio_read16_t* h, Core::System* system, u32 addr)
{
  switch (h->kind)
  {
  case MMIO_HANDLER_CONSTANT:
    return h->value;
  case MMIO_HANDLER_DIRECT:
    return (u16)(*h->ptr & h->mask);
  case MMIO_HANDLER_COMPLEX:
    return h->fn(system, h->ctx, addr);
  default:
    return mmio_handler_read16_invalid(h, system, addr);
  }
}
static inline u32 mmio_handler_read32(mmio_read32_t* h, Core::System* system, u32 addr)
{
  switch (h->kind)
  {
  case MMIO_HANDLER_CONSTANT:
    return h->value;
  case MMIO_HANDLER_DIRECT:
    return *h->ptr & h->mask;
  case MMIO_HANDLER_COMPLEX:
    return h->fn(system, h->ctx, addr);
  default:
    return mmio_handler_read32_invalid(h, system, addr);
  }
}
static inline void mmio_handler_write8(mmio_write8_t* h, Core::System* system, u32 addr, u8 val)
{
  switch (h->kind)
  {
  case MMIO_HANDLER_NOP:
    return;
  case MMIO_HANDLER_DIRECT:
    *h->ptr = (u8)(val & h->mask);
    return;
  case MMIO_HANDLER_COMPLEX:
    h->fn(system, h->ctx, addr, val);
    return;
  default:
    mmio_handler_write8_invalid(h, system, addr, val);
    return;
  }
}
static inline void mmio_handler_write16(mmio_write16_t* h, Core::System* system, u32 addr, u16 val)
{
  switch (h->kind)
  {
  case MMIO_HANDLER_NOP:
    return;
  case MMIO_HANDLER_DIRECT:
    *h->ptr = (u16)(val & h->mask);
    return;
  case MMIO_HANDLER_COMPLEX:
    h->fn(system, h->ctx, addr, val);
    return;
  default:
    mmio_handler_write16_invalid(h, system, addr, val);
    return;
  }
}
static inline void mmio_handler_write32(mmio_write32_t* h, Core::System* system, u32 addr, u32 val)
{
  switch (h->kind)
  {
  case MMIO_HANDLER_NOP:
    return;
  case MMIO_HANDLER_DIRECT:
    *h->ptr = val & h->mask;
    return;
  case MMIO_HANDLER_COMPLEX:
    h->fn(system, h->ctx, addr, val);
    return;
  default:
    mmio_handler_write32_invalid(h, system, addr, val);
    return;
  }
}

/* An access to an MMIO register: what the memory access functions do, from the interpreter,
 * the emulator's own code, or JIT code whose address could not be predicted. */
static inline u8 mmio_read8(mmio_mapping_t* mmio, Core::System* system, u32 addr)
{
  return mmio_handler_read8(mmio_read8_handler(mmio, addr), system, addr);
}
static inline u16 mmio_read16(mmio_mapping_t* mmio, Core::System* system, u32 addr)
{
  return mmio_handler_read16(mmio_read16_handler(mmio, addr), system, addr);
}
static inline u32 mmio_read32(mmio_mapping_t* mmio, Core::System* system, u32 addr)
{
  return mmio_handler_read32(mmio_read32_handler(mmio, addr), system, addr);
}
static inline void mmio_write8(mmio_mapping_t* mmio, Core::System* system, u32 addr, u8 val)
{
  mmio_handler_write8(mmio_write8_handler(mmio, addr), system, addr, val);
}
static inline void mmio_write16(mmio_mapping_t* mmio, Core::System* system, u32 addr, u16 val)
{
  mmio_handler_write16(mmio_write16_handler(mmio, addr), system, addr, val);
}
static inline void mmio_write32(mmio_mapping_t* mmio, Core::System* system, u32 addr, u32 val)
{
  mmio_handler_write32(mmio_write32_handler(mmio, addr), system, addr, val);
}
