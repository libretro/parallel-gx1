/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Adapted from in_cube by hcs & destop */

#include "Core/HW/StreamADPCM.h"

static int16_t stream_adpcm_decode_sample(int32_t bits, int32_t q, int32_t *hist1,
      int32_t *hist2)
{
   int32_t hist = 0;
   int32_t cur;

   switch (q >> 4)
   {
      case 0:
         hist = 0;
         break;
      case 1:
         hist = *hist1 * 0x3c;
         break;
      case 2:
         hist = (*hist1 * 0x73) - (*hist2 * 0x34);
         break;
      case 3:
         hist = (*hist1 * 0x62) - (*hist2 * 0x37);
         break;
   }
   hist = (hist + 0x20) >> 6;
   if (hist < -0x200000)
      hist = -0x200000;
   else if (hist > 0x1fffff)
      hist = 0x1fffff;

   cur = (((int16_t)(bits << 12) >> (q & 0xf)) << 6) + hist;

   *hist2 = *hist1;
   *hist1 = cur;

   cur >>= 6;
   if (cur < -0x8000)
      cur = -0x8000;
   else if (cur > 0x7fff)
      cur = 0x7fff;

   return (int16_t)cur;
}

void stream_adpcm_reset_filter(stream_adpcm_t *dec)
{
   dec->histl1 = 0;
   dec->histl2 = 0;
   dec->histr1 = 0;
   dec->histr2 = 0;
}

void stream_adpcm_decode_block(stream_adpcm_t *dec, int16_t *pcm, const uint8_t *adpcm)
{
   int i;
   const uint8_t *samples =
         adpcm + (STREAM_ADPCM_ONE_BLOCK_SIZE - STREAM_ADPCM_SAMPLES_PER_BLOCK);
   for (i = 0; i < STREAM_ADPCM_SAMPLES_PER_BLOCK; i++)
   {
      pcm[i * 2] = stream_adpcm_decode_sample(samples[i] & 0xf, adpcm[0],
            &dec->histl1, &dec->histl2);
      pcm[i * 2 + 1] = stream_adpcm_decode_sample(samples[i] >> 4, adpcm[1],
            &dec->histr1, &dec->histr2);
   }
}
