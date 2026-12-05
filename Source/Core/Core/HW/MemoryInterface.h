// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

/* The memory interface's registers: memory protection and its timers, kept and read back but
 * not acted on. A plain struct and functions on it, as everything here is to be. */

#include "Common/CommonTypes.h"

typedef struct mmio_mapping mmio_mapping_t;
class PointerWrap;

typedef struct mi_region
{
  u16 first_page;
  u16 last_page;
} mi_region_t;

typedef struct mi_halves
{
  u16 lo;
  u16 hi;
} mi_halves_t;

/* Laid out as savestates have it */
typedef struct memory_interface
{
  mi_region_t regions[4];
  u16 prot_type;
  u16 irq_mask;
  u16 irq_flag;
  u16 unknown1;
  mi_halves_t prot_addr;
  mi_halves_t timers[10];
  u16 unknown2;
  u16 padding;
} memory_interface_t;

/* Clears the registers: at init and at shutdown */
void mi_init(memory_interface_t* mi);
void mi_do_state(memory_interface_t* mi, PointerWrap& p);
void mi_register_mmio(memory_interface_t* mi, mmio_mapping_t* mmio, u32 base);
