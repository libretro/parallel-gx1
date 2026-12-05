// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"

class PointerWrap;
typedef struct dsp_interface dsp_interface_t;

namespace DSP
{
struct SDSP;
}

/* Whose accelerator it is, which decides what its end exceptions do */
enum
{
  DSP_ACCEL_LLE = 0,
  DSP_ACCEL_AESND,
  DSP_ACCEL_AXGC,
  DSP_ACCEL_AXWII
};

/* The sample format register: bits 0-1 the access size, 2-3 the decoding, 4-5 the gain scale (a
 * PCM sample is multiplied by the gain, then divided by it), the rest unknown. */
#define DSP_ACCEL_FORMAT_SIZE(format) ((format) & 3)
#define DSP_ACCEL_FORMAT_DECODE(format) (((format) >> 2) & 3)
#define DSP_ACCEL_FORMAT_GAIN_SCALE(format) (((format) >> 4) & 3)
#define DSP_ACCEL_FORMAT_UNKNOWN(format) ((format) >> 6)

enum
{
  DSP_ACCEL_SIZE_4BIT = 0,
  DSP_ACCEL_SIZE_8BIT = 1,
  DSP_ACCEL_SIZE_16BIT = 2,
  DSP_ACCEL_SIZE_INVALID = 3
};

enum
{
  DSP_ACCEL_DECODE_ADPCM = 0,           /* ADPCM reads from ARAM, ACCA increments */
  DSP_ACCEL_DECODE_MMIO_PCM_NO_INC = 1, /* PCM reads from ACIN, ACCA doesn't increment */
  DSP_ACCEL_DECODE_PCM = 2,             /* PCM reads from ARAM, ACCA increments */
  DSP_ACCEL_DECODE_MMIO_PCM_INC = 3     /* PCM reads from ACIN, ACCA increments */
};

enum
{
  DSP_ACCEL_GAIN_SCALE_2048 = 0,
  DSP_ACCEL_GAIN_SCALE_1 = 1,
  DSP_ACCEL_GAIN_SCALE_65536 = 2,
  DSP_ACCEL_GAIN_SCALE_INVALID = 3
};

#define DSP_ACCEL_START_END_ADDRESS_MASK 0x3fffffff
#define DSP_ACCEL_CURRENT_ADDRESS_MASK 0xbfffffff

/* The DSP accelerator: its registers, read and written as fields but for the setters below.
 * @aram: where every accelerator reads and writes, LLE's and the HLE microcodes' alike; @dsp: the
 * LLE DSP an exception is raised in; @pb: the AX parameter block of the voice it reads for. */
typedef struct dsp_accelerator
{
  dsp_interface_t* aram;
  DSP::SDSP* dsp;
  void* pb;

  u32 start_address;
  u32 end_address;
  u32 current_address;
  u16 sample_format;
  s16 gain;
  s16 yn1;
  s16 yn2;
  u16 pred_scale;
  u16 input;

  /* When an ACCOV is triggered, the accelerator stops reading back anything and updating the
   * current address register, unless the YN2 register is written to. This is kept track of
   * internally; this state is not exposed via any register. */
  bool reads_stopped;
  u8 kind;
} dsp_accelerator_t;

/* As made anew: its registers cleared */
void dsp_accel_init(dsp_accelerator_t* acc, dsp_interface_t* aram, u8 kind, DSP::SDSP* dsp);

u16 dsp_accel_read_sample(dsp_accelerator_t* acc, const s16* coefs);
/* Zelda ucode reads ARAM through 0xffd3. */
u16 dsp_accel_read_raw(dsp_accelerator_t* acc);
void dsp_accel_write_raw(dsp_accelerator_t* acc, u16 value);

void dsp_accel_do_state(dsp_accelerator_t* acc, PointerWrap& p);

/* The registers a write changes more of */
static inline void dsp_accel_set_start_address(dsp_accelerator_t* acc, u32 address)
{
  acc->start_address = address & DSP_ACCEL_START_END_ADDRESS_MASK;
}
static inline void dsp_accel_set_end_address(dsp_accelerator_t* acc, u32 address)
{
  acc->end_address = address & DSP_ACCEL_START_END_ADDRESS_MASK;
}
static inline void dsp_accel_set_current_address(dsp_accelerator_t* acc, u32 address)
{
  acc->current_address = address & DSP_ACCEL_CURRENT_ADDRESS_MASK;
}
/* resumes reads */
static inline void dsp_accel_set_yn2(dsp_accelerator_t* acc, s16 yn2)
{
  acc->yn2 = yn2;
  acc->reads_stopped = false;
}
static inline void dsp_accel_set_pred_scale(dsp_accelerator_t* acc, u16 pred_scale)
{
  acc->pred_scale = pred_scale & 0x7f;
}

/* An AX voice's sample read end: loops it or stops it. Defined with the AX microcodes, one for
 * the GameCube's parameter blocks and one for the Wii's. */
void dsp_hle_axgc_sample_read_end(dsp_accelerator_t* acc);
void dsp_hle_axwii_sample_read_end(dsp_accelerator_t* acc);
