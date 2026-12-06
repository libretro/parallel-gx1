// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/HSP/HSP_Device.h"

#include "Common/ChunkFile.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/HSP/HSP.h"

/* The port's host (HSP_Device.h, HSP.h) */
int hsp_host_configured_device(void)
{
  return static_cast<int>(Config::Get(Config::MAIN_HSP_DEVICE));
}

uint32_t hsp_host_aram_expansion_size(void)
{
  return Config::Get(Config::MAIN_ARAM_EXPANSION_SIZE);
}

void hsp_do_state(hsp_t* hsp, PointerWrap& p)
{
  const int current_type = hsp->device->type;
  int state_type = current_type;
  p.Do(state_type);

  // If the type doesn't match, switch to the right device type
  if (state_type != current_type)
    hsp_set_device(hsp, state_type);

  switch (hsp->device->type)
  {
  case HSP_DEVICE_ARAM_EXPANSION:
  {
    u32 size;
    u8* const ptr = hsp_aram_expansion_memory(hsp->device, &size);
    p.DoArray(ptr, size);
    break;
  }
  case HSP_DEVICE_GBPLAYER:
    hsp_gbplayer_do_state(hsp->device, p);
    break;
  default:
    break;
  }
}
