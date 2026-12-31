/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLGfx.h"

#include <string.h>

#include "VideoBackends/Metal/MTLContext.h"
#include "VideoBackends/Metal/MTLObjects.h"
#include "VideoBackends/Metal/MTLStateTracker.h"
#include "VideoBackends/Metal/MTLTexture.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfigC.h"

/* The indices a vertex is of are 16 bits, the last the end of a strip */
#define MAX_VERTICES 65535u

static struct
{
   struct gfx_links links;

   /* Where the batch being gathered begins: its first vertex, counted from the start of the
    * buffer, and the bytes before it that round up to that */
   uint32_t base_vertex;
   uint32_t vertex_skip;
   /* it is in the GPU's buffers, not in the CPU's for want of them */
   bool     reserved;

   uint32_t query_id;

   /* gfx_output_* */
   void *output;
   float scale;

   mtl_buffer_t box;
   int32_t     *box_values;
   mtl_fence_t  box_upload;
   mtl_fence_t  box_download;
} s_gfx;

static struct gfx_backend_ops s_ops;

/* ---- the device */

static void mtl_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *pipeline)
{
   (void)self;
   mtl_state_set_pipeline((const struct mtl_pipeline*)pipeline);
}

static void mtl_set_texture(struct gfx_device *self, uint32_t index,
      const struct gfx_texture *texture)
{
   (void)self;
   mtl_state_set_texture(index, (struct mtl_texture*)texture);
}

static void mtl_set_sampler_state(struct gfx_device *self, uint32_t index,
      const struct gfx_sampler_state *state)
{
   (void)self;
   mtl_state_set_sampler(index, state);
}

static void mtl_set_compute_image_texture(struct gfx_device *self, uint32_t index,
      struct gfx_texture *texture, bool read, bool write)
{
   (void)self;
   (void)read;
   (void)write;
   mtl_state_set_image(index, (struct mtl_texture*)texture);
}

static void mtl_set_viewport(struct gfx_device *self, float x, float y, float width, float height,
      float near_depth, float far_depth)
{
   MTLViewport viewport;
   (void)self;
   viewport.originX = x;
   viewport.originY = y;
   viewport.width   = width;
   viewport.height  = height;
   viewport.znear   = near_depth;
   viewport.zfar    = far_depth;
   mtl_state_set_viewport(&viewport);
}

static void mtl_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rect)
{
   (void)self;
   mtl_state_set_scissor(rect);
}

static void mtl_set_framebuffer(struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   /* what is drawn to is not read */
   if (framebuffer->color_attachment)
      mtl_state_unbind_texture((const struct mtl_texture*)framebuffer->color_attachment);
   if (framebuffer->depth_attachment)
      mtl_state_unbind_texture((const struct mtl_texture*)framebuffer->depth_attachment);
   if (framebuffer->mv_attachment)
      mtl_state_unbind_texture((const struct mtl_texture*)framebuffer->mv_attachment);
   *gfx_device_framebuffer(self) = framebuffer;
   mtl_state_set_framebuffer((struct mtl_framebuffer*)framebuffer);
}

static void mtl_set_and_discard_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer)
{
   void *const pool = objc_autoreleasePoolPush();
   mtl_set_framebuffer(self, framebuffer);
   mtl_state_begin_discard_pass();
   objc_autoreleasePoolPop(pool);
}

static void mtl_set_and_clear_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   void *const pool = objc_autoreleasePoolPush();
   mtl_set_framebuffer(self, framebuffer);
   mtl_state_begin_clear_pass(MTLClearColorMake(color[0], color[1], color[2], color[3]), depth);
   objc_autoreleasePoolPop(pool);
}

/* A pass clears all of the framebuffer as it begins, or none of it */
static bool clears_whole(const struct gfx_framebuffer *framebuffer, const struct gfx_rect *rect,
      bool color_and_alpha, bool z_enable)
{
   return rect->left == 0 && rect->top == 0 && rect->right == (int)framebuffer->width
         && rect->bottom == (int)framebuffer->height
         && (color_and_alpha || !framebuffer->color_attachment)
         && (z_enable || !framebuffer->depth_attachment);
}

static void mtl_clear_region(struct gfx_device *self, const struct gfx_rect *rect,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   const uint32_t pixel_format = bpmem.zcontrol.pixel_format;
   uint32_t whole_color        = color;
   bool color_and_alpha        = color_enable && alpha_enable;

   /* Without alpha in the EFB nothing reads it, and it is cleared too for the color to be. The
    * other backends keep what is there. */
   if (pixel_format == PIXEL_FORMAT_RGB565_Z16 || pixel_format == PIXEL_FORMAT_RGB8_Z24
         || pixel_format == PIXEL_FORMAT_Z24)
   {
      color_and_alpha = color_enable;
      whole_color &= 0xffffff;
   }
   if (clears_whole(*gfx_device_framebuffer(self), rect, color_and_alpha, z_enable))
   {
      const MTLClearColor clear = MTLClearColorMake(((whole_color >> 16) & 0xff) / 255.0,
            ((whole_color >> 8) & 0xff) / 255.0, (whole_color & 0xff) / 255.0,
            ((whole_color >> 24) & 0xff) / 255.0);
      float depth = (float)(z & 0xffffff) / 16777216.0f;
      if (!g_backend_info.bSupportsReversedDepthRange)
         depth = 1.0f - depth;
      {
         void *const pool = objc_autoreleasePoolPush();
         mtl_state_begin_clear_pass(clear, depth);
         objc_autoreleasePoolPop(pool);
      }
      return;
   }
   mtl_state_enable_labels(false);
   gfx_default_ops.clear_region(self, rect, color_enable, alpha_enable, z_enable, color, z);
   mtl_state_enable_labels(true);
}

static void mtl_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_draw(base_vertex, num_vertices);
      objc_autoreleasePoolPop(pool);
   }
}

static void mtl_draw_indexed(struct gfx_device *self, uint32_t base_index, uint32_t num_indices,
      uint32_t base_vertex)
{
   (void)self;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_draw_indexed(base_index, num_indices, base_vertex);
      objc_autoreleasePoolPop(pool);
   }
}

static void mtl_dispatch_compute_shader(struct gfx_device *self, const struct gfx_shader *shader,
      uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groupsize_z, uint32_t groups_x,
      uint32_t groups_y, uint32_t groups_z)
{
   (void)self;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_set_compute_shader((const struct mtl_compute_shader*)shader);
      mtl_state_dispatch(MTLSizeMake(groupsize_x, groupsize_y, groupsize_z),
            MTLSizeMake(groups_x, groups_y, groups_z));
      objc_autoreleasePoolPop(pool);
   }
}

static void mtl_flush(struct gfx_device *self)
{
   (void)self;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_flush();
      objc_autoreleasePoolPop(pool);
   }
}

static void mtl_wait_for_gpu_idle(struct gfx_device *self)
{
   (void)self;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_flush();
      mtl_state_wait();
      objc_autoreleasePoolPop(pool);
   }
}

static void mtl_on_config_changed(struct gfx_device *self, uint32_t changed_bits)
{
   gfx_default_ops.on_config_changed(self, changed_bits);
   if (changed_bits & CONFIG_CHANGE_BIT_ANISOTROPY)
   {
      mtl_samplers_clear();
      mtl_state_reload_samplers();
   }
}

/* ---- the picture: an output's target, or a texture that is handed on where it is */

static bool mtl_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   struct gfx_framebuffer *const framebuffer = gfx_output_acquire(s_gfx.output);
   if (!framebuffer)
      return false;
   mtl_set_and_clear_framebuffer(self, framebuffer, clear_color, 0.0f);
   return true;
}

/* What is recorded is on the queue before the frontend is told, whose reads follow it there */
static void mtl_present_backbuffer(struct gfx_device *self)
{
   mtl_flush(self);
   gfx_output_present(s_gfx.output);
}

static bool mtl_present_texture(struct gfx_device *self, const struct gfx_texture *texture,
      uint32_t width, uint32_t height)
{
   if (!mtl_texture_picture((struct mtl_texture*)texture))
      return false;
   mtl_flush(self);
   return gfx_output_present_texture(s_gfx.output, texture, width, height);
}

static bool mtl_is_texture_held(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   return gfx_output_is_texture_held(s_gfx.output, texture);
}

static struct gfx_surface_info mtl_get_surface_info(const struct gfx_device *self)
{
   (void)self;
   return gfx_output_surface_info(s_gfx.output, s_gfx.scale);
}

static bool mtl_is_headless(const struct gfx_device *self)
{
   (void)self;
   return !s_gfx.output;
}

static void mtl_device_delete(struct gfx_device *self)
{
   gfx_output_delete(s_gfx.output);
   s_gfx.output = NULL;
   gfx_default_ops.device_delete(self);
}

/* ---- vertices, constants and texels */

static void mtl_upload_uniforms(struct gfx_vertex_manager *self)
{
   (void)self;
   mtl_state_update_constants();
}

/* The draw's motion vector block, written where the GPU reads it */
static float (*mtl_map_motion_vectors(struct gfx_vertex_manager *self, uint32_t size))[4]
{
   const struct mtl_map map = mtl_state_allocate(MTL_UPLOAD_UNIFORM, size, MTL_ALIGN_UNIFORM);
   (void)self;
   if (map.cpu)
      mtl_state_set_motion_vectors(&map);
   return (float (*)[4])map.cpu;
}

static void mtl_commit_motion_vectors(struct gfx_vertex_manager *self, uint32_t size)
{
   (void)self;
   (void)size;
}

/* The batch is gathered where the GPU reads it from, or where it is copied to it from */
static void mtl_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   const uint32_t stride  = vertex_stride ? vertex_stride : 1;
   const size_t max_bytes = (size_t)MAX_VERTICES * stride;
   size_t vertex_pos      = 0;
   size_t index_pos       = 0;
   uint8_t *vertices;
   uint16_t *indices;

   /* with what aligning its start and its end may take */
   vertices = (uint8_t*)mtl_state_reserve(MTL_UPLOAD_VERTEX,
         max_bytes + stride - 1 + MTL_ALIGN_COPY - 1, &vertex_pos);
   indices  = (uint16_t*)mtl_state_reserve(MTL_UPLOAD_INDEX,
         s_gfx.links.max_indices * sizeof(uint16_t), &index_pos);
   s_gfx.reserved = vertices && indices;
   if (!s_gfx.reserved)
   {
      gfx_default_ops.reset_buffer(self, vertex_stride);
      return;
   }
   s_gfx.base_vertex = (uint32_t)((vertex_pos + stride - 1) / stride);
   s_gfx.vertex_skip = (uint32_t)((size_t)s_gfx.base_vertex * stride - vertex_pos);
   vertices += s_gfx.vertex_skip;
   gfx_vertex_manager_set_buffer(self, vertices, vertices, vertices + max_bytes, indices);
}

static void mtl_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   struct mtl_map vertices;
   struct mtl_map indices;
   (void)self;
   *out_base_vertex = 0;
   *out_base_index  = 0;
   if (!s_gfx.reserved)
   {
      /* nothing is drawn without */
      mtl_state_set_vertices(NULL, NULL);
      return;
   }
   vertices = mtl_state_commit(MTL_UPLOAD_VERTEX,
         (size_t)num_vertices * vertex_stride + s_gfx.vertex_skip, MTL_ALIGN_COPY);
   indices  = mtl_state_commit(MTL_UPLOAD_INDEX,
         num_indices * sizeof(uint16_t), MTL_ALIGN_COPY);
   mtl_state_set_vertices(vertices.buffer, indices.buffer);
   *out_base_vertex = s_gfx.base_vertex;
   *out_base_index  = (uint32_t)(indices.offset / sizeof(uint16_t));
}

static void mtl_upload_utility_uniforms(struct gfx_vertex_manager *self, const void *uniforms,
      uint32_t uniforms_size)
{
   (void)self;
   mtl_state_set_utility_uniforms(uniforms, uniforms_size);
}

/* The texels, and the palette behind them where there is one, are where the shader's buffers
 * begin */
static bool texels_upload(const void *data, uint32_t data_size, const void *palette,
      uint32_t palette_size)
{
   const size_t palette_offset =
      ((size_t)data_size + MTL_ALIGN_OTHER - 1) & ~(size_t)(MTL_ALIGN_OTHER - 1);
   const struct mtl_map map =
      mtl_state_allocate(MTL_UPLOAD_TEXELS, palette_offset + palette_size, MTL_ALIGN_OTHER);
   if (!map.cpu)
      return false;
   memcpy(map.cpu, data, data_size);
   if (palette_size)
      memcpy((uint8_t*)map.cpu + palette_offset, palette, palette_size);
   mtl_state_set_texel_buffer(&map, palette_size ? palette_offset : 0);
   return true;
}

static bool mtl_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t data_size, uint32_t format, uint32_t *out_offset)
{
   (void)self;
   (void)format;
   *out_offset = 0;
   return texels_upload(data, data_size, NULL, 0);
}

static bool mtl_upload_texel_buffer_palette(struct gfx_vertex_manager *self, const void *data,
      uint32_t data_size, uint32_t format, uint32_t *out_offset, const void *palette_data,
      uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset)
{
   (void)self;
   (void)format;
   (void)palette_format;
   *out_offset         = 0;
   *out_palette_offset = 0;
   return texels_upload(data, data_size, palette_data, palette_size);
}

/* ---- queries, whose results are the progress' */

static void mtl_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   (void)self;
   if (gfx_query_is_drawn(group))
      mtl_state_enable_query(group, s_gfx.query_id);
}

static void mtl_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   (void)self;
   if (gfx_query_is_drawn(group))
      mtl_state_disable_query();
}

static void mtl_reset_query(struct gfx_perf_query *self)
{
   (void)self;
   mtl_progress_reset_queries(mtl_state_progress(), ++s_gfx.query_id);
}

static uint32_t mtl_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   mtl_progress_t *const progress = mtl_state_progress();
   uint32_t result = 0;
   (void)self;
   if (type == GFX_QUERY_ZCOMP_INPUT_ZCOMPLOC || type == GFX_QUERY_ZCOMP_OUTPUT_ZCOMPLOC
         || type == GFX_QUERY_BLEND_INPUT)
      result += mtl_progress_query_sum(progress, GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC);
   if (type == GFX_QUERY_ZCOMP_INPUT || type == GFX_QUERY_ZCOMP_OUTPUT
         || type == GFX_QUERY_BLEND_INPUT)
      result += mtl_progress_query_sum(progress, GFX_QUERY_GROUP_ZCOMP);
   /* in quads, as the pixel engine counts */
   return result / 4;
}

static void mtl_save_query(struct gfx_perf_query *self, uint32_t *counts)
{
   unsigned i;
   (void)self;
   for (i = 0; i < MTL_PROGRESS_GROUPS; i++)
      counts[i] = mtl_progress_query_sum(mtl_state_progress(), i);
}

static void mtl_load_query(struct gfx_perf_query *self, const uint32_t *counts)
{
   unsigned i;
   mtl_reset_query(self);
   for (i = 0; i < MTL_PROGRESS_GROUPS; i++)
      mtl_progress_add_query(mtl_state_progress(), i, s_gfx.query_id, counts[i]);
}

static bool mtl_is_flushed(const struct gfx_perf_query *self)
{
   (void)self;
   return mtl_progress_queries_done(mtl_state_progress());
}

static void mtl_flush_results(struct gfx_perf_query *self)
{
   if (mtl_is_flushed(self))
      return;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_flush();
      mtl_state_cpu_waits();
      objc_autoreleasePoolPop(pool);
   }
   mtl_progress_wait_queries(mtl_state_progress());
}

/* ---- the bounding box: a buffer the CPU has too, in turns that fences keep */

static bool mtl_bounding_box_initialize(struct gfx_bounding_box *self)
{
   (void)self;
   s_gfx.box_upload   = msg_new_fence(g_mtl.device);
   s_gfx.box_download = msg_new_fence(g_mtl.device);
   s_gfx.box = msg_new_buffer(g_mtl.device, NUM_BBOX_VALUES * sizeof(int32_t),
         MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked);
   if (!s_gfx.box || !s_gfx.box_upload || !s_gfx.box_download)
      return false;
   mtl_set_label_text(s_gfx.box_upload, "BBox Upload Fence");
   mtl_set_label_text(s_gfx.box_download, "BBox Download Fence");
   mtl_set_label_text(s_gfx.box, "BBox Buffer");
   s_gfx.box_values = (int32_t*)msg_contents(s_gfx.box);
   mtl_state_set_bounding_box(s_gfx.box, s_gfx.box_upload, s_gfx.box_download);
   return true;
}

static void mtl_bounding_box_delete(struct gfx_bounding_box *self)
{
   mtl_state_end_pass();
   mtl_state_set_bounding_box(NULL, NULL, NULL);
   msg_release(s_gfx.box);
   msg_release(s_gfx.box_upload);
   msg_release(s_gfx.box_download);
   s_gfx.box          = NULL;
   s_gfx.box_values   = NULL;
   s_gfx.box_upload   = NULL;
   s_gfx.box_download = NULL;
   gfx_default_ops.bounding_box_delete(self);
}

static void mtl_bounding_box_read(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
      int32_t *values)
{
   (void)self;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_flush();
      mtl_state_cpu_waits();
      mtl_state_wait();
      objc_autoreleasePoolPop(pool);
   }
   memcpy(values, s_gfx.box_values + index, length * sizeof(*values));
}

static void mtl_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length)
{
   const size_t size = length * sizeof(*values);
   struct mtl_map map;
   (void)self;
   if (mtl_state_is_idle())
   {
      memcpy(s_gfx.box_values + index, values, size);
      return;
   }
   map = mtl_state_allocate_for_texture(size);
   if (!map.cpu)
      return;
   memcpy(map.cpu, values, size);
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_blit_t blit;
      mtl_state_end_pass();
      blit = msg_blit_encoder(mtl_state_command_buffer());
      msg_set_label(blit, g_mtl_api.str.bbox_upload);
      msg_wait_for_fence(blit, s_gfx.box_download);
      msg_copy_buffer(blit, map.buffer, map.offset, s_gfx.box, index * sizeof(*values), size);
      msg_update_fence(blit, s_gfx.box_upload);
      msg_end_encoding(blit);
      objc_autoreleasePoolPop(pool);
   }
}

/* ---- up and down */

bool mtl_gfx_create(void)
{
   memset(&s_gfx, 0, sizeof(s_gfx));
   gfx_links_fill(&s_gfx.links);
   mtl_texture_reset_names();
   if (!mtl_objects_create() || !mtl_state_create(&s_gfx.links))
      return false;

   s_ops                             = gfx_default_ops;
   s_ops.set_pipeline                = mtl_set_pipeline;
   s_ops.set_texture                 = mtl_set_texture;
   s_ops.set_sampler_state           = mtl_set_sampler_state;
   s_ops.upload_uniforms             = mtl_upload_uniforms;
   s_ops.commit_buffer               = mtl_commit_buffer;
   s_ops.draw_indexed                = mtl_draw_indexed;
   s_ops.draw                        = mtl_draw;
   s_ops.reset_buffer                = mtl_reset_buffer;
   s_ops.enable_query                = mtl_enable_query;
   s_ops.disable_query               = mtl_disable_query;
   s_ops.set_viewport                = mtl_set_viewport;
   s_ops.set_scissor_rect            = mtl_set_scissor_rect;
   s_ops.set_compute_image_texture   = mtl_set_compute_image_texture;
   s_ops.set_framebuffer             = mtl_set_framebuffer;
   s_ops.set_and_discard_framebuffer = mtl_set_and_discard_framebuffer;
   s_ops.set_and_clear_framebuffer   = mtl_set_and_clear_framebuffer;
   s_ops.clear_region                = mtl_clear_region;
   s_ops.dispatch_compute_shader     = mtl_dispatch_compute_shader;
   s_ops.map_motion_vectors          = mtl_map_motion_vectors;
   s_ops.commit_motion_vectors       = mtl_commit_motion_vectors;
   s_ops.upload_utility_uniforms     = mtl_upload_utility_uniforms;
   s_ops.upload_texel_buffer         = mtl_upload_texel_buffer;
   s_ops.upload_texel_buffer_palette = mtl_upload_texel_buffer_palette;
   s_ops.bind_backbuffer             = mtl_bind_backbuffer;
   s_ops.present_backbuffer          = mtl_present_backbuffer;
   s_ops.present_texture             = mtl_present_texture;
   s_ops.is_texture_held             = mtl_is_texture_held;
   s_ops.get_surface_info            = mtl_get_surface_info;
   s_ops.is_headless                 = mtl_is_headless;
   s_ops.device_delete               = mtl_device_delete;
   s_ops.flush                       = mtl_flush;
   s_ops.wait_for_gpu_idle           = mtl_wait_for_gpu_idle;
   s_ops.on_config_changed           = mtl_on_config_changed;
   s_ops.bounding_box_delete         = mtl_bounding_box_delete;
   s_ops.bounding_box_initialize     = mtl_bounding_box_initialize;
   s_ops.bounding_box_read           = mtl_bounding_box_read;
   s_ops.bounding_box_write          = mtl_bounding_box_write;
   s_ops.reset_query                 = mtl_reset_query;
   s_ops.get_query_result            = mtl_get_query_result;
   s_ops.flush_results               = mtl_flush_results;
   s_ops.is_flushed                  = mtl_is_flushed;
   s_ops.save_query                  = mtl_save_query;
   s_ops.load_query                  = mtl_load_query;
   mtl_texture_fill_ops(&s_ops);
   mtl_objects_fill_ops(&s_ops);
   g_gfx_ops            = &s_ops;
   g_video_backend_kind = VIDEO_BACKEND_METAL;
   return true;
}

void mtl_gfx_set_output(void *output, float scale)
{
   s_gfx.output = output;
   s_gfx.scale  = scale;
}

void mtl_gfx_destroy(void)
{
   mtl_state_destroy();
   mtl_objects_destroy();
}
