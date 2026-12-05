// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/MMIO.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemoryUtil.h"

/* The methods of every width alike: BITS the width, T its type. */

#define MMIO_DEFINE_METHODS(BITS, T)                                                               \
  mmio_read##BITS##_t mmio_constant##BITS(T value)                                                 \
  {                                                                                                \
    mmio_read##BITS##_t m;                                                                         \
    memset(&m, 0, sizeof(m));                                                                      \
    m.kind = MMIO_HANDLER_CONSTANT;                                                                \
    m.value = value;                                                                               \
    return m;                                                                                      \
  }                                                                                                \
  mmio_write##BITS##_t mmio_nop##BITS(void)                                                        \
  {                                                                                                \
    mmio_write##BITS##_t m;                                                                        \
    memset(&m, 0, sizeof(m));                                                                      \
    m.kind = MMIO_HANDLER_NOP;                                                                     \
    return m;                                                                                      \
  }                                                                                                \
  mmio_read##BITS##_t mmio_direct_read##BITS(const T* ptr, u32 mask)                               \
  {                                                                                                \
    mmio_read##BITS##_t m;                                                                         \
    memset(&m, 0, sizeof(m));                                                                      \
    m.kind = MMIO_HANDLER_DIRECT;                                                                  \
    m.ptr = ptr;                                                                                   \
    m.mask = mask;                                                                                 \
    return m;                                                                                      \
  }                                                                                                \
  mmio_write##BITS##_t mmio_direct_write##BITS(T* ptr, u32 mask)                                   \
  {                                                                                                \
    mmio_write##BITS##_t m;                                                                        \
    memset(&m, 0, sizeof(m));                                                                      \
    m.kind = MMIO_HANDLER_DIRECT;                                                                  \
    m.ptr = ptr;                                                                                   \
    m.mask = mask;                                                                                 \
    return m;                                                                                      \
  }                                                                                                \
  mmio_read##BITS##_t mmio_complex_read##BITS(mmio_read##BITS##_fn_t fn, uintptr_t ctx)            \
  {                                                                                                \
    mmio_read##BITS##_t m;                                                                         \
    memset(&m, 0, sizeof(m));                                                                      \
    m.kind = MMIO_HANDLER_COMPLEX;                                                                 \
    m.fn = fn;                                                                                     \
    m.ctx = ctx;                                                                                   \
    return m;                                                                                      \
  }                                                                                                \
  mmio_write##BITS##_t mmio_complex_write##BITS(mmio_write##BITS##_fn_t fn, uintptr_t ctx)         \
  {                                                                                                \
    mmio_write##BITS##_t m;                                                                        \
    memset(&m, 0, sizeof(m));                                                                      \
    m.kind = MMIO_HANDLER_COMPLEX;                                                                 \
    m.fn = fn;                                                                                     \
    m.ctx = ctx;                                                                                   \
    return m;                                                                                      \
  }                                                                                                \
  static T mmio_read_invalid##BITS(Core::System* system, uintptr_t ctx, u32 addr)                  \
  {                                                                                                \
    (void)system;                                                                                  \
    (void)ctx;                                                                                     \
    ERROR_LOG(MEMMAP, "Trying to read %d bits from an invalid MMIO (addr=%08x)", BITS, addr);      \
    return 0;                                                                                      \
  }                                                                                                \
  static void mmio_write_invalid##BITS(Core::System* system, uintptr_t ctx, u32 addr, T val)       \
  {                                                                                                \
    (void)system;                                                                                  \
    (void)ctx;                                                                                     \
    ERROR_LOG(MEMMAP, "Trying to write %d bits to an invalid MMIO (addr=%08x, val=%08x)", BITS,    \
              addr, (unsigned)val);                                                                \
  }                                                                                                \
  mmio_read##BITS##_t mmio_invalid_read##BITS(void)                                                \
  {                                                                                                \
    return mmio_complex_read##BITS(mmio_read_invalid##BITS, 0);                                    \
  }                                                                                                \
  mmio_write##BITS##_t mmio_invalid_write##BITS(void)                                              \
  {                                                                                                \
    return mmio_complex_write##BITS(mmio_write_invalid##BITS, 0);                                  \
  }                                                                                                \
  T mmio_handler_read##BITS##_invalid(mmio_read##BITS##_t* h, Core::System* system, u32 addr)      \
  {                                                                                                \
    *h = mmio_invalid_read##BITS();                                                                \
    return h->fn(system, h->ctx, addr);                                                            \
  }                                                                                                \
  void mmio_handler_write##BITS##_invalid(mmio_write##BITS##_t* h, Core::System* system, u32 addr, \
                                          T val)                                                   \
  {                                                                                                \
    *h = mmio_invalid_write##BITS();                                                               \
    h->fn(system, h->ctx, addr, val);                                                              \
  }                                                                                                \
  const mmio_read##BITS##_t* mmio_read##BITS##_method(mmio_mapping_t* mmio, u32 addr)              \
  {                                                                                                \
    mmio_read##BITS##_t* const h = mmio_read##BITS##_handler(mmio, addr);                          \
    if (h->kind != MMIO_HANDLER_CONSTANT && h->kind != MMIO_HANDLER_DIRECT &&                      \
        h->kind != MMIO_HANDLER_COMPLEX)                                                           \
      *h = mmio_invalid_read##BITS();                                                              \
    return h;                                                                                      \
  }                                                                                                \
  const mmio_write##BITS##_t* mmio_write##BITS##_method(mmio_mapping_t* mmio, u32 addr)            \
  {                                                                                                \
    mmio_write##BITS##_t* const h = mmio_write##BITS##_handler(mmio, addr);                        \
    if (h->kind != MMIO_HANDLER_NOP && h->kind != MMIO_HANDLER_DIRECT &&                           \
        h->kind != MMIO_HANDLER_COMPLEX)                                                           \
      *h = mmio_invalid_write##BITS();                                                             \
    return h;                                                                                      \
  }

MMIO_DEFINE_METHODS(8, u8)
MMIO_DEFINE_METHODS(16, u16)
MMIO_DEFINE_METHODS(32, u32)

/* To smaller: the context is the high part's handler, the low part's the next one; the parts are
 * at the access's address, aligned as the access is (high at the register, low after it). */
#define MMIO_DEFINE_TO_SMALLER(BITS, T, HBITS, ST)                                                 \
  static T mmio_read_smaller##BITS(Core::System* system, uintptr_t ctx, u32 addr)                  \
  {                                                                                                \
    mmio_read##HBITS##_t* const high_part = (mmio_read##HBITS##_t*)ctx;                            \
    const u32 high_part_addr = addr & ~(u32)(sizeof(T) - 1);                                       \
    return (T)(((T)mmio_handler_read##HBITS(&high_part[0], system, high_part_addr) << HBITS) |     \
               mmio_handler_read##HBITS(&high_part[1], system, high_part_addr + (u32)sizeof(ST))); \
  }                                                                                                \
  static void mmio_write_smaller##BITS(Core::System* system, uintptr_t ctx, u32 addr, T val)       \
  {                                                                                                \
    mmio_write##HBITS##_t* const high_part = (mmio_write##HBITS##_t*)ctx;                          \
    const u32 high_part_addr = addr & ~(u32)(sizeof(T) - 1);                                       \
    mmio_handler_write##HBITS(&high_part[0], system, high_part_addr, (ST)(val >> HBITS));          \
    mmio_handler_write##HBITS(&high_part[1], system, high_part_addr + (u32)sizeof(ST), (ST)val);   \
  }                                                                                                \
  mmio_read##BITS##_t mmio_read_to_smaller##BITS(mmio_mapping_t* mmio, u32 high_part_addr,         \
                                                 u32 low_part_addr)                                \
  {                                                                                                \
    mmio_read##HBITS##_t* const high_part = mmio_read##HBITS##_handler(mmio, high_part_addr);      \
    ASSERT(mmio_read##HBITS##_handler(mmio, low_part_addr) == high_part + 1);                      \
    return mmio_complex_read##BITS(mmio_read_smaller##BITS, (uintptr_t)high_part);                 \
  }                                                                                                \
  mmio_write##BITS##_t mmio_write_to_smaller##BITS(mmio_mapping_t* mmio, u32 high_part_addr,       \
                                                   u32 low_part_addr)                              \
  {                                                                                                \
    mmio_write##HBITS##_t* const high_part = mmio_write##HBITS##_handler(mmio, high_part_addr);    \
    ASSERT(mmio_write##HBITS##_handler(mmio, low_part_addr) == high_part + 1);                     \
    return mmio_complex_write##BITS(mmio_write_smaller##BITS, (uintptr_t)high_part);               \
  }

MMIO_DEFINE_TO_SMALLER(16, u16, 8, u8)
MMIO_DEFINE_TO_SMALLER(32, u32, 16, u16)

/* To larger: the context is the larger handler with the shift / 8 in its low bits (a handler is
 * aligned to more than 4). */
#define MMIO_DEFINE_TO_LARGER(BITS, T, LBITS, LT)                                                  \
  static T mmio_read_larger##BITS(Core::System* system, uintptr_t ctx, u32 addr)                   \
  {                                                                                                \
    mmio_read##LBITS##_t* const large = (mmio_read##LBITS##_t*)(ctx & ~(uintptr_t)3);              \
    const u32 shift = (u32)(ctx & 3) * 8;                                                          \
    return (T)(mmio_handler_read##LBITS(large, system, addr & ~(u32)(sizeof(LT) - 1)) >> shift);   \
  }                                                                                                \
  mmio_read##BITS##_t mmio_read_to_larger##BITS(mmio_mapping_t* mmio, u32 larger_addr, u32 shift)  \
  {                                                                                                \
    mmio_read##LBITS##_t* const large = mmio_read##LBITS##_handler(mmio, larger_addr);             \
    ASSERT(shift % 8 == 0 && shift < 32);                                                          \
    return mmio_complex_read##BITS(mmio_read_larger##BITS, (uintptr_t)large | (shift / 8));        \
  }

MMIO_DEFINE_TO_LARGER(8, u8, 16, u16)
MMIO_DEFINE_TO_LARGER(16, u16, 32, u32)

/* The handler arrays, the system's zeroed pages: every handler invalid until a method is
 * registered, and only the pages of registered ones touched. */
mmio_mapping_t* mmio_mapping_new(void)
{
  mmio_mapping_t* const mmio = (mmio_mapping_t*)calloc(1, sizeof(*mmio));
  if (!mmio)
    return NULL;
  mmio->read8 = (mmio_read8_t*)Common::AllocateMemoryPages(MMIO_NUM_MMIOS * sizeof(mmio_read8_t));
  mmio->read16 =
      (mmio_read16_t*)Common::AllocateMemoryPages(MMIO_NUM_MMIOS / 2 * sizeof(mmio_read16_t));
  mmio->read32 =
      (mmio_read32_t*)Common::AllocateMemoryPages(MMIO_NUM_MMIOS / 4 * sizeof(mmio_read32_t));
  mmio->write8 =
      (mmio_write8_t*)Common::AllocateMemoryPages(MMIO_NUM_MMIOS * sizeof(mmio_write8_t));
  mmio->write16 =
      (mmio_write16_t*)Common::AllocateMemoryPages(MMIO_NUM_MMIOS / 2 * sizeof(mmio_write16_t));
  mmio->write32 =
      (mmio_write32_t*)Common::AllocateMemoryPages(MMIO_NUM_MMIOS / 4 * sizeof(mmio_write32_t));
  return mmio;
}

static void mmio_free_pages(void* handlers, size_t size)
{
  if (handlers)
    Common::FreeMemoryPages(handlers, size);
}

void mmio_mapping_free(mmio_mapping_t* mmio)
{
  if (!mmio)
    return;
  mmio_free_pages(mmio->read8, MMIO_NUM_MMIOS * sizeof(mmio_read8_t));
  mmio_free_pages(mmio->read16, MMIO_NUM_MMIOS / 2 * sizeof(mmio_read16_t));
  mmio_free_pages(mmio->read32, MMIO_NUM_MMIOS / 4 * sizeof(mmio_read32_t));
  mmio_free_pages(mmio->write8, MMIO_NUM_MMIOS * sizeof(mmio_write8_t));
  mmio_free_pages(mmio->write16, MMIO_NUM_MMIOS / 2 * sizeof(mmio_write16_t));
  mmio_free_pages(mmio->write32, MMIO_NUM_MMIOS / 4 * sizeof(mmio_write32_t));
  free(mmio);
}
