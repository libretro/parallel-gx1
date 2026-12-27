/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/PixelShaderManager.h"

#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h"

/* size bytes of the constants, at to, have other values */
static void psm_changed(pixel_shader_manager_t *psm, const void *to, size_t size)
{
   if (!psm->dirty && gfx_pixel_constants_uploaded(
             (size_t)((const u8 *)to - (const u8 *)&psm->constants), size))
      psm->dirty = true;
}

/* Those are to be what is at from */
static void psm_put(pixel_shader_manager_t *psm, void *to, const void *from, size_t size)
{
   if (!memcmp(to, from, size))
      return;
   memcpy(to, from, size);
   psm_changed(psm, to, size);
}

/* A constant alone, and four */
static void psm_update(pixel_shader_manager_t *psm, void *constant, u32 value)
{
   u32 *const to = (u32 *)constant;
   if (*to == value)
      return;
   *to = value;
   psm_changed(psm, to, sizeof(*to));
}

static void psm_update4(pixel_shader_manager_t *psm, void *constant, s32 x, s32 y, s32 z, s32 w)
{
   int4 values;
   values[0] = x;
   values[1] = y;
   values[2] = z;
   values[3] = w;
   psm_put(psm, constant, values, sizeof(values));
}

void psm_init(pixel_shader_manager_t *psm)
{
   static const u8 fractions[8] = {255, 223, 191, 159, 128, 96, 64, 32};
   int i, component;

   memset(&psm->constants, 0, sizeof(psm->constants));

   /* the constants that are not 0 when bpmem is */
   psm->fog_range_adjusted_changed = true;
   psm->viewport_changed = false;

   for (i = 0; i < 3; i++)
      psm_set_ind_matrix_changed(psm, i);
   psm_set_ztexture_type_changed(psm);
   for (i = 0; i < 8; i++)
      psm_set_tex_coord_changed(psm, (u8)i);

   /* fixed Konstants: 1, 7/8 and so on to 1/8. Those after are invalid and read as zero on
    * hardware, as the alphas of the colors do for the .rgb ones: without that, we could just use
    * one of the first 3 columns instead of wasting an entire 4th column just for alpha. */
   for (i = 0; i < 8; i++)
   {
      for (component = 0; component < 4; component++)
         psm->constants.konst[i][component] = fractions[i];
   }

   psm_redo(psm);
}

void psm_redo(pixel_shader_manager_t *psm)
{
   psm->fog_range_adjusted_changed = true;
   psm->indirect_dirty = true;

   psm_set_efb_scale_changed(psm, fbm_scale_xf(1), fbm_scale_yf(1));
   psm_set_fog_param_changed(psm);
   psm_set_alpha_test_changed(psm);

   psm->dirty = true;
}

void psm_set_constants(pixel_shader_manager_t *psm)
{
   /* XF's, not tracked as it is written: compared as the draws go */
   psm_update(psm, &psm->constants.xfmem_numTexGen, xfmem.numTexGen.numTexGens);
   if (psm->fog_range_adjusted_changed)
   {
      float adjust[2] = {0.0f, 1.0f};
      /* set by two components, so keep changed flag here
       * TODO: try to split both registers and move this logic to the shader */
      if (bpmem.fogRange.Base.Enabled == 1)
      {
         /* bpmem.fogRange.Base.Center : center of the viewport in x axis. observation:
          * bpmem.fogRange.Base.Center = realcenter + 342; */
         const float scale = 4.0f;
         int center = ((u32)bpmem.fogRange.Base.Center) - 342;
         float ScreenSpaceCenter;
         float4 range[3];
         size_t i, vec_index = 0;
         /* normalize center to make calculations easy */
         ScreenSpaceCenter = center / (2.0f * xfmem.viewport.wd);
         ScreenSpaceCenter = (ScreenSpaceCenter * 2.0f) - 1.0f;
         /* bpmem.fogRange.K seems to be  a table of precalculated coefficients for the adjust
          * factor observations: bpmem.fogRange.K[0].LO appears to be the lowest value and
          * bpmem.fogRange.K[4].HI the largest
          * they always seems to be larger than 256 so my theory is :
          * they are the coefficients from the center to the border of the screen
          * so to simplify I use the hi coefficient as K in the shader taking 256 as the scale
          * TODO: Shouldn't this be EFBToScaledXf? */
         adjust[0] = ScreenSpaceCenter;
         adjust[1] = (float)fbm_scale((int)(2.0f * xfmem.viewport.wd));

         memcpy(range, psm->constants.fogrange, sizeof(range));
         for (i = 0; i < sizeof(bpmem.fogRange.K) / sizeof(bpmem.fogRange.K[0]); i++)
         {
            range[vec_index / 4][vec_index % 4] = fog_range_k(bpmem.fogRange.K[i], 0) * scale;
            vec_index++;
            range[vec_index / 4][vec_index % 4] = fog_range_k(bpmem.fogRange.K[i], 1) * scale;
            vec_index++;
         }
         psm_put(psm, psm->constants.fogrange, range, sizeof(range));
      }
      psm_put(psm, &psm->constants.fogf[2], adjust, sizeof(adjust));

      psm->fog_range_adjusted_changed = false;
   }

   if (psm->viewport_changed)
   {
      psm_update(psm, &psm->constants.zbias[1][0], (u32)(s32)xfmem.viewport.farZ);
      psm_update(psm, &psm->constants.zbias[1][1], (u32)(s32)xfmem.viewport.zRange);
      psm->viewport_changed = false;
   }

   if (psm->indirect_dirty)
   {
      uint4 pack[16];
      u32 not_surfaces = 0;
      u32 i;
      memcpy(pack, psm->constants.pack1, sizeof(pack));
      for (i = 0; i < 4; i++)
         pack[i][3] = 0;

      for (i = 0; i < (bpmem.genMode.numtevstages + 1u); ++i)
      {
         const u32 stage = bpmem.tevind[i].bt;

         /* Note: a tevind of zero just happens to be a passthrough, so no need
          * to set an extra bit.  Furthermore, wrap and add to previous apply even if there is no
          * indirect stage. */
         pack[i][2] = bpmem.tevind[i].hex;

         if (tev_indirect_is_active(bpmem.tevind[i]) && bpmem.tevind[i].bias != IND_TEX_BIAS_STU)
            not_surfaces |= 1u << stage;

         /* We use an extra bit (1 << 16) to provide a fast way of testing if this feature is in
          * use. Note also that this is indexed by indirect stage, not by TEV stage. */
         if (tev_indirect_is_active(bpmem.tevind[i]) && stage < bpmem.genMode.numindstages)
            pack[stage][3] = iref_texcoord(bpmem.tevindref, stage)
                  | iref_texmap(bpmem.tevindref, stage) << 8 | 1 << 16;
      }

      /* another (1 << 17) where all of a stage's offsets are a surface's, as in pb_fragment_body */
      for (i = 0; i < 4; i++)
         if (pack[i][3] && !(not_surfaces & (1u << i)))
            pack[i][3] |= 1 << 17;

      psm_put(psm, psm->constants.pack1, pack, sizeof(pack));
      psm->indirect_dirty = false;
   }

   if (psm->dest_alpha_dirty)
   {
      /* Destination alpha is only enabled if alpha writes are enabled. Force entire uniform to zero
       * when disabled. */
      u32 dstalpha = bpmem.blendmode.alpha_update && bpmem.dstalpha.enable
                  && bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24 ?
            bpmem.dstalpha.hex :
            0;

      psm_update(psm, &psm->constants.dstalpha, dstalpha);
   }
}

void psm_set_tev_color(pixel_shader_manager_t *psm, int index, int component, s32 value)
{
   psm_update(psm, &psm->constants.colors[index][component], (u32)value);
}

void psm_set_tev_konst_color(pixel_shader_manager_t *psm, int index, int component, s32 value)
{
   if (psm->constants.kcolors[index][component] == value)
      return;
   psm_update(psm, &psm->constants.kcolors[index][component], (u32)value);

   /* Konst for ubershaders. We build the whole array on cpu so the gpu can do a single indirect
    * access. */
   if (component != 3) /* Alpha doesn't included in the .rgb konsts */
      psm_update(psm, &psm->constants.konst[index + 12][component], (u32)value);

   /* .rrrr .gggg .bbbb .aaaa konsts */
   psm_update4(psm, psm->constants.konst[index + 16 + component * 4], value, value, value, value);
}

void psm_set_tev_order(pixel_shader_manager_t *psm, int index, u32 order)
{
   psm_update(psm, &psm->constants.pack2[index][0], order);
}

void psm_set_tev_ksel(pixel_shader_manager_t *psm, int index, u32 ksel)
{
   psm_update(psm, &psm->constants.pack2[index][1], ksel);
}

void psm_set_tev_combiner(pixel_shader_manager_t *psm, int index, int alpha, u32 combiner)
{
   psm_update(psm, &psm->constants.pack1[index][alpha], combiner);
}

void psm_set_alpha(pixel_shader_manager_t *psm)
{
   psm_update4(psm, psm->constants.alpha, bpmem.alpha_test.ref0, bpmem.alpha_test.ref1,
         psm->constants.alpha[2], (s32)bpmem.dstalpha.alpha);
}

void psm_set_alpha_test_changed(pixel_shader_manager_t *psm)
{
   /* Force alphaTest Uniform to zero if it will always pass.
    * (set an extra bit to distinguish from "never && never")
    * TODO: we could optimize this further and check the actual constants,
    * i.e. "a <= 0" and "a >= 255" will always pass.
    * One that always fails discards nothing where the depth is tested first: it is written still,
    * and the blending state writes no color. What is left then is to keep the pixels out of the
    * bounding box, for which there is a bit too. */
   const AlphaTestResult result = alpha_test_result(bpmem.alpha_test);
   const u32 alpha_test = result == ALPHA_TEST_UNDETERMINED
               || (result == ALPHA_TEST_FAIL && bp_emulated_z(&bpmem) == EMULATED_Z_LATE) ?
         bpmem.alpha_test.hex | ALPHA_TEST_TESTED :
         (result == ALPHA_TEST_FAIL ? ALPHA_TEST_FAILED : 0);
   psm_update(psm, &psm->constants.alphaTest, alpha_test);
}

void psm_set_tex_dims(pixel_shader_manager_t *psm, int texmapid, u32 width, u32 height)
{
   /* TODO: move this check out to callee. There we could just call this function on texture changes
    * or better, use textureSize() in glsl */
   psm_update(psm, &psm->constants.texdims[texmapid][0], width);
   psm_update(psm, &psm->constants.texdims[texmapid][1], height);
}

void psm_set_sampler_state(pixel_shader_manager_t *psm, int texmapid, u32 tm0, u32 tm1)
{
   psm_update(psm, &psm->constants.pack2[texmapid][2], tm0);
   psm_update(psm, &psm->constants.pack2[texmapid][3], tm1);
}

void psm_set_ztexture_bias(pixel_shader_manager_t *psm)
{
   psm_update(psm, &psm->constants.zbias[1][3], bpmem.ztex1.bias);
}

void psm_set_viewport_changed(pixel_shader_manager_t *psm)
{
   psm->viewport_changed = true;
   psm->fog_range_adjusted_changed =
         true; /* TODO: Shouldn't be necessary with an accurate fog range adjust implementation */
}

void psm_set_efb_scale_changed(pixel_shader_manager_t *psm, float scalex, float scaley)
{
   float scale[2];
   scale[0] = 1.0f / scalex;
   scale[1] = 1.0f / scaley;
   psm_put(psm, psm->constants.efbscale, scale, sizeof(scale));
}

void psm_set_zslope(pixel_shader_manager_t *psm, float dfdx, float dfdy, float f0)
{
   float slope[3];
   slope[0] = dfdx;
   slope[1] = dfdy;
   slope[2] = f0;
   psm_put(psm, psm->constants.zslope, slope, sizeof(slope));
}

void psm_set_ind_tex_scale_changed(pixel_shader_manager_t *psm, bool high)
{
   psm_update4(psm, psm->constants.indtexscale[high], bpmem.texscale[high].ss0,
         bpmem.texscale[high].ts0, bpmem.texscale[high].ss1, bpmem.texscale[high].ts1);
}

void psm_set_ind_matrix_changed(pixel_shader_manager_t *psm, int matrixidx)
{
   const u8 scale = ind_mtx_scale(&bpmem.indmtx[matrixidx]);

   /* xyz - static matrix
    * w - dynamic matrix scale / 128 */
   psm_update4(psm, psm->constants.indtexmtx[2 * matrixidx], bpmem.indmtx[matrixidx].col0.ma,
         bpmem.indmtx[matrixidx].col1.mc, bpmem.indmtx[matrixidx].col2.me, 17 - scale);
   psm_update4(psm, psm->constants.indtexmtx[2 * matrixidx + 1], bpmem.indmtx[matrixidx].col0.mb,
         bpmem.indmtx[matrixidx].col1.md, bpmem.indmtx[matrixidx].col2.mf, 17 - scale);
}

void psm_set_ztexture_type_changed(pixel_shader_manager_t *psm)
{
   switch (bpmem.ztex2.type)
   {
      case ZTEX_FORMAT_U8:
         psm_update4(psm, psm->constants.zbias[0], 0, 0, 0, 1);
         break;
      case ZTEX_FORMAT_U16:
         psm_update4(psm, psm->constants.zbias[0], 1, 0, 0, 256);
         break;
      case ZTEX_FORMAT_U24:
         psm_update4(psm, psm->constants.zbias[0], 65536, 256, 1, 0);
         break;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Invalid ztex format %u", (unsigned)bpmem.ztex2.type);
         break;
   }
}

void psm_set_ztexture_op_changed(pixel_shader_manager_t *psm)
{
   psm_update(psm, &psm->constants.ztex_op, bpmem.ztex2.op);
}

void psm_set_tex_coord_changed(pixel_shader_manager_t *psm, u8 texmapid)
{
   const TCoordInfo *const tc = &bpmem.texcoords[texmapid];
   psm_update(psm, &psm->constants.texdims[texmapid][2], tc->s.scale_minus_1 + 1u);
   psm_update(psm, &psm->constants.texdims[texmapid][3], tc->t.scale_minus_1 + 1u);
}

void psm_set_fog_color_changed(pixel_shader_manager_t *psm)
{
   psm_update4(psm, psm->constants.fogcolor, bpmem.fog.color.r, bpmem.fog.color.g,
         bpmem.fog.color.b, psm->constants.fogcolor[3]);
}

void psm_set_fog_param_changed(pixel_shader_manager_t *psm)
{
   float params[2];
   params[0] = fog_params_a(&bpmem.fog);
   params[1] = fog_params_c(&bpmem.fog);
   psm_put(psm, psm->constants.fogf, params, sizeof(params));
   psm_update(psm, &psm->constants.fogi[1], bpmem.fog.b_magnitude);
   psm_update(psm, &psm->constants.fogi[3], bpmem.fog.b_shift);
   psm_update(psm, &psm->constants.fogParam3, bpmem.fog.c_proj_fsel.hex);
}

void psm_set_fog_range_adjust_changed(pixel_shader_manager_t *psm)
{
   psm->fog_range_adjusted_changed = true;

   psm_update(psm, &psm->constants.fogRangeBase, bpmem.fogRange.Base.hex);
}

void psm_set_gen_mode_changed(pixel_shader_manager_t *psm)
{
   psm_update(psm, &psm->constants.genmode, bpmem.genMode.hex);
   psm->indirect_dirty = true;
}

void psm_set_zmode_control(pixel_shader_manager_t *psm)
{
   u32 late_ztest = bp_emulated_z(&bpmem) == EMULATED_Z_LATE;
   u32 rgba6_format = (bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24
                            && !g_ActiveConfig.bForceTrueColor) ?
         1 :
         0;
   u32 dither = rgba6_format && bpmem.blendmode.dither;
   psm_update(psm, &psm->constants.late_ztest, late_ztest);
   psm_update(psm, &psm->constants.rgba6_format, rgba6_format);
   psm_update(psm, &psm->constants.dither, dither);
   psm_set_alpha_test_changed(psm);
   psm->dest_alpha_dirty = true;
}

void psm_set_blending_state(pixel_shader_manager_t *psm, BlendingState state)
{
   PixelShaderConstants *c = &psm->constants;
   psm_update(psm, &c->dither, c->rgba6_format && bpmem.blendmode.dither);
   psm_update(psm, &c->blend_enable, state.blend_enable);
   psm_update(psm, &c->blend_src_factor, state.src_factor);
   psm_update(psm, &c->blend_src_factor_alpha, state.src_factor_alpha);
   psm_update(psm, &c->blend_dst_factor, state.dst_factor);
   psm_update(psm, &c->blend_dst_factor_alpha, state.dst_factor_alpha);
   psm_update(psm, &c->blend_subtract, state.subtract);
   psm_update(psm, &c->blend_subtract_alpha, state.subtract_alpha);
   psm_update(psm, &c->logic_op_enable, state.logic_op_enable);
   psm_update(psm, &c->logic_op_mode, state.logic_mode);
   psm->dest_alpha_dirty = true;
}

void psm_set_bounding_box_active(pixel_shader_manager_t *psm, bool active)
{
   const bool enable = active && g_ActiveConfig.bBBoxEnable;
   if (enable == (psm->constants.bounding_box != 0))
      return;

   /* the CPU thread turns it off, while the video thread may be uploading: always uploaded again */
   psm->constants.bounding_box = active;
   psm->dirty = true;
}

void psm_do_state(pixel_shader_manager_t *psm, pointer_wrap_t *p)
{
   pointer_wrap_do_bool(p, &psm->fog_range_adjusted_changed);
   pointer_wrap_do_bool(p, &psm->viewport_changed);
   pointer_wrap_do_bool(p, &psm->indirect_dirty);
   pointer_wrap_do_bool(p, &psm->dest_alpha_dirty);

   POINTER_WRAP_DO(p, psm->constants);

   /* from the GPU state, which is all loaded by now */
   if (pointer_wrap_is_read(p))
      psm_redo(psm);
}
