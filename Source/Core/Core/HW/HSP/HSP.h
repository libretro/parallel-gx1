// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

/* The high speed port: the device on it, read and written a transfer at a time by ARAM DMA past
 * ARAM's end. A plain struct and functions on it, as everything here is to be; the devices stay
 * C++ (HSP_Device.h). */

#include "Common/CommonTypes.h"
#include "Core/HW/HSP/HSP_Device.h"

class PointerWrap;

typedef struct hsp
{
  /* made by hsp_set_device, deleted when replaced or at shutdown */
  HSP::IHSPDevice* device;
} hsp_t;

/* Gone with the system, the device too */
void hsp_destroy(hsp_t* hsp);

void hsp_init(hsp_t* hsp);
void hsp_shutdown(hsp_t* hsp);
void hsp_do_state(hsp_t* hsp, PointerWrap& p);

/* HSP::TRANSFER_SIZE bytes at @address */
void hsp_read(hsp_t* hsp, u32 address, u8* data);
void hsp_write(hsp_t* hsp, u32 address, const u8* data);

void hsp_set_device(hsp_t* hsp, HSP::HSPDeviceType device);
