/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLTexture.h"

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Metal/MTLStateTracker.h"
#include "VideoCommon/GfxFormat.h"

struct mtl_staging
{
   struct gfx_staging_texture base;
   id<MTLBuffer>              buffer;
   /* the last copy to or from it is in this one, retained; nil for none, or once waited for */
   id<MTLCommandBuffer>       cmdbuf;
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
   MTLTextureUsage usage             = MTLTextureUsageShaderRead;
   (void)self;
   if (!texture)
      return NULL;
   texture->base.config = *config;
   if (config->flags & GFX_TEXFLAG_RENDER_TARGET)
      usage |= MTLTextureUsageRenderTarget;
   if (config->flags & GFX_TEXFLAG_COMPUTE_IMAGE)
      usage |= MTLTextureUsageShaderWrite;

   @autoreleasepool
   {
      NSString *label;
      MTLTextureDescriptor *const desc = [MTLTextureDescriptor new];
      [desc setTextureType:texture_type(config)];
      [desc setPixelFormat:mtl_pixel_format(config->format)];
      [desc setWidth:config->width];
      [desc setHeight:config->height];
      [desc setMipmapLevelCount:config->levels];
      /* a cube's six faces are not counted */
      [desc setArrayLength:config->type == GFX_TEXTYPE_2D_ARRAY ? config->layers : 1];
      [desc setSampleCount:config->samples];
      [desc setStorageMode:MTLStorageModePrivate];
      [desc setUsage:usage];
      texture->texture = [g_mtl.device newTextureWithDescriptor:desc];
      [desc release];
      if (name_len)
         label = [[[NSString alloc] initWithBytes:name
                                           length:name_len
                                         encoding:NSUTF8StringEncoding] autorelease];
      else
         label = [NSString stringWithFormat:@"Texture %d", s_num_textures++];
      [texture->texture setLabel:label];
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
   mtl_state_unbind_texture(texture->texture);
   [texture->picture release];
   [texture->texture release];
   free(texture);
}

id<MTLTexture> mtl_texture_picture(struct mtl_texture *texture)
{
   const struct gfx_texture_config *const config = &texture->base.config;
   if (config->samples > 1 || config->type == GFX_TEXTYPE_CUBE_MAP)
      return nil;
   if (config->type == GFX_TEXTYPE_2D)
      return texture->texture;
   if (!texture->picture)
      texture->picture = [texture->texture
            newTextureViewWithPixelFormat:[texture->texture pixelFormat]
                              textureType:MTLTextureType2D
                                   levels:NSMakeRange(0, 1)
                                   slices:NSMakeRange(0, 1)];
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
   @autoreleasepool
   {
      id<MTLBlitCommandEncoder> blit;
      mtl_state_end_pass();
      blit = [mtl_state_command_buffer() blitCommandEncoder];
      [blit setLabel:@"Texture Copy"];
      [blit copyFromTexture:mtl_texture_of(src)
                sourceSlice:src_layer
                sourceLevel:src_level
               sourceOrigin:rect_origin(src_rect)
                 sourceSize:rect_size(src_rect)
                  toTexture:mtl_texture_of(texture)
           destinationSlice:dst_layer
           destinationLevel:dst_level
          destinationOrigin:rect_origin(dst_rect)];
      [blit endEncoding];
   }
}

/* The rect is all of src (bSupportsPartialMultisampleResolve) */
static void mtl_texture_resolve(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   (void)rect;
   @autoreleasepool
   {
      mtl_state_resolve(mtl_texture_of(src), mtl_texture_of(texture), layer, level);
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
      load->map.buffer = [g_mtl.device
            newBufferWithLength:size
                        options:MTLResourceStorageModeShared
                              | MTLResourceCPUCacheModeWriteCombined];
      [load->map.buffer setLabel:@"Temp Texture Upload"];
      load->map.cpu = [load->map.buffer contents];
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

/* What was written there goes to the texture, ahead of the draws there are so far */
static void load_end(struct load *load, struct gfx_texture *texture)
{
   @autoreleasepool
   {
      [mtl_state_texture_upload_encoder()
               copyFromBuffer:load->map.buffer
                 sourceOffset:load->map.offset
            sourceBytesPerRow:load->stride
          sourceBytesPerImage:load->size
                   sourceSize:MTLSizeMake(load->width, load->height, 1)
                    toTexture:mtl_texture_of(texture)
             destinationSlice:load->layer
             destinationLevel:load->level
            destinationOrigin:MTLOriginMake(0, 0, 0)];
   }
   /* the command buffer has it */
   if (load->own_buffer)
      [load->map.buffer release];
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
   const size_t stride               = gfx_format_stride(config->format, config->width);
   (void)self;
   if (!staging)
      return NULL;
   staging->buffer = [g_mtl.device
         newBufferWithLength:stride * config->height
                     options:type == GFX_STAGING_UPLOAD
                                   ? MTLResourceStorageModeShared
                                           | MTLResourceCPUCacheModeWriteCombined
                                   : MTLResourceStorageModeShared];
   if (!staging->buffer)
   {
      free(staging);
      return NULL;
   }
   @autoreleasepool
   {
      [staging->buffer
            setLabel:[NSString stringWithFormat:@"Staging Texture %d", s_num_stagings++]];
   }
   staging->base.type        = type;
   staging->base.config      = *config;
   staging->base.texel_size  = gfx_format_texel_size(config->format);
   staging->base.map_pointer = (char*)[staging->buffer contents];
   staging->base.map_stride  = stride;
   return &staging->base;
}

static void mtl_staging_delete(struct gfx_staging_texture *base)
{
   struct mtl_staging *const staging = (struct mtl_staging*)base;
   if (!staging)
      return;
   [staging->cmdbuf release];
   [staging->buffer release];
   free(staging);
}

/* An encoder for a copy to or from it, which is then waited for */
static id<MTLBlitCommandEncoder> staging_encoder(struct mtl_staging *staging, NSString *label)
{
   id<MTLBlitCommandEncoder> blit;
   id<MTLCommandBuffer> cmdbuf;
   mtl_state_end_pass();
   cmdbuf = [mtl_state_command_buffer() retain];
   [staging->cmdbuf release];
   staging->cmdbuf           = cmdbuf;
   staging->base.needs_flush = true;
   blit = [cmdbuf blitCommandEncoder];
   [blit setLabel:label];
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
   @autoreleasepool
   {
      const id<MTLBlitCommandEncoder> blit =
         staging_encoder((struct mtl_staging*)staging, @"Texture Download");
      const MTLSize size = rect_size(src_rect);
      [blit copyFromTexture:mtl_texture_of(src)
                       sourceSlice:src_layer
                       sourceLevel:src_level
                      sourceOrigin:rect_origin(src_rect)
                        sourceSize:size
                          toBuffer:((struct mtl_staging*)staging)->buffer
                 destinationOffset:staging_offset(staging, dst_rect)
            destinationBytesPerRow:staging->map_stride
          destinationBytesPerImage:staging->map_stride * size.height];
      [blit endEncoding];
   }
}

static void mtl_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   @autoreleasepool
   {
      const id<MTLBlitCommandEncoder> blit =
         staging_encoder((struct mtl_staging*)staging, @"Texture Upload");
      const MTLSize size = rect_size(src_rect);
      [blit copyFromBuffer:((struct mtl_staging*)staging)->buffer
                 sourceOffset:staging_offset(staging, src_rect)
            sourceBytesPerRow:staging->map_stride
          sourceBytesPerImage:staging->map_stride * size.height
                   sourceSize:size
                    toTexture:mtl_texture_of(dst)
             destinationSlice:dst_layer
             destinationLevel:dst_level
            destinationOrigin:rect_origin(dst_rect)];
      [blit endEncoding];
   }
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
   if ([staging->cmdbuf status] != MTLCommandBufferStatusCompleted)
   {
      @autoreleasepool
      {
         /* all there is goes with it: who knows how long the wait is */
         mtl_state_flush();
         mtl_state_cpu_waits();
         [staging->cmdbuf waitUntilCompleted];
      }
   }
   [staging->cmdbuf release];
   staging->cmdbuf = nil;
}

/* ---- framebuffers */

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

   @autoreleasepool
   {
      MTLRenderPassDescriptor *const pass = [MTLRenderPassDescriptor new];
      framebuffer->pass = pass;
      if (color)
      {
         MTLRenderPassColorAttachmentDescriptor *const desc =
            [[pass colorAttachments] objectAtIndexedSubscript:0];
         [desc setTexture:mtl_texture_of(color)];
         [desc setLoadAction:MTLLoadActionLoad];
         [desc setStoreAction:MTLStoreActionStore];
      }
      if (depth)
      {
         MTLRenderPassDepthAttachmentDescriptor *const desc = [pass depthAttachment];
         [desc setTexture:mtl_texture_of(depth)];
         [desc setLoadAction:MTLLoadActionLoad];
         [desc setStoreAction:MTLStoreActionStore];
      }
      if (framebuffer->has_stencil)
      {
         MTLRenderPassStencilAttachmentDescriptor *const desc = [pass stencilAttachment];
         [desc setTexture:mtl_texture_of(depth)];
         [desc setLoadAction:MTLLoadActionLoad];
         [desc setStoreAction:MTLStoreActionStore];
         [desc setClearStencil:0];
      }
   }
   return &framebuffer->base;
}

static void mtl_framebuffer_delete(struct gfx_framebuffer *base)
{
   struct mtl_framebuffer *const framebuffer = (struct mtl_framebuffer*)base;
   if (!framebuffer)
      return;
   mtl_state_forget_framebuffer(framebuffer);
   [framebuffer->pass release];
   free(framebuffer);
}

void mtl_framebuffer_set_load_action(struct mtl_framebuffer *framebuffer, MTLLoadAction action)
{
   MTLRenderPassDescriptor *const pass = framebuffer->pass;
   if (framebuffer->load_action == action)
      return;
   framebuffer->load_action = action;
   if (framebuffer->base.color_attachment)
      [[[pass colorAttachments] objectAtIndexedSubscript:0] setLoadAction:action];
   if (framebuffer->base.depth_attachment)
      [[pass depthAttachment] setLoadAction:action];
   if (framebuffer->has_stencil)
      [[pass stencilAttachment] setLoadAction:action];
}

void mtl_texture_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_texture            = mtl_create_texture;
   ops->create_staging_texture    = mtl_create_staging_texture;
   ops->create_framebuffer        = mtl_create_framebuffer;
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
