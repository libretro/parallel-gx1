/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLTexture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Metal/MTLStateTracker.h"
#include "VideoCommon/GfxFormat.h"

struct mtl_staging
{
   struct gfx_staging_texture base;
   mtl_buffer_t               buffer;
   /* the last copy to or from it is in this one, retained; NULL for none, or once waited for */
   mtl_cmdbuf_t               cmdbuf;
};

/* A load this large has a buffer of its own: the stream's never shrinks */
#define LOAD_OWN_BUFFER_BYTES (4u * 1024u * 1024u)

/* The memory a load is read from, and where that goes */
struct load
{
   struct mtl_map map;
   /* the buffer is this load's alone */
   bool           own_buffer;
   size_t         size;
   uint32_t       stride;
   uint32_t       width;
   uint32_t       height;
   uint32_t       level;
   uint32_t       layer;
};

/* The one that is lent */
static struct load s_lent;

/* for names */
static int s_num_textures;
static int s_num_stagings;

void mtl_texture_reset_names(void)
{
   s_num_textures = 0;
   s_num_stagings = 0;
}

/* ---- textures */

static MTLTextureType texture_type(const struct gfx_texture_config *config)
{
   if (config->type == GFX_TEXTYPE_CUBE_MAP)
      return MTLTextureTypeCube;
   if (config->type == GFX_TEXTYPE_2D)
      return config->samples > 1 ? MTLTextureType2DMultisample : MTLTextureType2D;
   return config->samples > 1 ? MTLTextureType2DMultisampleArray : MTLTextureType2DArray;
}

static struct gfx_texture *mtl_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   struct mtl_texture *const texture = (struct mtl_texture*)calloc(1, sizeof(*texture));
   MTLTextureUsage usage = MTLTextureUsageShaderRead;
   (void)self;
   if (!texture)
      return NULL;
   texture->base.config = *config;
   if (config->flags & GFX_TEXFLAG_RENDER_TARGET)
      usage |= MTLTextureUsageRenderTarget;
   if (config->flags & GFX_TEXFLAG_COMPUTE_IMAGE)
      usage |= MTLTextureUsageShaderWrite;

   {
      void *const pool      = objc_autoreleasePoolPush();
      const mtl_desc_t desc = msg_new(g_mtl_api.cls.MTLTextureDescriptor);
      id label;
      char text[32];
      msg_set_texture_type(desc, texture_type(config));
      msg_set_pixel_format(desc, mtl_pixel_format(config->format));
      msg_set_width(desc, config->width);
      msg_set_height(desc, config->height);
      msg_set_level_count(desc, config->levels);
      /* a cube's six faces are not counted */
      msg_set_array_length(desc, config->type == GFX_TEXTYPE_2D_ARRAY ? config->layers : 1);
      msg_set_sample_count(desc, config->samples);
      msg_set_storage_mode(desc, MTLStorageModePrivate);
      msg_set_usage(desc, usage);
      texture->texture = msg_new_texture(g_mtl.device, desc);
      msg_release(desc);
      if (name_len)
         label = msg_init_with_bytes(
               msg_alloc(g_mtl_api.cls.NSString), name, name_len, NSUTF8StringEncoding);
      else
      {
         snprintf(text, sizeof(text), "Texture %d", s_num_textures++);
         label = mtl_string_new(text);
      }
      msg_set_label(texture->texture, label);
      msg_release(label);
      objc_autoreleasePoolPop(pool);
   }
   if (texture->texture)
      return &texture->base;
   free(texture);
   return NULL;
}

static void mtl_texture_delete(struct gfx_texture *base)
{
   struct mtl_texture *const texture = (struct mtl_texture*)base;
   if (!texture)
      return;
   mtl_state_unbind_texture(texture);
   msg_release(texture->picture);
   msg_release(texture->texture);
   free(texture);
}

mtl_texture_t mtl_texture_picture(struct mtl_texture *texture)
{
   const struct gfx_texture_config *const config = &texture->base.config;
   if (config->samples > 1 || config->type == GFX_TEXTYPE_CUBE_MAP)
      return NULL;
   if (config->type == GFX_TEXTYPE_2D)
      return texture->texture;
   if (!texture->picture)
      texture->picture = msg_new_texture_view(texture->texture, msg_pixel_format(texture->texture),
            MTLTextureType2D, NSMakeRange(0, 1), NSMakeRange(0, 1));
   return texture->picture;
}

static MTLSize rect_size(const struct gfx_rect *rect)
{
   return MTLSizeMake((NSUInteger)gfx_rect_width(rect), (NSUInteger)gfx_rect_height(rect), 1);
}

static MTLOrigin rect_origin(const struct gfx_rect *rect)
{
   return MTLOriginMake((NSUInteger)rect->left, (NSUInteger)rect->top, 0);
}

static void mtl_texture_copy_rectangle(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   void *const pool = objc_autoreleasePoolPush();
   mtl_blit_t blit;
   mtl_state_end_pass();
   mtl_state_texture_used((struct mtl_texture*)src);
   mtl_state_texture_used((struct mtl_texture*)texture);
   blit = msg_blit_encoder(mtl_state_command_buffer());
   msg_set_label(blit, g_mtl_api.str.texture_copy);
   msg_copy_texture(blit, mtl_texture_of(src), src_layer, src_level, rect_origin(src_rect),
         rect_size(src_rect), mtl_texture_of(texture), dst_layer, dst_level,
         rect_origin(dst_rect));
   msg_end_encoding(blit);
   objc_autoreleasePoolPop(pool);
}

/* The rect is all of src (bSupportsPartialMultisampleResolve) */
static void mtl_texture_resolve(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   (void)rect;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_texture_used((struct mtl_texture*)src);
      mtl_state_texture_used((struct mtl_texture*)texture);
      mtl_state_resolve(mtl_texture_of(src), mtl_texture_of(texture), layer, level);
      objc_autoreleasePoolPop(pool);
   }
}

/* Makes room for a load of size bytes; false when there is none */
static bool load_begin(struct load *load, const struct gfx_texture *texture, uint32_t level,
      uint32_t width, uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   memset(load, 0, sizeof(*load));
   load->own_buffer = size > LOAD_OWN_BUFFER_BYTES;
   if (load->own_buffer)
   {
      load->map.buffer = msg_new_buffer(g_mtl.device, size,
            MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined);
      msg_set_label(load->map.buffer, g_mtl_api.str.temp_texture_upload);
      load->map.cpu = msg_contents(load->map.buffer);
   }
   else
      load->map = mtl_state_allocate_for_texture(size);
   load->size   = size;
   load->stride = gfx_format_stride(texture->config.format, row_length);
   load->width  = width;
   load->height = height;
   load->level  = level;
   load->layer  = layer;
   return load->map.cpu != NULL;
}

/* What was written there goes to the texture: ahead of the draws there are so far, which ends no
 * pass, unless one of those has it as it was */
static void load_end(struct load *load, struct gfx_texture *texture)
{
   {
      struct mtl_texture *const to = (struct mtl_texture*)texture;
      void *const pool             = objc_autoreleasePoolPush();
      const bool is_used           = mtl_state_is_texture_used(to);
      mtl_blit_t blit;
      if (is_used)
      {
         mtl_state_end_pass();
         mtl_state_texture_used(to);
         blit = msg_blit_encoder(mtl_state_command_buffer());
         msg_set_label(blit, g_mtl_api.str.texture_upload);
      }
      else
         blit = mtl_state_texture_upload_encoder();
      msg_copy_buffer_to_texture(blit, load->map.buffer, load->map.offset, load->stride,
            load->size, MTLSizeMake(load->width, load->height, 1), to->texture, load->layer,
            load->level, MTLOriginMake(0, 0, 0));
      if (is_used)
         msg_end_encoding(blit);
      objc_autoreleasePoolPop(pool);
   }
   /* the command buffer has it */
   if (load->own_buffer)
      msg_release(load->map.buffer);
}

/* The bytes that height rows are, of blocks where the format has them */
static size_t rows_size(const struct gfx_texture *texture, uint32_t height, uint32_t row_length)
{
   const uint32_t block = gfx_format_block_size(texture->config.format);
   return (size_t)gfx_format_stride(texture->config.format, row_length)
         * ((height + block - 1) / block);
}

static uint8_t *mtl_texture_lend_load(struct gfx_texture *texture, uint32_t level,
      uint32_t width, uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   /* what is written there may be more rows than are loaded */
   const size_t rows = rows_size(texture, height, row_length);
   if (!load_begin(&s_lent, texture, level, width, height, row_length, MAX(size, rows), layer))
      return NULL;
   return (uint8_t*)s_lent.map.cpu;
}

static void mtl_texture_commit_load(struct gfx_texture *texture)
{
   load_end(&s_lent, texture);
}

static void mtl_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   const size_t size = rows_size(texture, height, row_length);
   struct load load;
   (void)buffer_size;
   if (!load_begin(&load, texture, level, width, height, row_length, size, layer))
      return;
   memcpy(load.map.cpu, buffer, size);
   load_end(&load, texture);
}

/* ---- staging textures: a buffer that is mapped all along */

static struct gfx_staging_texture *mtl_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   struct mtl_staging *const staging = (struct mtl_staging*)calloc(1, sizeof(*staging));
   const size_t stride = gfx_format_stride(config->format, config->width);
   char label[32];
   (void)self;
   if (!staging)
      return NULL;
   staging->buffer = msg_new_buffer(g_mtl.device, stride * config->height,
         type == GFX_STAGING_UPLOAD ?
               MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined :
               MTLResourceStorageModeShared);
   if (!staging->buffer)
   {
      free(staging);
      return NULL;
   }
   snprintf(label, sizeof(label), "Staging Texture %d", s_num_stagings++);
   mtl_set_label_text(staging->buffer, label);
   staging->base.type        = type;
   staging->base.config      = *config;
   staging->base.texel_size  = gfx_format_texel_size(config->format);
   staging->base.map_pointer = (char*)msg_contents(staging->buffer);
   staging->base.map_stride  = stride;
   return &staging->base;
}

static void mtl_staging_delete(struct gfx_staging_texture *base)
{
   struct mtl_staging *const staging = (struct mtl_staging*)base;
   if (!staging)
      return;
   msg_release(staging->cmdbuf);
   msg_release(staging->buffer);
   free(staging);
}

/* An encoder for a copy to or from it, which is then waited for */
static mtl_blit_t staging_encoder(struct mtl_staging *staging, id label)
{
   mtl_blit_t blit;
   mtl_cmdbuf_t cmdbuf;
   mtl_state_end_pass();
   cmdbuf = msg_retain(mtl_state_command_buffer());
   msg_release(staging->cmdbuf);
   staging->cmdbuf           = cmdbuf;
   staging->base.needs_flush = true;
   blit                      = msg_blit_encoder(cmdbuf);
   msg_set_label(blit, label);
   return blit;
}

static size_t staging_offset(const struct gfx_staging_texture *staging,
      const struct gfx_rect *rect)
{
   return (size_t)rect->top * staging->map_stride + (size_t)rect->left * staging->texel_size;
}

static void mtl_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   void *const pool = objc_autoreleasePoolPush();
   const mtl_blit_t blit = staging_encoder(
         (struct mtl_staging*)staging, g_mtl_api.str.texture_download);
   const MTLSize size = rect_size(src_rect);
   mtl_state_texture_used((struct mtl_texture*)src);
   msg_copy_texture_to_buffer(blit, mtl_texture_of(src), src_layer, src_level,
         rect_origin(src_rect), size, ((struct mtl_staging*)staging)->buffer,
         staging_offset(staging, dst_rect), staging->map_stride,
         staging->map_stride * size.height);
   msg_end_encoding(blit);
   objc_autoreleasePoolPop(pool);
}

static void mtl_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   void *const pool = objc_autoreleasePoolPush();
   const mtl_blit_t blit = staging_encoder(
         (struct mtl_staging*)staging, g_mtl_api.str.texture_upload);
   const MTLSize size = rect_size(src_rect);
   mtl_state_texture_used((struct mtl_texture*)dst);
   msg_copy_buffer_to_texture(blit, ((struct mtl_staging*)staging)->buffer,
         staging_offset(staging, src_rect), staging->map_stride,
         staging->map_stride * size.height, size, mtl_texture_of(dst), dst_layer, dst_level,
         rect_origin(dst_rect));
   msg_end_encoding(blit);
   objc_autoreleasePoolPop(pool);
}

static bool mtl_staging_map(struct gfx_staging_texture *staging)
{
   (void)staging;
   return true;
}

static void mtl_staging_flush(struct gfx_staging_texture *base)
{
   struct mtl_staging *const staging = (struct mtl_staging*)base;
   staging->base.needs_flush = false;
   if (!staging->cmdbuf)
      return;
   if (msg_status(staging->cmdbuf) != MTLCommandBufferStatusCompleted)
   {
      void *const pool = objc_autoreleasePoolPush();
      /* all there is goes with it: who knows how long the wait is */
      mtl_state_flush();
      mtl_state_cpu_waits();
      msg_wait_until_completed(staging->cmdbuf);
      objc_autoreleasePoolPop(pool);
   }
   msg_release(staging->cmdbuf);
   staging->cmdbuf = NULL;
}

/* ---- framebuffers */

/* What a pass draws a colour to, and keeps */
static void set_color_target(mtl_desc_t pass, uint32_t index, const struct gfx_texture *texture)
{
   const mtl_desc_t desc = msg_object_at(msg_color_attachments(pass), index);
   msg_set_texture(desc, mtl_texture_of(texture));
   msg_set_load_action(desc, MTLLoadActionLoad);
   msg_set_store_action(desc, MTLStoreActionStore);
}

static struct gfx_framebuffer *mtl_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   const struct gfx_texture *const either = color ? color : depth;
   struct mtl_framebuffer *framebuffer;
   (void)self;

   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   framebuffer = (struct mtl_framebuffer*)calloc(1, sizeof(*framebuffer));
   if (!framebuffer)
      return NULL;
   framebuffer->base.color_attachment = color;
   framebuffer->base.depth_attachment = depth;
   framebuffer->base.color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->base.depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->base.width            = either->config.width;
   framebuffer->base.height           = either->config.height;
   framebuffer->base.layers           = either->config.layers;
   framebuffer->base.samples          = either->config.samples;
   framebuffer->load_action           = MTLLoadActionLoad;
   framebuffer->has_stencil           = depth && gfx_format_is_stencil(depth->config.format);

   {
      void *const pool      = objc_autoreleasePoolPush();
      const mtl_desc_t pass = msg_new(g_mtl_api.cls.MTLRenderPassDescriptor);
      framebuffer->pass     = pass;
      /* the vertex shader chooses between them, and a clear is of them all */
      if (either->config.layers > 1)
         msg_set_target_array_length(pass, either->config.layers);
      if (color)
         set_color_target(pass, 0, color);
      if (depth)
      {
         const mtl_desc_t desc = msg_depth_attachment(pass);
         msg_set_texture(desc, mtl_texture_of(depth));
         msg_set_load_action(desc, MTLLoadActionLoad);
         msg_set_store_action(desc, MTLStoreActionStore);
      }
      if (framebuffer->has_stencil)
      {
         const mtl_desc_t desc = msg_stencil_attachment(pass);
         msg_set_texture(desc, mtl_texture_of(depth));
         msg_set_load_action(desc, MTLLoadActionLoad);
         msg_set_store_action(desc, MTLStoreActionStore);
         msg_set_clear_stencil(desc, 0);
      }
      objc_autoreleasePoolPop(pool);
   }
   return &framebuffer->base;
}

static struct gfx_framebuffer *mtl_create_framebuffer_mv(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth, struct gfx_texture *motion)
{
   struct gfx_framebuffer *framebuffer;
   void *pool;
   /* beside the colour, as large and as sampled */
   if (!color || !motion
         || motion->config.width != color->config.width
         || motion->config.height != color->config.height
         || motion->config.layers != color->config.layers
         || motion->config.samples != color->config.samples)
      return NULL;
   framebuffer = mtl_create_framebuffer(self, color, depth);
   if (!framebuffer)
      return NULL;
   framebuffer->mv_attachment = motion;
   pool = objc_autoreleasePoolPush();
   set_color_target(((struct mtl_framebuffer*)framebuffer)->pass, 1, motion);
   msg_set_clear_color(
         msg_object_at(msg_color_attachments(((struct mtl_framebuffer*)framebuffer)->pass), 1),
         MTLClearColorMake(0.0, 0.0, 0.0, 0.0));
   objc_autoreleasePoolPop(pool);
   return framebuffer;
}

static void mtl_framebuffer_delete(struct gfx_framebuffer *base)
{
   struct mtl_framebuffer *const framebuffer = (struct mtl_framebuffer*)base;
   if (!framebuffer)
      return;
   mtl_state_forget_framebuffer(framebuffer);
   msg_release(framebuffer->pass);
   free(framebuffer);
}

void mtl_framebuffer_set_load_action(struct mtl_framebuffer *framebuffer, MTLLoadAction action)
{
   const mtl_desc_t pass = framebuffer->pass;
   if (framebuffer->load_action == action)
      return;
   framebuffer->load_action = action;
   if (framebuffer->base.color_attachment)
      msg_set_load_action(msg_object_at(msg_color_attachments(pass), 0), action);
   if (framebuffer->base.mv_attachment)
      msg_set_load_action(msg_object_at(msg_color_attachments(pass), 1), action);
   if (framebuffer->base.depth_attachment)
      msg_set_load_action(msg_depth_attachment(pass), action);
   if (framebuffer->has_stencil)
      msg_set_load_action(msg_stencil_attachment(pass), action);
}

void mtl_texture_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_texture            = mtl_create_texture;
   ops->create_staging_texture    = mtl_create_staging_texture;
   ops->create_framebuffer        = mtl_create_framebuffer;
   ops->create_framebuffer_mv     = mtl_create_framebuffer_mv;
   ops->texture_delete            = mtl_texture_delete;
   ops->texture_copy_rectangle    = mtl_texture_copy_rectangle;
   ops->texture_resolve           = mtl_texture_resolve;
   ops->texture_load              = mtl_texture_load;
   ops->texture_lend_load         = mtl_texture_lend_load;
   ops->texture_commit_load       = mtl_texture_commit_load;
   ops->staging_delete            = mtl_staging_delete;
   ops->staging_copy_from_texture = mtl_staging_copy_from_texture;
   ops->staging_copy_to_texture   = mtl_staging_copy_to_texture;
   ops->staging_map               = mtl_staging_map;
   ops->staging_flush             = mtl_staging_flush;
   ops->framebuffer_delete        = mtl_framebuffer_delete;
}
