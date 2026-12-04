// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/MemoryInterface.h"

#include <string.h>

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Core/HW/MMIO.h"

/* the registers, from the interface's base */
enum
{
  MI_REGION0_FIRST = 0x000,
  MI_REGION0_LAST = 0x002,
  MI_REGION1_FIRST = 0x004,
  MI_REGION1_LAST = 0x006,
  MI_REGION2_FIRST = 0x008,
  MI_REGION2_LAST = 0x00A,
  MI_REGION3_FIRST = 0x00C,
  MI_REGION3_LAST = 0x00E,
  MI_PROT_TYPE = 0x010,
  MI_IRQMASK = 0x01C,
  MI_IRQFLAG = 0x01E,
  MI_UNKNOWN1 = 0x020,
  MI_PROT_ADDR_LO = 0x022,
  MI_PROT_ADDR_HI = 0x024,
  MI_TIMER0_HI = 0x032,
  MI_TIMER0_LO = 0x034,
  MI_TIMER1_HI = 0x036,
  MI_TIMER1_LO = 0x038,
  MI_TIMER2_HI = 0x03A,
  MI_TIMER2_LO = 0x03C,
  MI_TIMER3_HI = 0x03E,
  MI_TIMER3_LO = 0x040,
  MI_TIMER4_HI = 0x042,
  MI_TIMER4_LO = 0x044,
  MI_TIMER5_HI = 0x046,
  MI_TIMER5_LO = 0x048,
  MI_TIMER6_HI = 0x04A,
  MI_TIMER6_LO = 0x04C,
  MI_TIMER7_HI = 0x04E,
  MI_TIMER7_LO = 0x050,
  MI_TIMER8_HI = 0x052,
  MI_TIMER8_LO = 0x054,
  MI_TIMER9_HI = 0x056,
  MI_TIMER9_LO = 0x058,
  MI_UNKNOWN2 = 0x05A,
};

/* savestates copy the registers as they are */
static_assert(sizeof(memory_interface_t) == 72, "the memory interface's state changed size");

void mi_init(memory_interface_t* mi)
{
  memset(mi, 0, sizeof(*mi));
}

void mi_do_state(memory_interface_t* mi, PointerWrap& p)
{
  p.Do(*mi);
}

void mi_register_mmio(memory_interface_t* mi, MMIO::Mapping* mmio, u32 base)
{
  u32 i;
  for (i = MI_REGION0_FIRST; i <= MI_REGION3_LAST; i += 4)
  {
    mi_region_t* const region = &mi->regions[i / 4];
    mmio->Register(base | i, MMIO::DirectRead<u16>(&region->first_page),
                   MMIO::DirectWrite<u16>(&region->first_page));
    mmio->Register(base | (i + 2), MMIO::DirectRead<u16>(&region->last_page),
                   MMIO::DirectWrite<u16>(&region->last_page));
  }

  mmio->Register(base | MI_PROT_TYPE, MMIO::DirectRead<u16>(&mi->prot_type),
                 MMIO::DirectWrite<u16>(&mi->prot_type));

  mmio->Register(base | MI_IRQMASK, MMIO::DirectRead<u16>(&mi->irq_mask),
                 MMIO::DirectWrite<u16>(&mi->irq_mask));

  mmio->Register(base | MI_IRQFLAG, MMIO::DirectRead<u16>(&mi->irq_flag),
                 MMIO::DirectWrite<u16>(&mi->irq_flag));

  mmio->Register(base | MI_UNKNOWN1, MMIO::DirectRead<u16>(&mi->unknown1),
                 MMIO::DirectWrite<u16>(&mi->unknown1));

  // The naming is confusing here: the register contains the lower part of
  // the address (hence MI_..._LO but this is still the high part of the
  // overall register.
  mmio->Register(base | MI_PROT_ADDR_LO, MMIO::DirectRead<u16>(&mi->prot_addr.hi),
                 MMIO::DirectWrite<u16>(&mi->prot_addr.hi));
  mmio->Register(base | MI_PROT_ADDR_HI, MMIO::DirectRead<u16>(&mi->prot_addr.lo),
                 MMIO::DirectWrite<u16>(&mi->prot_addr.lo));

  for (i = 0; i < sizeof(mi->timers) / sizeof(mi->timers[0]); ++i)
  {
    mi_halves_t* const timer = &mi->timers[i];
    mmio->Register(base | (MI_TIMER0_HI + 4 * i), MMIO::DirectRead<u16>(&timer->hi),
                   MMIO::DirectWrite<u16>(&timer->hi));
    mmio->Register(base | (MI_TIMER0_LO + 4 * i), MMIO::DirectRead<u16>(&timer->lo),
                   MMIO::DirectWrite<u16>(&timer->lo));
  }

  mmio->Register(base | MI_UNKNOWN2, MMIO::DirectRead<u16>(&mi->unknown2),
                 MMIO::DirectWrite<u16>(&mi->unknown2));

  for (i = 0; i < 0x1000; i += 4)
  {
    mmio->Register(base | i, MMIO::ReadToSmaller<u32>(mmio, base | i, base | (i + 2)),
                   MMIO::WriteToSmaller<u32>(mmio, base | i, base | (i + 2)));
  }
}
