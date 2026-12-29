/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef METAL_MTL_TEXTURE_H
#define METAL_MTL_TEXTURE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

#include "VideoBackends/Metal/MTLContext.h"
#include "VideoCommon/GfxBackend.h"

struct mtl_texture
{
   struct gfx_texture base;
   mtl_texture_t      texture;
   /* its first layer and level as a 2D texture, made when it is first asked for */
   mtl_texture_t      picture;
   /* the last command buffer that has it, by its number: what fills it goes ahead of the draws
    * only in a later one */
   int64_t            used;
};

struct mtl_framebuffer
{
   struct gfx_framebuffer base;
   /* a pass that draws to it, reused by each */
   mtl_desc_t             pass;
   MTLLoadAction          load_action;
   bool                   has_stencil;
};

/* The one there is, NULL for NULL */
static INLINE mtl_texture_t mtl_texture_of(const struct gfx_texture *texture)
{
   return texture ? ((const struct mtl_texture*)texture)->texture : NULL;
}

/* The texture as the frontend draws a picture from it; NULL for one that it can not */
mtl_texture_t mtl_texture_picture(struct mtl_texture *texture);

/* What the next pass begins with */
void mtl_framebuffer_set_load_action(struct mtl_framebuffer *framebuffer, MTLLoadAction action);

/* Names those that have none from 0 again */
void mtl_texture_reset_names(void);

/* create_texture, create_staging_texture, create_framebuffer, texture_*, staging_* and
 * framebuffer_delete */
void mtl_texture_fill_ops(struct gfx_backend_ops *ops);

#endif
