/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/MemoryInterface.h"

#include <string.h>

/* the registers, from the interface's base */
enum
{
   MI_REGION0_FIRST = 0x000,
   MI_REGION3_LAST  = 0x00E,
   MI_PROT_TYPE     = 0x010,
   MI_IRQMASK       = 0x01C,
   MI_IRQFLAG       = 0x01E,
   MI_UNKNOWN1      = 0x020,
   MI_PROT_ADDR_LO  = 0x022,
   MI_PROT_ADDR_HI  = 0x024,
   MI_TIMER0_HI     = 0x032,
   MI_TIMER0_LO     = 0x034,
   MI_UNKNOWN2      = 0x05A
};

/* savestates copy the registers as they are */
typedef char mi_state_size_check[sizeof(memory_interface_t) == 72 ? 1 : -1];

void mi_init(memory_interface_t *mi)
{
   memset(mi, 0, sizeof(*mi));
}

/* A 16-bit register read and written as it is */
static void mi_register_direct16(mmio_mapping_t *mmio, uint32_t addr, uint16_t *reg)
{
   mmio_register16(mmio, addr, mmio_direct_read16(reg, 0xFFFFFFFF),
         mmio_direct_write16(reg, 0xFFFFFFFF));
}

void mi_register_mmio(memory_interface_t *mi, mmio_mapping_t *mmio, uint32_t base)
{
   uint32_t i;
   for (i = MI_REGION0_FIRST; i <= MI_REGION3_LAST; i += 4)
   {
      mi_region_t *region = &mi->regions[i / 4];
      mi_register_direct16(mmio, base | i, &region->first_page);
      mi_register_direct16(mmio, base | (i + 2), &region->last_page);
   }

   mi_register_direct16(mmio, base | MI_PROT_TYPE, &mi->prot_type);
   mi_register_direct16(mmio, base | MI_IRQMASK, &mi->irq_mask);
   mi_register_direct16(mmio, base | MI_IRQFLAG, &mi->irq_flag);
   mi_register_direct16(mmio, base | MI_UNKNOWN1, &mi->unknown1);

   /* The naming is confusing here: the register contains the lower part of
    * the address (hence MI_..._LO but this is still the high part of the
    * overall register. */
   mi_register_direct16(mmio, base | MI_PROT_ADDR_LO, &mi->prot_addr.hi);
   mi_register_direct16(mmio, base | MI_PROT_ADDR_HI, &mi->prot_addr.lo);

   for (i = 0; i < sizeof(mi->timers) / sizeof(mi->timers[0]); ++i)
   {
      mi_halves_t *timer = &mi->timers[i];
      mi_register_direct16(mmio, base | (MI_TIMER0_HI + 4 * i), &timer->hi);
      mi_register_direct16(mmio, base | (MI_TIMER0_LO + 4 * i), &timer->lo);
   }

   mi_register_direct16(mmio, base | MI_UNKNOWN2, &mi->unknown2);

   for (i = 0; i < 0x1000; i += 4)
      mmio_register32(mmio, base | i, mmio_read_to_smaller32(mmio, base | i, base | (i + 2)),
            mmio_write_to_smaller32(mmio, base | i, base | (i + 2)));
}
