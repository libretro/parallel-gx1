// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPAccelerator.h"

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/DSP/DSPCore.h"
#include "Core/HW/DSP.h"

void dsp_accel_init(dsp_accelerator_t* acc, dsp_interface_t* aram, u8 kind, DSP::SDSP* dsp)
{
  acc->pb = NULL;
  acc->aram = aram;
  acc->dsp = dsp;
  acc->start_address = 0;
  acc->end_address = 0;
  acc->current_address = 0;
  acc->sample_format = 0;
  acc->gain = 0;
  acc->yn1 = 0;
  acc->yn2 = 0;
  acc->pred_scale = 0;
  acc->input = 0;
  acc->reads_stopped = false;
  acc->kind = kind;
}

static void dsp_accel_on_raw_read_end_exception(dsp_accelerator_t* acc)
{
  if (acc->kind == DSP_ACCEL_LLE)
    acc->dsp->SetException(DSP::ExceptionType::AcceleratorRawReadOverflow);
}

static void dsp_accel_on_raw_write_end_exception(dsp_accelerator_t* acc)
{
  if (acc->kind == DSP_ACCEL_LLE)
    acc->dsp->SetException(DSP::ExceptionType::AcceleratorRawWriteOverflow);
}

static void dsp_accel_on_sample_read_end_exception(dsp_accelerator_t* acc)
{
  switch (acc->kind)
  {
  case DSP_ACCEL_LLE:
    acc->dsp->SetException(DSP::ExceptionType::AcceleratorSampleReadOverflow);
    break;
  case DSP_ACCEL_AESND:
    /* exception5 - this updates internal state */
    dsp_accel_set_yn2(acc, acc->yn2);
    dsp_accel_set_pred_scale(acc, acc->pred_scale);
    break;
  case DSP_ACCEL_AXGC:
    dsp_hle_axgc_sample_read_end(acc);
    break;
  case DSP_ACCEL_AXWII:
    dsp_hle_axwii_sample_read_end(acc);
    break;
  }
}

static u16 dsp_accel_get_current_sample(dsp_accelerator_t* acc)
{
  const u32 ca = acc->current_address;
  u16 val = 0;
  /* The lower two bits of the sample format indicate the access size */
  switch (DSP_ACCEL_FORMAT_SIZE(acc->sample_format))
  {
  case DSP_ACCEL_SIZE_4BIT:
    val = dspi_read_aram(acc->aram, ca >> 1);
    if (ca & 1)
      val &= 0xf;
    else
      val >>= 4;
    break;
  case DSP_ACCEL_SIZE_8BIT:
    val = dspi_read_aram(acc->aram, ca);
    break;
  case DSP_ACCEL_SIZE_16BIT:
    val = (u16)((dspi_read_aram(acc->aram, ca * 2) << 8) | dspi_read_aram(acc->aram, ca * 2 + 1));
    break;
  default: /* produces garbage, but affects the current address */
    ERROR_LOG(DSPLLE, "GetCurrentSample() - bad format %#x", (unsigned)acc->sample_format);
    break;
  }
  return val;
}

u16 dsp_accel_read_raw(dsp_accelerator_t* acc)
{
  u16 val = dsp_accel_get_current_sample(acc);
  if (DSP_ACCEL_FORMAT_SIZE(acc->sample_format) != DSP_ACCEL_SIZE_INVALID)
  {
    acc->current_address++;
  }
  else
  {
    acc->current_address = (acc->current_address & ~3) | ((acc->current_address + 1) & 3);
  }

  // There are edge cases that are currently not handled here in u4 and u8 mode
  // In u8 mode, if ea & 1 == 0 and ca == ea + 1, the accelerator can be read twice. Upon the second
  // read, the data returned appears to be the other half of the u16 from the first read, and the
  // DSP resets the current address and throws exception 3

  // During these reads, ca is not incremented normally.

  // Instead, incrementing ca works like this: ca = (ca & ~ 3) | ((ca + 1) & 3)
  // u4 mode extends this further.

  // When ea & 3 == 0, and ca in [ea + 1, ea + 3], the accelerator can be read (4 - (ca - ea - 1))
  // times. On the last read, the data returned appears to be the remaining nibble of the u16 from
  // the first read, and the DSP resets the current address and throws exception 3

  // When ea & 3 == 1, and ca in [ea + 1, ea + 2], the accelerator can be read (4 - (ca - ea - 1))
  // times. On the last read, the data returned appears to be the remaining nibble of the u16 from
  // the first read, and the DSP resets the current address and throws exception 3

  // When ea & 3 == 2, and ca == ea + 1, the accelerator can be read 4 times. On the last read, the
  // data returned appears to be the remaining nibble of the u16 from the first read, and the DSP
  // resets the current address and throws exception 3

  // There are extra extra edge cases if ca, ea, and potentially other registers are adjusted during
  // this pre-reset phase

  // The cleanest way to emulate the normal non-edge behavior is to only reset things if we just
  // read the end address. If the current address is larger than the end address (and not in the
  // edge range), it ignores the end address
  if (acc->current_address - 1 == acc->end_address)
  {
    // Set address back to start address (confirmed on hardware)
    acc->current_address = acc->start_address;
    dsp_accel_on_raw_read_end_exception(acc);
  }

  dsp_accel_set_current_address(acc, acc->current_address);
  return val;
}

void dsp_accel_write_raw(dsp_accelerator_t* acc, u16 value)
{
  // Zelda ucode writes a bunch of zeros to ARAM through d3 during
  // initialization.  Don't know if it ever does it later, too.
  // Pikmin 2 Wii writes non-stop to 0x10008000-0x1000801f (non-zero values too)
  // Zelda TP Wii writes non-stop to 0x10000000-0x1000001f (non-zero values too)

  // Writes only seem to be accepted when the upper most bit of the address is set
  if (acc->current_address & 0x80000000)
  {
    // The format doesn't matter for raw writes; all writes are u16 and the address is treated as if
    // we are in a 16-bit format
    dspi_write_aram(acc->aram, (u8)(value >> 8), acc->current_address * 2);
    dspi_write_aram(acc->aram, (u8)(value & 0xFF), acc->current_address * 2 + 1);
    acc->current_address++;
    dsp_accel_on_raw_write_end_exception(acc);
  }
  else
  {
    ERROR_LOG(DSPLLE, "WriteRaw() - tried to write to address %#x without high bit set",
              acc->current_address);
  }
}

u16 dsp_accel_read_sample(dsp_accelerator_t* acc, const s16* coefs)
{
  if (acc->reads_stopped)
    return 0x0000;

  if (DSP_ACCEL_FORMAT_UNKNOWN(acc->sample_format) != 0)
  {
    WARN_LOG(DSPLLE, "ReadSample() format %#x has unknown upper bits set",
             (unsigned)acc->sample_format);
  }

  u16 val = 0;
  u8 step_size = 0;
  s16 raw_sample;
  if (DSP_ACCEL_FORMAT_DECODE(acc->sample_format) == DSP_ACCEL_DECODE_MMIO_PCM_NO_INC ||
      DSP_ACCEL_FORMAT_DECODE(acc->sample_format) == DSP_ACCEL_DECODE_MMIO_PCM_INC)
  {
    // The addresses can be complete nonsense in either of these modes
    raw_sample = acc->input;
  }
  else
  {
    raw_sample = dsp_accel_get_current_sample(acc);
  }

  int coef_idx = (acc->pred_scale >> 4) & 0x7;

  s32 coef1 = coefs[coef_idx * 2 + 0];
  s32 coef2 = coefs[coef_idx * 2 + 1];

  switch (DSP_ACCEL_FORMAT_DECODE(acc->sample_format))
  {
  case DSP_ACCEL_DECODE_ADPCM:  // ADPCM audio
  {
    // ADPCM really only supports 4-bit decoding, but for larger values on hardware, it just ignores
    // the upper 12 bits
    raw_sample &= 0xF;
    int scale = 1 << (acc->pred_scale & 0xF);

    if (raw_sample >= 8)
      raw_sample -= 16;

    s32 val32 = (scale * raw_sample) + ((0x400 + coef1 * acc->yn1 + coef2 * acc->yn2) >> 11);
    val = (u16)(val32 > 32767 ? 32767 : val32 < -32768 ? -32768 : val32);
    step_size = 2;

    acc->yn2 = acc->yn1;
    acc->yn1 = val;
    acc->current_address += 1;

    // These two cases are handled in a special way, separate from normal overflow handling:
    // the ACCOV exception does not fire at all, the predscale register is not updated,
    // and if the end address is 16-byte aligned, the DSP loops to start_address + 1
    // instead of start_address.
    // TODO: This probably needs to be adjusted when using 8 or 16-bit accesses.
    if ((acc->end_address & 0xf) == 0x0 && acc->current_address == acc->end_address)
    {
      acc->current_address = acc->start_address + 1;
    }
    else if ((acc->end_address & 0xf) == 0x1 && acc->current_address == acc->end_address - 1)
    {
      acc->current_address = acc->start_address;
    }
    // If any of these special cases were hit, the DSP does not update the predscale register.
    else if ((acc->current_address & 15) == 0)
    {
      acc->pred_scale = dspi_read_aram(acc->aram, (acc->current_address & ~15) >> 1);
      acc->current_address += 2;
      step_size += 2;
    }
    break;
  }
  case DSP_ACCEL_DECODE_MMIO_PCM_NO_INC:
  case DSP_ACCEL_DECODE_PCM:  // 16-bit PCM audio
  case DSP_ACCEL_DECODE_MMIO_PCM_INC:
  {
    // Gain seems to only apply for PCM decoding
    u8 gain_shift = 0;
    switch (DSP_ACCEL_FORMAT_GAIN_SCALE(acc->sample_format))
    {
    case DSP_ACCEL_GAIN_SCALE_2048:
      gain_shift = 11;  // x / 2048 = x >> 11
      break;
    case DSP_ACCEL_GAIN_SCALE_1:
      gain_shift = 0;  // x / 1 = x >> 0
      break;
    case DSP_ACCEL_GAIN_SCALE_65536:
      gain_shift = 16;  // x / 65536 = x >> 16
      break;
    default:
      ERROR_LOG(DSPLLE, "ReadSample() invalid gain mode in format %#x",
                (unsigned)acc->sample_format);
      break;
    }
    s32 val32 = (((s32)acc->gain * raw_sample) >> gain_shift) +
                (((coef1 * acc->yn1) >> gain_shift) + ((coef2 * acc->yn2) >> gain_shift));
    val = (u16)(s16)val32;
    acc->yn2 = acc->yn1;
    acc->yn1 = val;
    step_size = 2;
    if (DSP_ACCEL_FORMAT_DECODE(acc->sample_format) != DSP_ACCEL_DECODE_MMIO_PCM_NO_INC)
    {
      acc->current_address += 1;
    }
    break;
  }
  }

  // Check for loop.
  // YN1 and YN2 need to be initialized with their "loop" values,
  // which is usually done upon this exception.
  if (acc->current_address == (acc->end_address + step_size - 1))
  {
    // Set address back to start address.
    acc->current_address = acc->start_address;
    acc->reads_stopped = true;
    dsp_accel_on_sample_read_end_exception(acc);
  }

  dsp_accel_set_current_address(acc, acc->current_address);
  return val;
}

void dsp_accel_do_state(dsp_accelerator_t* acc, PointerWrap& p)
{
  p.Do(acc->start_address);
  p.Do(acc->end_address);
  p.Do(acc->current_address);
  p.Do(acc->sample_format);
  p.Do(acc->yn1);
  p.Do(acc->yn2);
  p.Do(acc->pred_scale);
  p.Do(acc->reads_stopped);
}
