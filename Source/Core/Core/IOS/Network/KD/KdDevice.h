/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_NETWORK_KD_KD_DEVICE_H
#define CORE_IOS_NETWORK_KD_KD_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/net/kd/request, WiiConnect24: it downloads, and sends mails, when it is asked to and when
 * its scheduler has it. NULL when out of memory. The time device outlives it. */
ios_device_t *ios_kd_device_new(ios_kernel_t *kernel, const ios_device_t *time_device);

/* What a title waits for, for ios_network_do_state. device can be NULL, and is_same is for a state
 * of this run. */
void ios_kd_do_network(ios_device_t *device, struct pointer_wrap *p, bool is_same);
/* For ios_network_cut_off; device can be NULL */
void ios_kd_cut_off(ios_device_t *device);

RETRO_END_DECLS

#endif
