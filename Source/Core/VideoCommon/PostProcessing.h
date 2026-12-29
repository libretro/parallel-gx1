/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_POST_PROCESSING_H
#define VIDEOCOMMON_POST_PROCESSING_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GfxRect.h"

RETRO_BEGIN_DECLS

struct gfx_texture;

/* The final pass from the XFB to the output: a plain copy, or, when the output is resampled, color
 * corrected or HDR, the built-in correction shader */

/* For an output of a format, enum gfx_texture_format */
bool post_processing_init(u32 format);
/* Safe without having been started */
void post_processing_free(void);
/* The pipelines are made again */
void post_processing_recompile(void);

/* src of a layer of src_tex into dst of what is bound; window is where the whole picture goes */
void post_processing_blit(const struct gfx_rect *dst, const struct gfx_rect *src,
      const struct gfx_texture *src_tex, int src_layer, const struct gfx_rect *window);
/* As that, turned: warp takes a place in dst (x and y from -1 to 1, y up, and 1) to where it is
 * drawn, over the third; what is past src's edges is drawn as they are */
void post_processing_blit_warped(const struct gfx_rect *dst, const struct gfx_rect *src,
      const struct gfx_texture *src_tex, int src_layer, const struct gfx_rect *window,
      const float warp[3][4]);
/* src, point sampled, into dst's color; its alpha is left */
void post_processing_blit_screen(const struct gfx_rect *dst, const struct gfx_rect *src,
      const struct gfx_texture *src_tex);

RETRO_END_DECLS

#endif
