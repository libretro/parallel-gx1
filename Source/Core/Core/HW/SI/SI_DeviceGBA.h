/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_GBA_H
#define CORE_HW_SI_SI_DEVICE_GBA_H

/* The GameBoy Advance "Link Cable", to a GBA emulator that connects over TCP */

#include <retro_common_api.h>

#include "Core/HW/SI/SI_Device.h"

RETRO_BEGIN_DECLS

si_device_t *si_gba_new(const si_device_t *base);
void si_gba_deinit(si_device_t *device);
int si_gba_run_buffer(si_device_t *device, u8 *buffer);
int si_gba_transfer_interval(si_device_t *device);

/* Where it is with its command, for every state (si_do_links). The emulator itself is in none. */
void si_gba_do_link(si_device_t *device, struct pointer_wrap *p);
/* A state was loaded: is_rewound where it is gone back to in play, and is_all where it had the
 * above */
void si_gba_loaded(si_device_t *device, bool is_rewound, bool is_all);

/* No emulator can connect any more, until there is another device. The devices are gone. */
void si_gba_shutdown_connections(void);

RETRO_END_DECLS

#endif
