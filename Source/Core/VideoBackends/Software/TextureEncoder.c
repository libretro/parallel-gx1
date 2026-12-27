/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/TextureEncoder.h"

#include <math.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "Common/Inline.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/LookUpTables.h"
#include "VideoCommon/TextureConversionShader.h"

/* What a copy is made from. Of the depth, red is the upper byte and blue the lower one. */
enum source_kind
{
   SOURCE_RGBA6,
   SOURCE_RGB8,
   SOURCE_Z24
};

struct texel
{
   u32 r;
   u32 g;
   u32 b;
   u32 a;
};

struct encoder
{
   u8 *dst;
   u32 stride;
   u32 blocks_per_row;
   u32 num_rows;
   const u8 *src;
   bool intensity;
   /* whether the copy filter or the gamma change anything, and what they take: the EFB's first
    * pixel, the rows it may read, the weights of the row above, the own one and the one below, and
    * what the gamma makes of a value */
   bool filtered;
   const u8 *efb;
   int top;
   int bottom;
   u32 weights[3];
   u8 gamma[256];
};

/* The texel at src; scaled down it is the box of it, the one after and the two at below */
static DOLPHIN_FORCE_INLINE struct texel read_texel(
      const u8 *src, const u8 *below, enum source_kind kind, bool half)
{
   struct texel texel;
   u32 pixel[4];
   int i;

   if (kind != SOURCE_RGBA6)
   {
      texel.a = 0xff;
      if (!half)
      {
         texel.r = src[2];
         texel.g = src[1];
         texel.b = src[0];
         return texel;
      }
      texel.r = (src[2] + src[5] + below[2] + below[5]) >> 2;
      texel.g = (src[1] + src[4] + below[1] + below[4]) >> 2;
      texel.b = (src[0] + src[3] + below[0] + below[3]) >> 2;
      return texel;
   }

   memcpy(&pixel[0], src, sizeof(u32));
   if (!half)
   {
      texel.r = Convert6To8((pixel[0] >> 18) & 0x3f);
      texel.g = Convert6To8((pixel[0] >> 12) & 0x3f);
      texel.b = Convert6To8((pixel[0] >> 6) & 0x3f);
      texel.a = Convert6To8(pixel[0] & 0x3f);
      return texel;
   }
   memcpy(&pixel[1], src + SW_EFB_PIXEL, sizeof(u32));
   memcpy(&pixel[2], below, sizeof(u32));
   memcpy(&pixel[3], below + SW_EFB_PIXEL, sizeof(u32));
   memset(&texel, 0, sizeof(texel));
   for (i = 0; i < 4; i++)
   {
      texel.r += (pixel[i] >> 18) & 0x3f;
      texel.g += (pixel[i] >> 12) & 0x3f;
      texel.b += (pixel[i] >> 6) & 0x3f;
      texel.a += pixel[i] & 0x3f;
   }
   /* the sum of four is of eight bits, but for the lowest two of a full one */
   texel.r += texel.r >> 6;
   texel.g += texel.g >> 6;
   texel.b += texel.b >> 6;
   texel.a += texel.a >> 6;
   return texel;
}

static INLINE u32 weigh(const struct encoder *encoder, u32 above, u32 own, u32 below)
{
   const u32 sum = above * encoder->weights[0] + own * encoder->weights[1]
         + below * encoder->weights[2];
   /* 9 bits of it are left, and then it is clamped */
   return encoder->gamma[MIN(sum >> 6 & 0x1ff, 255u)];
}

/* The texel at src through the copy filter, of colors and depths alike, and the gamma: not its
 * alpha */
static struct texel filter_texel(const struct encoder *encoder, const u8 *src, struct texel own,
      enum source_kind kind, bool half)
{
   const int offset = (int)(src - encoder->efb);
   const int row = offset / SW_EFB_STRIDE;
   const u8 *const column = encoder->efb + offset % SW_EFB_STRIDE;
   struct texel texels[2];
   int i;

   for (i = 0; i < 2; i++)
   {
      const int y = row + (i ? 1 : -1);
      const int first = MIN(MAX(y, encoder->top), encoder->bottom);
      const int second = MIN(MAX(y + 1, encoder->top), encoder->bottom);
      texels[i] = read_texel(
            column + first * SW_EFB_STRIDE, column + second * SW_EFB_STRIDE, kind, half);
   }
   own.r = weigh(encoder, texels[0].r, own.r, texels[1].r);
   own.g = weigh(encoder, texels[0].g, own.g, texels[1].g);
   own.b = weigh(encoder, texels[0].b, own.b, texels[1].b);
   return own;
}

static INLINE void store_be16(u8 *dst, u32 value)
{
   dst[0] = (u8)(value >> 8);
   dst[1] = (u8)value;
}

/* A texel, the index'th of its block, where a format has it */
static DOLPHIN_FORCE_INLINE void write_texel(
      u8 *block, u32 index, EFBCopyFormat format, struct texel texel)
{
   u8 *const pair = &block[index * 2];
   switch (format)
   {
      case EFB_COPY_FORMAT_R4:
         if (index & 1)
            block[index >> 1] |= (u8)(texel.r >> 4);
         else
            block[index >> 1] = (u8)(texel.r & 0xf0);
         break;
      case EFB_COPY_FORMAT_RA4:
         block[index] = (u8)((texel.a & 0xf0) | texel.r >> 4);
         break;
      case EFB_COPY_FORMAT_RA8:
         pair[0] = (u8)texel.a;
         pair[1] = (u8)texel.r;
         break;
      case EFB_COPY_FORMAT_RGB565:
         store_be16(pair, (texel.r >> 3) << 11 | (texel.g >> 2) << 5 | texel.b >> 3);
         break;
      case EFB_COPY_FORMAT_RGB5A3:
         if (texel.a >= 224)
            store_be16(pair, 0x8000 | (texel.r >> 3) << 10 | (texel.g >> 3) << 5 | texel.b >> 3);
         else
            store_be16(pair,
                  (texel.a >> 5) << 12 | (texel.r >> 4) << 8 | (texel.g >> 4) << 4 | texel.b >> 4);
         break;
      case EFB_COPY_FORMAT_RGBA8:
         pair[0] = (u8)texel.a;
         pair[1] = (u8)texel.r;
         pair[32] = (u8)texel.g;
         pair[33] = (u8)texel.b;
         break;
      case EFB_COPY_FORMAT_A8:
         block[index] = (u8)texel.a;
         break;
      case EFB_COPY_FORMAT_G8:
         block[index] = (u8)texel.g;
         break;
      case EFB_COPY_FORMAT_B8:
         block[index] = (u8)texel.b;
         break;
      /* FIXME: are these two the wrong way around? */
      case EFB_COPY_FORMAT_RG8:
         pair[0] = (u8)texel.g;
         pair[1] = (u8)texel.r;
         break;
      case EFB_COPY_FORMAT_GB8:
         pair[0] = (u8)texel.b;
         pair[1] = (u8)texel.g;
         break;
      default:
         /* EFB_COPY_FORMAT_R8 */
         block[index] = (u8)texel.r;
         break;
   }
}

/* kind, half and format are constants in each caller, for a loop of its own */
static DOLPHIN_FORCE_INLINE void encode_format(
      const struct encoder *encoder, enum source_kind kind, bool half, EFBCopyFormat format)
{
   const bool is_r4 = format == EFB_COPY_FORMAT_R4;
   const bool is_wide = format == EFB_COPY_FORMAT_RA8 || format == EFB_COPY_FORMAT_RGB565
         || format == EFB_COPY_FORMAT_RGB5A3 || format == EFB_COPY_FORMAT_RGBA8
         || format == EFB_COPY_FORMAT_RG8 || format == EFB_COPY_FORMAT_GB8;
   const u32 block_width = is_wide ? 4 : 8;
   const u32 block_height = is_r4 ? 8 : 4;
   const u32 block_size = format == EFB_COPY_FORMAT_RGBA8 ? 64 : 32;
   const u32 pixel = SW_EFB_PIXEL << half;
   const u32 row = SW_EFB_STRIDE << half;
   const bool intensity = encoder->intensity
         && (is_r4 || format == EFB_COPY_FORMAT_R8 || format == EFB_COPY_FORMAT_RA4
               || format == EFB_COPY_FORMAT_RA8);
   u32 row_index, i, s, t;

   for (row_index = 0; row_index < encoder->num_rows; row_index++)
   {
      u8 *block = encoder->dst + row_index * encoder->stride;
      const u8 *src = encoder->src + row_index * block_height * row;
      for (i = 0; i < encoder->blocks_per_row; i++)
      {
         for (t = 0; t < block_height; t++)
         {
            for (s = 0; s < block_width; s++)
            {
               const u8 *const at = src + t * row + s * pixel;
               struct texel texel = read_texel(at, at + SW_EFB_STRIDE, kind, half);
               if (encoder->filtered)
                  texel = filter_texel(encoder, at, texel, kind, half);
               if (intensity)
                  texel.r = (4096 + 128 + 66 * texel.r + 129 * texel.g + 25 * texel.b) >> 8;
               write_texel(block, t * block_width + s, format, texel);
            }
         }
         block += block_size;
         src += block_width * pixel;
      }
   }
}

static DOLPHIN_FORCE_INLINE void encode_source(
      const struct encoder *encoder, enum source_kind kind, bool half, EFBCopyFormat format)
{
   switch (format)
   {
      case EFB_COPY_FORMAT_R4:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_R4);
         return;
      case EFB_COPY_FORMAT_R8_0X1:
      case EFB_COPY_FORMAT_R8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_R8);
         return;
      case EFB_COPY_FORMAT_RGBA8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RGBA8);
         return;
      case EFB_COPY_FORMAT_G8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_G8);
         return;
      case EFB_COPY_FORMAT_B8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_B8);
         return;
      case EFB_COPY_FORMAT_RG8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RG8);
         return;
      case EFB_COPY_FORMAT_GB8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_GB8);
         return;
      case EFB_COPY_FORMAT_RA4:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RA4);
         return;
      case EFB_COPY_FORMAT_RA8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RA8);
         return;
      case EFB_COPY_FORMAT_RGB565:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RGB565);
         return;
      case EFB_COPY_FORMAT_RGB5A3:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_RGB5A3);
         return;
      case EFB_COPY_FORMAT_A8:
         encode_format(encoder, kind, half, EFB_COPY_FORMAT_A8);
         return;
      default:
         break;
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Unknown texture copy format: %u\n", (unsigned)format);
}

void sw_texture_encoder_encode(struct gfx_staging_texture *dst,
      const struct efb_copy_params *params, u32 bytes_per_row, u32 num_rows, u32 memory_stride,
      const struct gfx_rect *src_rect, bool scale_by_half, float y_scale, float gamma)
{
   const EFBCopyFormat format = params->copy_format;
   struct encoder encoder;
   int i;

   /* It is as the memory is, which is less than the texture's own rows are apart */
   dst->map_stride = memory_stride;
   encoder.dst = (u8 *)dst->map_pointer;
   if (format == EFB_COPY_FORMAT_XFB)
   {
      sw_efb_encode_xfb(encoder.dst, memory_stride, num_rows, src_rect, y_scale, gamma);
      return;
   }

   encoder.stride = memory_stride;
   encoder.blocks_per_row = bytes_per_row / (format == EFB_COPY_FORMAT_RGBA8 ? 64 : 32);
   encoder.num_rows = num_rows;
   encoder.src = sw_efb_pixels(src_rect->left, src_rect->top, params->depth);
   encoder.intensity = params->yuv && params->efb_format != PIXEL_FORMAT_Z24;

   sw_efb_filter_rows(encoder.weights);
   encoder.filtered = encoder.weights[0] || encoder.weights[1] != 64 || encoder.weights[2]
         || params->apply_gamma;
   if (encoder.filtered)
   {
      encoder.efb = sw_efb_pixels(0, 0, params->depth);
      encoder.top = bpmem.triggerEFBCopy.clamp_top ? src_rect->top : 0;
      encoder.bottom = (bpmem.triggerEFBCopy.clamp_bottom ? src_rect->bottom : (int)EFB_HEIGHT) - 1;
      for (i = 0; i < 256; i++)
         encoder.gamma[i] = (u8)(powf(i / 255.0f, 1.0f / gamma) * 255.0f + 0.5f);
   }
   switch (params->efb_format)
   {
      case PIXEL_FORMAT_RGBA6_Z24:
         if (scale_by_half)
            encode_source(&encoder, SOURCE_RGBA6, true, format);
         else
            encode_source(&encoder, SOURCE_RGBA6, false, format);
         break;
      case PIXEL_FORMAT_RGB8_Z24:
      case PIXEL_FORMAT_RGB565_Z16:
         if (scale_by_half)
            encode_source(&encoder, SOURCE_RGB8, true, format);
         else
            encode_source(&encoder, SOURCE_RGB8, false, format);
         break;
      case PIXEL_FORMAT_Z24:
         encode_source(&encoder, SOURCE_Z24, scale_by_half, format);
         break;
      default:
         break;
   }
}
