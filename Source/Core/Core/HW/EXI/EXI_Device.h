/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_H
#define CORE_HW_EXI_EXI_DEVICE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/HW/EXI/EXI_Types.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct memcard_header_data;
struct pointer_wrap;

/* What a device is, which its calls branch on; an empty slot has one too. States have the numbers
 * (exi_do_registers): new ones go last. */
typedef enum exi_device_class
{
   EXI_CLASS_EMPTY,
   EXI_CLASS_DUMMY,
   EXI_CLASS_MEMORY_CARD,
   EXI_CLASS_IPL,
   EXI_CLASS_AD16,
   EXI_CLASS_MIC,
   EXI_CLASS_ETHERNET,
   EXI_CLASS_MODEM,
   EXI_CLASS_GECKO,
   EXI_CLASS_AGP,
   EXI_CLASS_BASEBOARD
} exi_device_class_t;

/* First in every device's own struct, which is cast to it and back */
typedef struct exi_device
{
   core_system_t *system;
   exi_device_class_t device_class;
   /* As the settings and the states have it: more than one can be of a class */
   exi_device_type_t type;
} exi_device_t;

/* Made as the type says, for a channel; never NULL */
exi_device_t *exi_device_new(core_system_t *system, exi_device_type_t type, int channel_num,
      const struct memcard_header_data *header_data);
/* NULL is let be */
void exi_device_free(exi_device_t *device);

/* These branch to the device this is. What it has no call of its own for does nothing, but for
 * the transfers, which then go a byte at a time. */

/* Immediate: up to four bytes, the first the highest */
void exi_device_imm_write(exi_device_t *device, u32 data, u32 size);
u32 exi_device_imm_read(exi_device_t *device, u32 size);
void exi_device_imm_read_write(exi_device_t *device, u32 *data, u32 size);

void exi_device_dma_write(exi_device_t *device, u32 address, u32 size);
void exi_device_dma_read(exi_device_t *device, u32 address, u32 size);

/* Whether the device itself says when a transfer is complete */
bool exi_device_delays_completion(const exi_device_t *device);
bool exi_device_is_present(const exi_device_t *device);
void exi_device_set_cs(exi_device_t *device, u32 cs);
void exi_device_do_state(exi_device_t *device, struct pointer_wrap *p);
/* What a device has besides that, which is in held states only: behind the others' end
 * (exi_do_registers) */
bool exi_device_has_registers(const exi_device_t *device);
void exi_device_do_registers(exi_device_t *device, struct pointer_wrap *p, bool is_rewound);
/* A state was loaded that has none of it. Whether the program takes the device's interrupts says
 * that it has them on. */
void exi_device_resume(exi_device_t *device, bool is_listened_to);
/* What the program has of the network at the device's other end, for every state; that itself goes
 * on from where it is. A device of another network has all of it too. */
bool exi_device_has_network(const exi_device_t *device);
void exi_device_do_network(exi_device_t *device, struct pointer_wrap *p);
/* A state was loaded, for any device: is_rewound where it is gone back to in play, and is_all where
 * it had the above */
void exi_device_loaded(exi_device_t *device, bool is_rewound, bool is_all);
/* Whether it raises an interrupt */
bool exi_device_is_interrupt_set(exi_device_t *device);

RETRO_END_DECLS

#endif
