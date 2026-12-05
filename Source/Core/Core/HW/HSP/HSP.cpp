// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/HSP/HSP.h"

#include <stdio.h>

#include "Common/ChunkFile.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/HSP/HSP_Device.h"

void hsp_destroy(hsp_t* hsp)
{
  delete hsp->device;
}

void hsp_init(hsp_t* hsp)
{
  hsp_set_device(hsp, Config::Get(Config::MAIN_HSP_DEVICE));
}

void hsp_shutdown(hsp_t* hsp)
{
  delete hsp->device;
  hsp->device = NULL;
}

void hsp_read(hsp_t* hsp, u32 address, u8* data)
{
  DEBUG_LOG(HSP, "HSP read from 0x%08x", address);

  hsp->device->Read(address, data);
}

void hsp_write(hsp_t* hsp, u32 address, const u8* data)
{
#if defined(_DEBUG) || defined(DEBUGFAST)
  char bytes[HSP::TRANSFER_SIZE * 3];
  size_t i;
  for (i = 0; i < HSP::TRANSFER_SIZE; i++)
    snprintf(bytes + i * 3, sizeof(bytes) - i * 3, i ? " %02x" : "%02x", data[i]);
  DEBUG_LOG(HSP, "HSP write to 0x%08x: %s", address, bytes);
#endif

  hsp->device->Write(address, data);
}

void hsp_do_state(hsp_t* hsp, PointerWrap& p)
{
  const HSP::HSPDeviceType current_type = hsp->device->GetDeviceType();
  HSP::HSPDeviceType state_type = current_type;
  p.Do(state_type);

  // If the type doesn't match, switch to the right device type
  if (state_type != current_type)
    hsp_set_device(hsp, state_type);

  hsp->device->DoState(p);
}

void hsp_set_device(hsp_t* hsp, HSP::HSPDeviceType device)
{
  // the new one is made before the old one goes
  HSP::IHSPDevice* const old_device = hsp->device;
  hsp->device = HSP::HSPDevice_Create(device);
  delete old_device;
}
