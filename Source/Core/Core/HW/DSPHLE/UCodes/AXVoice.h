/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The processing of a voice. It is the same on the GameCube and the Wii but for the parameter
 * blocks, so this file is included by both, with AX_PB the type of theirs: the GameCube's when
 * AX_GC is defined, the Wii's when AX_WII is. */

#if !defined(AX_GC) && !defined(AX_WII)
#error AXVoice.h included without specifying version
#endif

#include <stddef.h>
#include <string.h>

#if defined(_M_X86_64)
#include <emmintrin.h>
#elif defined(_M_ARM_64)
#include <arm_neon.h>
#endif

#include "Common/Inline.h"
#include "Common/Swap.h"
#include "Core/DSP/DSPAccelerator.h"
#include "Core/HW/DSPHLE/UCodes/AX.h"
#include "Core/HW/DSPHLE/UCodes/AXStructs.h"
#include "Core/HW/Memmap.h"

#ifdef AX_GC
#define AX_PB          ax_pb_t
#define AX_BUFFERS     AX_GC_BUFFERS
#define AX_MAX_SAMPLES AX_SAMPLES_PER_MS
#else
#define AX_PB          ax_pb_wii_t
#define AX_BUFFERS     AX_WII_BUFFERS
#define AX_MAX_SAMPLES AX_WII_SAMPLES
#endif

#define HILO_TO_32(name) (((u32)name##_hi << 16) | name##_lo)

/* A frame has at most this many voices. Real games have far fewer: a list with more goes round in
 * a circle. */
#define AX_MAX_VOICES 4096

/* Where in a PB each buffer's volume is, and its last sample */
typedef struct ax_mixer_place
{
   u16 volume;
   u16 dpop;
} ax_mixer_place_t;

#define AX_PLACE(name) {offsetof(AX_PB, mixer.name), offsetof(AX_PB, dpop.name)}

static const ax_mixer_place_t s_mixer_places[AX_BUFFERS] = {
      AX_PLACE(main_left), AX_PLACE(main_right), AX_PLACE(main_surround),
      AX_PLACE(auxA_left), AX_PLACE(auxA_right), AX_PLACE(auxA_surround),
      AX_PLACE(auxB_left), AX_PLACE(auxB_right), AX_PLACE(auxB_surround),
#ifdef AX_WII
      AX_PLACE(auxC_left), AX_PLACE(auxC_right), AX_PLACE(auxC_surround),
#endif
};

/* ---- The parameter blocks */

/* @size bytes of 16-bit words between emulated memory and a PB, either way */
static void ax_copy_words(void *to, const void *from, size_t size)
{
   u8 *const dst       = (u8*)to;
   const u8 *const src = (const u8*)from;
   size_t i            = 0;
#if defined(_M_X86_64)
   for (; i + 16 <= size; i += 16)
   {
      const __m128i v = _mm_loadu_si128((const __m128i*)(src + i));
      _mm_storeu_si128((__m128i*)(dst + i),
            _mm_or_si128(_mm_slli_epi16(v, 8), _mm_srli_epi16(v, 8)));
   }
#elif defined(_M_ARM_64)
   for (; i + 16 <= size; i += 16)
      vst1q_u8(dst + i, vrev16q_u8(vld1q_u8(src + i)));
#endif
   for (; i < size; i += sizeof(u16))
   {
      /* a game may have them at any address */
      u16 v;
      memcpy(&v, src + i, sizeof(v));
      v = common_swap16(v);
      memcpy(dst + i, &v, sizeof(v));
   }
}

/* Applies the updates for a millisecond to a PB. They are at @updates, in emulated memory. */
static void ax_apply_updates(AX_PB *pb, const u8 *updates, u32 ms)
{
   u32 start = 0;
   u32 count;
   u32 i;

   for (i = 0; i < ms; i++)
      start += pb->updates.num_updates[i];
   count = pb->updates.num_updates[ms];
   if (start >= PB_UPDATES_MAX || count > PB_UPDATES_MAX - start)
      return;

   for (i = start; i < start + count; i++)
   {
      const u8 *const update = updates + i * sizeof(ax_pb_update_t);
      u32 word               = common_read_be16(update);
#ifdef AX_WII
      /* it is where the word is in emulated memory, which has the shorter high-pass filter */
      if (word >= (offsetof(AX_PB, biquad) + sizeof(ax_pb_high_pass_filter_t)) / sizeof(u16))
         word += (sizeof(ax_pb_biquad_filter_t) - sizeof(ax_pb_high_pass_filter_t)) / sizeof(u16);
#endif
      if (word < sizeof(*pb) / sizeof(u16))
         ((u16*)pb)[word] = common_read_be16(update + 2);
   }
}

/* ---- The samples of a voice */

/* An accelerator's sample read end for the voice it reads: loops it, or stops it.
 * On real hardware an exception raised by the accelerator does this. */
#ifdef AX_GC
void dsp_hle_axgc_sample_read_end(dsp_accelerator_t *acc)
#else
void dsp_hle_axwii_sample_read_end(dsp_accelerator_t *acc)
#endif
{
   AX_PB *const pb = (AX_PB*)acc->pb;
   if (!pb->audio_addr.looping)
   {
      pb->running = 0;
      return;
   }

   /* Set the ADPCM info to continue processing at loop_addr. */
   dsp_accel_set_pred_scale(acc, pb->adpcm_loop_info.pred_scale);
   if (pb->is_stream != 1)
   {
      acc->yn1 = pb->adpcm_loop_info.yn1;
      dsp_accel_set_yn2(acc, pb->adpcm_loop_info.yn2);
   }
   else
   {
      /* Refresh YN2. This indirectly causes the accelerator to resume reads. */
      dsp_accel_set_yn2(acc, acc->yn2);
#ifdef AX_GC
      /* If we're streaming, increment the loop counter. */
      pb->loop_counter++;
#endif
   }
}

static void ax_accelerator_setup(dsp_accelerator_t *acc, AX_PB *pb)
{
   acc->pb = pb;
   dsp_accel_set_start_address(acc, HILO_TO_32(pb->audio_addr.loop_addr));
   dsp_accel_set_end_address(acc, HILO_TO_32(pb->audio_addr.end_addr));
   dsp_accel_set_current_address(acc, HILO_TO_32(pb->audio_addr.cur_addr));
   acc->sample_format = pb->audio_addr.sample_format;
   acc->yn1           = pb->adpcm.yn1;
   dsp_accel_set_yn2(acc, pb->adpcm.yn2);
   acc->gain = pb->adpcm.gain;
   dsp_accel_set_pred_scale(acc, pb->adpcm.pred_scale);
}

/* Reads samples, and resamples them to @count at the wanted sample rate. They come from the
 * accelerator when one is given, with the voice's coefficients to decode them, or else from
 * @input: a branch that each call's constants resolve.
 *
 * Without @coeffs, those of the DSP's ROM, SRCTYPE_POLYPHASE is SRCTYPE_LINEAR.
 *
 * @ratio is the input to output ratio and @pos the position in the input, both in 16.16; what is
 * returned is the position after. The first sample is not at 0 but at the fraction it starts
 * with, which avoids discontinuities, especially with very low ratios which interpolate a lot of
 * values between two "real" samples. @last_samples are the 4 read before, and then the last. */
static DOLPHIN_FORCE_INLINE u32 ax_resample(dsp_accelerator_t *acc, const s16 *adpcm_coefs,
      const s16 *input, s16 *output, u32 count, s16 *last_samples, u32 pos, u32 ratio,
      int srctype, const s16 *coeffs)
{
#define AX_READ_SAMPLE() (acc ? (s16)dsp_accel_read_sample(acc, adpcm_coefs) : *input++)
   s32 t0, t1, t2, t3;
   u32 i;

   if (srctype != SRCTYPE_POLYPHASE && srctype != SRCTYPE_LINEAR)
   {
      /* No sample rate conversion here */
      for (i = 0; i < count; i++)
         output[i] = AX_READ_SAMPLE();
      memcpy(last_samples, output + count - 4, 4 * sizeof(s16));
      return pos;
   }

   if (srctype != SRCTYPE_POLYPHASE)
      coeffs = NULL;
   t0 = last_samples[0];
   t1 = last_samples[1];
   t2 = last_samples[2];
   t3 = last_samples[3];
   for (i = 0; i < count; i++)
   {
      pos += ratio;
      while (pos >= 0x10000)
      {
         t0 = t1;
         t1 = t2;
         t2 = t3;
         t3 = AX_READ_SAMPLE();
         pos -= 0x10000;
      }

      if (coeffs)
      {
         const s16 *const c = &coeffs[(pos >> 9) << 2];
         output[i] = (s16)dsp_saturate_s16(
               ((s64)t0 * c[0] + (s64)t1 * c[1] + (s64)t2 * c[2] + (s64)t3 * c[3]) >> 15);
      }
      else
      {
         /* the two products are of parts of 0x10000, so their sum fits */
         output[i] = (s16)((t0 * (s32)(0x10000 - pos) + t1 * (s32)pos) >> 16);
      }
   }
   last_samples[0] = (s16)t0;
   last_samples[1] = (s16)t1;
   last_samples[2] = (s16)t2;
   last_samples[3] = (s16)t3;
   return pos;
#undef AX_READ_SAMPLE
}

/* The highest input to output ratio whose samples are read ahead, those of a call at once */
#define AX_BULK_RATIO 0x40000u

/* The outputs of ax_resample_bulk that are made 4 at a time, with @coeffs: returns how many. The
 * first is at @pos, whose whole part tells where it is in @input. */
static INLINE u32 ax_resample_4(
      s16 *output, const s16 *input, u32 count, u32 pos, u32 ratio, const s16 *coeffs)
{
   u32 i = 0;
#if defined(_M_X86_64)
#define AX_LOAD_4(from) _mm_loadl_epi64((const __m128i*)(from))
#define AX_COEFFS_AT(at) AX_LOAD_4(&coeffs[((at) & 0xffff) >> 9 << 2])
   const __m128i low_bits = _mm_set1_epi32(0x7fff);
   for (; i + 4 <= count; i += 4)
   {
      const u32 pos1 = pos + ratio;
      const u32 pos2 = pos1 + ratio;
      const u32 pos3 = pos2 + ratio;
      /* two sums of two products each output. One of four times -0x8000 is the only one that does
       * not fit, and turns into the only -0x80000000. */
      const __m128i a = _mm_madd_epi16(
            _mm_unpacklo_epi64(AX_LOAD_4(input + (pos >> 16)), AX_LOAD_4(input + (pos1 >> 16))),
            _mm_unpacklo_epi64(AX_COEFFS_AT(pos), AX_COEFFS_AT(pos1)));
      const __m128i b = _mm_madd_epi16(
            _mm_unpacklo_epi64(AX_LOAD_4(input + (pos2 >> 16)), AX_LOAD_4(input + (pos3 >> 16))),
            _mm_unpacklo_epi64(AX_COEFFS_AT(pos2), AX_COEFFS_AT(pos3)));
      const __m128i first  = _mm_castps_si128(_mm_shuffle_ps(
            _mm_castsi128_ps(a), _mm_castsi128_ps(b), _MM_SHUFFLE(2, 0, 2, 0)));
      const __m128i second = _mm_castps_si128(_mm_shuffle_ps(
            _mm_castsi128_ps(a), _mm_castsi128_ps(b), _MM_SHUFFLE(3, 1, 3, 1)));
      const __m128i lowest = _mm_set1_epi32((int)0x80000000u);
      /* the sum of both may not fit either, but its part from bit 15 on does */
      const __m128i carry  = _mm_srli_epi32(_mm_add_epi32(
            _mm_and_si128(first, low_bits), _mm_and_si128(second, low_bits)), 15);
      const __m128i wrong  = _mm_add_epi32(
            _mm_cmpeq_epi32(first, lowest), _mm_cmpeq_epi32(second, lowest));
      __m128i sum          = _mm_add_epi32(
            _mm_srai_epi32(first, 15), _mm_srai_epi32(second, 15));
      sum = _mm_sub_epi32(_mm_add_epi32(sum, carry), _mm_slli_epi32(wrong, 17));
      _mm_storel_epi64((__m128i*)(output + i), _mm_packs_epi32(sum, sum));
      pos = pos3 + ratio;
   }
#undef AX_COEFFS_AT
#undef AX_LOAD_4
#elif defined(_M_ARM_64)
   for (; i < count; i++)
   {
      const int32x4_t products =
         vmull_s16(vld1_s16(input + (pos >> 16)), vld1_s16(&coeffs[(pos & 0xffff) >> 9 << 2]));
      output[i] = (s16)dsp_saturate_s16(vaddlvq_s32(products) >> 15);
      pos      += ratio;
   }
#else
   (void)output;
   (void)input;
   (void)count;
   (void)pos;
   (void)ratio;
   (void)coeffs;
#endif
   return i;
}

/* ax_resample from the accelerator, with the samples it needs read in one go. They are behind the
 * last 4, and each output's are at the whole part of its position. */
static u32 ax_resample_bulk(dsp_accelerator_t *acc, const s16 *adpcm_coefs, s16 *output,
      u32 count, s16 *last_samples, u32 pos, u32 ratio, const s16 *coeffs)
{
   s16 input[4 + AX_MAX_SAMPLES * (AX_BULK_RATIO >> 16) + 1];
   const u32 needed = (pos + count * ratio) >> 16;
   u32 i;

   memcpy(input, last_samples, 4 * sizeof(s16));
   dsp_accel_read_samples(acc, adpcm_coefs, input + 4, needed);
   i    = coeffs ? ax_resample_4(output, input, count, pos + ratio, ratio, coeffs) : 0;
   pos += i * ratio;
   for (; i < count; i++)
   {
      const s16 *from;
      pos += ratio;
      from = &input[pos >> 16];
      if (coeffs)
      {
         const s16 *const c = &coeffs[(pos & 0xffff) >> 9 << 2];
         output[i]          = (s16)dsp_saturate_s16(((s64)from[0] * c[0] + (s64)from[1] * c[1]
                  + (s64)from[2] * c[2] + (s64)from[3] * c[3]) >> 15);
      }
      else
      {
         const s32 part = (s32)(pos & 0xffff);
         output[i]      = (s16)((from[0] * (0x10000 - part) + from[1] * part) >> 16);
      }
   }
   memcpy(last_samples, input + needed, 4 * sizeof(s16));
   return pos & 0xffff;
}

/* Read <count> input samples from ARAM, decoding and converting rate if required. */
static void ax_get_input_samples(
      dsp_accelerator_t *acc, AX_PB *pb, s16 *samples, u32 count, const s16 *coeffs)
{
   const u32 ratio = HILO_TO_32(pb->src.ratio);
   ax_accelerator_setup(acc, pb);

   /* there are 4 sets of them */
   if (coeffs)
      coeffs += (pb->coef_select & 3) * (AX_COEFFS / 4);
   if (pb->src_type != SRCTYPE_POLYPHASE && pb->src_type != SRCTYPE_LINEAR)
   {
      /* No sample rate conversion here */
      dsp_accel_read_samples(acc, pb->adpcm.coefs, samples, count);
      memcpy(pb->src.last_samples, samples + count - 4, 4 * sizeof(s16));
   }
   else if (ratio <= AX_BULK_RATIO)
      pb->src.cur_addr_frac = (u16)ax_resample_bulk(acc, pb->adpcm.coefs, samples, count,
            pb->src.last_samples, pb->src.cur_addr_frac, ratio,
            pb->src_type == SRCTYPE_POLYPHASE ? coeffs : NULL);
   else
      pb->src.cur_addr_frac = (u16)ax_resample(acc, pb->adpcm.coefs, NULL, samples, count,
            pb->src.last_samples, pb->src.cur_addr_frac, ratio, pb->src_type, coeffs);

   /* Update current position, YN1, YN2 and pred scale in the PB. */
   pb->audio_addr.cur_addr_hi = (u16)(acc->current_address >> 16);
   pb->audio_addr.cur_addr_lo = (u16)acc->current_address;
   pb->adpcm.yn1              = acc->yn1;
   pb->adpcm.yn2              = acc->yn2;
   pb->adpcm.pred_scale       = acc->pred_scale;
}

static INLINE s32 ax_scale(s16 sample, u32 volume)
{
   const s32 scaled = (sample * (s32)(volume & 0xFFFF)) >> 15;
   return scaled < -0x8000 ? -0x8000 : scaled > 0x7FFF ? 0x7FFF : scaled;
}

#if defined(_M_X86_64)
typedef __m128i ax_volumes_t; /* of 8 samples */

static INLINE ax_volumes_t ax_volumes_8(u32 volume, u32 delta)
{
   return _mm_add_epi16(_mm_set1_epi16((short)volume),
         _mm_mullo_epi16(_mm_set1_epi16((short)delta), _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7)));
}

static INLINE __m128i ax_scale_8(__m128i in, ax_volumes_t volumes, bool is_signed)
{
   const __m128i low = _mm_mullo_epi16(in, volumes);
   __m128i high      = _mm_mulhi_epi16(in, volumes);
   /* an unsigned volume from 0x8000 on was taken for 0x10000 less */
   if (!is_signed)
      high = _mm_add_epi16(high, _mm_and_si128(in, _mm_srai_epi16(volumes, 15)));
   return _mm_packs_epi32(_mm_srai_epi32(_mm_unpacklo_epi16(low, high), 15),
         _mm_srai_epi32(_mm_unpackhi_epi16(low, high), 15));
}
#elif defined(_M_ARM_64)
typedef uint16x8_t ax_volumes_t; /* of 8 samples */

static INLINE ax_volumes_t ax_volumes_8(u32 volume, u32 delta)
{
   static const u16 places[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
   return vmlaq_n_u16(vdupq_n_u16((u16)volume), vld1q_u16(places), (u16)delta);
}

static INLINE int16x8_t ax_scale_8(int16x8_t in, ax_volumes_t volumes, bool is_signed)
{
   const int16x8_t as_signed = vreinterpretq_s16_u16(volumes);
   int32x4_t a, b;
   if (is_signed)
   {
      a = vmull_s16(vget_low_s16(in), vget_low_s16(as_signed));
      b = vmull_high_s16(in, as_signed);
   }
   else
   {
      a = vmulq_s32(vmovl_s16(vget_low_s16(in)),
            vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(volumes))));
      b = vmulq_s32(vmovl_high_s16(in), vreinterpretq_s32_u32(vmovl_high_u16(volumes)));
   }
   return vqshrn_high_n_s32(vqshrn_n_s32(a, 15), b, 15);
}
#endif

/* The part of ax_apply_envelope that is 8 samples at a time; returns how many it did */
static INLINE u32 ax_apply_envelope_8(
      s16 *samples, u32 count, u32 volume, u32 delta, bool is_signed)
{
   u32 i = 0;
#if defined(_M_X86_64)
   const __m128i step   = _mm_set1_epi16((short)(8 * delta));
   ax_volumes_t volumes = ax_volumes_8(volume, delta);
   for (; i + 8 <= count; i += 8)
   {
      __m128i *const at = (__m128i*)(samples + i);
      _mm_storeu_si128(at, ax_scale_8(_mm_loadu_si128(at), volumes, is_signed));
      volumes = _mm_add_epi16(volumes, step);
   }
#elif defined(_M_ARM_64)
   const uint16x8_t step = vdupq_n_u16((u16)(8 * delta));
   ax_volumes_t volumes  = ax_volumes_8(volume, delta);
   for (; i + 8 <= count; i += 8)
   {
      vst1q_s16(samples + i, ax_scale_8(vld1q_s16(samples + i), volumes, is_signed));
      volumes = vaddq_u16(volumes, step);
   }
#else
   (void)samples;
   (void)count;
   (void)volume;
   (void)delta;
   (void)is_signed;
#endif
   return i;
}

/* A global volume ramp of the samples, from the volume envelope's parameters */
static void ax_apply_envelope(s16 *samples, u32 count, ax_pb_volume_envelope_t *envelope)
{
#ifdef AX_GC
   const bool is_signed = true;
#else
   const bool is_signed = false;
#endif
   const u32 volume = (u32)envelope->cur_volume;
   const u32 delta  = (u32)envelope->cur_volume_delta;
   u32 i            = ax_apply_envelope_8(samples, count, volume, delta, is_signed);

   for (; i < count; i++)
   {
      const u16 bits = (u16)(volume + i * delta);
      samples[i]     = (s16)dsp_saturate_s16(
            (samples[i] * (is_signed ? (s32)(s16)bits : (s32)bits)) >> 15);
   }
   envelope->cur_volume = (s16)(volume + count * delta);
}

/* The part of ax_mix_add that is 8 samples at a time; returns how many it did */
static INLINE u32 ax_mix_add_8(s32 *out, const s16 *input, u32 count, u32 volume, u32 delta)
{
   u32 i = 0;
#if defined(_M_X86_64)
   const __m128i step   = _mm_set1_epi16((short)(8 * delta));
   ax_volumes_t volumes = ax_volumes_8(volume, delta);
   for (; i + 8 <= count; i += 8)
   {
      const __m128i samples =
         ax_scale_8(_mm_loadu_si128((const __m128i*)(input + i)), volumes, false);
      const __m128i signs   = _mm_srai_epi16(samples, 15);
      __m128i *const to     = (__m128i*)(out + i);
      _mm_storeu_si128(to,
            _mm_add_epi32(_mm_loadu_si128(to), _mm_unpacklo_epi16(samples, signs)));
      _mm_storeu_si128(to + 1,
            _mm_add_epi32(_mm_loadu_si128(to + 1), _mm_unpackhi_epi16(samples, signs)));
      volumes = _mm_add_epi16(volumes, step);
   }
#elif defined(_M_ARM_64)
   const uint16x8_t step = vdupq_n_u16((u16)(8 * delta));
   ax_volumes_t volumes  = ax_volumes_8(volume, delta);
   for (; i + 8 <= count; i += 8)
   {
      const int16x8_t samples = ax_scale_8(vld1q_s16(input + i), volumes, false);
      vst1q_s32(out + i, vaddw_s16(vld1q_s32(out + i), vget_low_s16(samples)));
      vst1q_s32(out + i + 4, vaddw_high_s16(vld1q_s32(out + i + 4), samples));
      volumes = vaddq_u16(volumes, step);
   }
#else
   (void)out;
   (void)input;
   (void)count;
   (void)volume;
   (void)delta;
#endif
   return i;
}

/* Add samples to an output buffer, with optional volume ramping. The volume is in 1.15, unsigned,
 * and the last sample is kept in @dpop. */
static void ax_mix_add(
      s32 *out, const s16 *input, u32 count, ax_volume_t *vd, s16 *dpop, bool ramp)
{
   const u32 volume = vd->volume;
   const u32 delta  = ramp ? vd->volume_delta : 0;
   u32 i            = ax_mix_add_8(out, input, count, volume, delta);

   for (; i < count; i++)
      out[i] = (s32)((u32)out[i] + (u32)ax_scale(input[i], volume + i * delta));
   vd->volume = (u16)(volume + count * delta);
   *dpop      = (s16)ax_scale(input[count - 1], volume + (count - 1) * delta);
}

/* As dsp_saturate_s16, but a branch, for what the next sample needs: it does not wait for one that
 * is told right, and hardly any is out of range */
static INLINE s32 ax_saturate_likely(s64 sample)
{
   if ((u64)(sample + 0x8000) > 0xFFFF)
      return sample > 0 ? 0x7FFF : -0x8000;
   return (s32)sample;
}

/* Execute a low pass filter on the samples using one history value. */
static void ax_low_pass_filter(s16 *samples, u32 count, ax_pb_low_pass_filter_t *f)
{
   s32 yn1 = f->yn1;
   u32 i;
   for (i = 0; i < count; i++)
   {
      yn1        = ax_saturate_likely(((s64)f->a0 * samples[i] + (s64)f->b0 * yn1) >> 15);
      samples[i] = (s16)yn1;
   }
   f->yn1 = (s16)yn1;
}

#ifdef AX_WII
static void ax_biquad_filter(s16 *samples, u32 count, ax_pb_biquad_filter_t *f)
{
   s32 xn1 = f->xn1;
   s32 xn2 = f->xn2;
   s32 yn1 = f->yn1;
   s32 yn2 = f->yn2;
   u32 i;
   for (i = 0; i < count; i++)
   {
      const s32 xn0 = samples[i];
      s64 tmp = (s64)f->b0 * xn0 + (s64)f->b1 * xn1 + (s64)f->b2 * xn2 + (s64)f->a1 * yn1 +
            (s64)f->a2 * yn2;
      tmp *= 4;
      /* CLRL */
      tmp += (tmp & 0x10000) ? 0x8000 : 0x7FFF;
      xn2        = xn1;
      yn2        = yn1;
      xn1        = xn0;
      yn1        = ax_saturate_likely(tmp >> 16);
      samples[i] = (s16)yn1;
   }
   f->xn1 = (s16)xn1;
   f->xn2 = (s16)xn2;
   f->yn1 = (s16)yn1;
   f->yn2 = (s16)yn2;
}

/* The voice's part for the Wii Remotes' speakers, from what it has for the rest */
static void ax_process_voice_wm(ax_pb_wii_t *pb, s16 *samples, u32 count,
      s32 (*wm_buffers)[AX_WM_SAMPLES], u32 ms, const s16 *coeffs, bool new_filter)
{
   /* a millisecond has 6 samples */
   const u32 wm_count = count / AX_SAMPLES_PER_MS * 6;
   s16 wm_samples[AX_WM_SAMPLES];
   u32 i;

   if (new_filter && pb->remote_iir.on != 0)
   {
      /* Only one filter at most for Wiimotes. */
      if (pb->remote_iir.on == 2)
         ax_biquad_filter(samples, count, &pb->remote_iir.biquad);
      else
         ax_low_pass_filter(samples, count, &pb->remote_iir.lpf);
   }

   /* We use ratio 0x55555 == (5 * 65536 + 21845) / 65536 == 5.3333 which
    * is the nearest we can get to 96/18 */
   pb->remote_src.cur_addr_frac = (u16)ax_resample(NULL, NULL, samples, wm_samples, wm_count,
         pb->remote_src.last_samples, pb->remote_src.cur_addr_frac, 0x55555, SRCTYPE_POLYPHASE,
         coeffs);

   for (i = 0; i < AX_WM_BUFFERS; i++)
   {
      const u32 control = pb->remote_mixer_control >> (2 * i);
      /* the last samples of the main ones come first, then those of the aux ones */
      if (control & 3)
         ax_mix_add(wm_buffers[i] + ms * 6, wm_samples, wm_count, &pb->remote_mixer.main0 + i,
               &pb->remote_dpop.main0 + i / 2 + (i & 1) * 4, (control & 2) != 0);
   }
}
#endif

/* Process @count samples of a voice, from millisecond @ms of the frame on, and mix them to the
 * buffers, which are @stride samples each, and the Wii's AUXC ones apart. */
static void ax_process_voice(ax_ucode_t *ax, AX_PB *pb, s32 *const *buffers, u32 ms, u32 count,
      u32 mix, const s16 *coeffs)
{
   s16 samples[AX_MAX_SAMPLES];
   u32 i;

   if (pb->running != 1)
      return;

   /* Read input samples, performing sample rate conversion if needed. */
   ax_get_input_samples(&ax->accelerator, pb, samples, count, coeffs);

   ax_apply_envelope(samples, count, &pb->vol_env);

   /* Optionally, execute a low-pass and/or biquad filter. */
   if (pb->lpf.on != 0)
      ax_low_pass_filter(samples, count, &pb->lpf);
#ifdef AX_WII
   if (((ax_wii_ucode_t*)ax)->new_filter && pb->biquad.on != 0)
      ax_biquad_filter(samples, count, &pb->biquad);
#endif

   /* TODO: Handle DPL2 on AUXB. */
   for (i = 0; i < AX_BUFFERS; i++)
   {
      if (mix & AX_MIX(i))
         ax_mix_add(buffers[i] + ms * AX_SAMPLES_PER_MS, samples, count,
               (ax_volume_t*)((u8*)pb + s_mixer_places[i].volume),
               (s16*)((u8*)pb + s_mixer_places[i].dpop), (mix & AX_MIX_RAMP(i)) != 0);
   }

   /* TODO: phase shift left or right channel to simulate 3D sound (initial_time_delay.on) */

#ifdef AX_WII
   if (pb->remote)
      ax_process_voice_wm(pb, samples, count, ((ax_wii_ucode_t*)ax)->wm_samples, ms, coeffs,
            ((ax_wii_ucode_t*)ax)->new_filter);
#endif
}
