/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/OutputMetal.h"

#include <stdlib.h>
#include <string.h>

#include <libretro_metal.h>

#include "Common/Logging/LogC.h"
#include "Core/Config/MainSettings.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/GpuThread.h"
#include "DolphinLibretro/Output.h"
#include "DolphinLibretro/Video.h"
#include "VideoBackends/Metal/MTLContext.h"
#include "VideoBackends/Metal/MTLGfx.h"
#include "VideoBackends/Metal/MTLTexture.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

typedef struct metal_output
{
   libretro_output_t base;
   const struct retro_hw_render_interface_metal *iface;

   struct gfx_texture *textures[LIBRETRO_OUTPUT_MAX_SLOTS];
   struct gfx_framebuffer *framebuffers[LIBRETRO_OUTPUT_MAX_SLOTS];
   uint32_t current;

   /* The texture handed on where it is, last */
   const struct gfx_texture *direct;

   bool threaded;
   libretro_queue_t queue;
} metal_output_t;

/* The frontend's thread. What is in the texture is on the queue ahead of what the frontend reads
 * it with. */
static void show(metal_output_t *self, const struct gfx_texture *texture, uint32_t width,
      uint32_t height, uint32_t slot)
{
   upscaler_hand_over(slot);
   self->iface->set_texture(self->iface->handle,
         (void*)mtl_texture_picture((struct mtl_texture*)texture));
   libretro_video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

/* In place of the one there was, if any, which stays when this fails */
static bool make_target(metal_output_t *self, struct gfx_device *gfx, uint32_t i)
{
   const struct gfx_texture_config config = libretro_output_config(&self->base);
   struct gfx_texture *const texture =
         g_gfx_ops->create_texture(gfx, &config, "LibretroOutput", 14);
   struct gfx_framebuffer *framebuffer;
   if (!texture)
      return false;
   framebuffer = g_gfx_ops->create_framebuffer(gfx, texture, NULL);
   if (!framebuffer)
   {
      g_gfx_ops->texture_delete(texture);
      return false;
   }
   if (self->textures[i])
   {
      g_gfx_ops->framebuffer_delete(self->framebuffers[i]);
      g_gfx_ops->texture_delete(self->textures[i]);
   }
   self->textures[i]     = texture;
   self->framebuffers[i] = framebuffer;
   return true;
}

static struct gfx_framebuffer *mtl_output_acquire(libretro_output_t *output)
{
   metal_output_t *const self = (metal_output_t*)output;
   if (self->threaded)
      /* one the frontend does not read */
      self->current = libretro_queue_acquire_target(&self->queue);
   else
   {
      /* what is drawn into it follows the frontend's last use of it on the queue */
      self->iface->wait_sync_index(self->iface->handle);
      self->current = self->iface->get_sync_index(self->iface->handle);
   }
   if (self->textures[self->current]
         && !libretro_output_fits(output, self->textures[self->current])
         && !make_target(self, g_gfx, self->current))
      return NULL;
   return self->framebuffers[self->current];
}

static void mtl_output_present(libretro_output_t *output)
{
   metal_output_t *const self              = (metal_output_t*)output;
   const struct gfx_texture *const texture = self->textures[self->current];

   if (!texture)
      return;
   self->direct = NULL;
   if (self->threaded)
      libretro_queue_publish(&self->queue, LIBRETRO_PUB_TARGET, self->current, texture,
            output->width, output->height, 0);
   else
   {
      upscaler_publish(0);
      show(self, texture, output->width, output->height, 0);
   }
}

/* A lent texture as the temporal upscaler takes it: the id<MTLTexture>, a 2D one. False where it
 * has none. */
static bool make_upscaler_image(const struct gfx_texture *lent,
      struct retro_hw_upscaler_image *out)
{
   const mtl_texture_t picture = mtl_texture_picture((struct mtl_texture*)lent);
   out->image  = (uint64_t)(uintptr_t)picture;
   out->view   = 0;
   out->format = (unsigned)mtl_pixel_format(lent->config.format);
   out->state  = 0;
   out->width  = lent->config.width;
   out->height = lent->config.height;
   return picture != NULL;
}

/* The depth and motion vectors drawn with the texture handed on next, where they were drawn */
static void stage_upscaler_inputs(void)
{
   const struct gfx_texture *depth;
   const struct gfx_texture *motion_vectors;
   const int lend = libretro_output_take_lend(&depth, &motion_vectors);
   struct retro_hw_upscaler_image depth_image, motion_image;
   if (lend >= 0 && upscaler_active() && make_upscaler_image(depth, &depth_image)
         && make_upscaler_image(motion_vectors, &motion_image))
      upscaler_stage(&motion_image, &depth_image,
            g_backend_info.bSupportsReversedDepthRange ? 0 : RETRO_HW_UPSCALER_DEPTH_INVERTED,
            lend);
}

static bool mtl_output_present_texture(libretro_output_t *output,
      const struct gfx_texture *texture, uint32_t width, uint32_t height)
{
   metal_output_t *const self = (metal_output_t*)output;
   stage_upscaler_inputs();
   if (self->threaded)
   {
      libretro_queue_publish(&self->queue, LIBRETRO_PUB_DIRECT,
            libretro_queue_free_direct(&self->queue), texture, width, height, 0);
      return true;
   }
   self->direct = texture;
   upscaler_publish(0);
   show(self, texture, width, height, 0);
   return true;
}

static bool mtl_output_is_texture_held(libretro_output_t *output,
      const struct gfx_texture *texture)
{
   metal_output_t *const self = (metal_output_t*)output;
   if (self->threaded)
      return libretro_queue_holds(&self->queue, texture);
   return self->direct == texture;
}

static void mtl_output_hand_over(libretro_output_t *output)
{
   metal_output_t *const self = (metal_output_t*)output;
   libretro_picture_t picture;
   if (!self->threaded || !libretro_queue_take(&self->queue, &picture))
      return;
   show(self, (const struct gfx_texture*)picture.texture, picture.width, picture.height,
         picture.slot);
   /* the frontend's frame that reads it is committed: the one shown before is free from here on */
   libretro_queue_handed(&self->queue);
}

static void mtl_output_destroy(libretro_output_t *output)
{
   metal_output_t *const self = (metal_output_t*)output;
   uint32_t i;
   libretro_output_unset_active(output);
   for (i = 0; i < LIBRETRO_OUTPUT_MAX_SLOTS; i++)
   {
      if (self->framebuffers[i])
         g_gfx_ops->framebuffer_delete(self->framebuffers[i]);
      if (self->textures[i])
         g_gfx_ops->texture_delete(self->textures[i]);
   }
   free(self);
}

static libretro_output_t *metal_output_new(const struct retro_hw_render_interface_metal *iface,
      struct gfx_device *gfx, uint32_t width, uint32_t height, bool threaded)
{
   static const libretro_output_ops_t ops = {
      mtl_output_acquire,         mtl_output_present, mtl_output_present_texture,
      mtl_output_is_texture_held, NULL,               mtl_output_hand_over,
      mtl_output_destroy
   };
   metal_output_t *const self = (metal_output_t*)calloc(1, sizeof(*self));
   unsigned mask;
   uint32_t count, i;
   if (!self)
      return NULL;
   self->base.ops    = &ops;
   self->base.width  = width;
   self->base.height = height;
   self->iface       = iface;
   self->threaded    = threaded;
   libretro_queue_init(&self->queue);

   /* threaded, the images are this output's own, not the sync indices' */
   mask  = threaded ? (1u << LIBRETRO_QUEUE_IMAGES) - 1 : iface->get_sync_index_mask(iface->handle);
   count = libretro_output_slot_count(mask);
   for (i = 0; i < count; i++)
   {
      if ((mask & (1u << i)) && !make_target(self, gfx, i))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Failed to create output texture %u", (unsigned)i);
         mtl_output_destroy(&self->base);
         return NULL;
      }
   }
   libretro_output_set_active(&self->base);
   return &self->base;
}

bool libretro_metal_start(float scale)
{
   const struct retro_hw_render_interface_metal *iface = NULL;
   const bool threaded                                 = config_get_bool(&MAIN_CPU_THREAD);
   libretro_output_t *output;
   struct gfx_device *gfx;
   uint32_t width, height;

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*)&iface) || !iface
         || iface->interface_type != RETRO_HW_RENDER_INTERFACE_METAL
         || iface->interface_version < RETRO_HW_RENDER_INTERFACE_METAL_VERSION)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to get the Metal rendering interface!");
      return false;
   }
   libretro_video_attach_upscaler();
   mtl_context_create((mtl_device_t)iface->device, (mtl_queue_t)iface->command_queue);
   video_config_activate();
   if (!mtl_gfx_create())
      return false;

   gfx    = gfx_device_new();
   libretro_video_output_size(&width, &height);
   output = metal_output_new(iface, gfx, width, height, threaded);
   if (!output)
   {
      gfx_device_delete(gfx);
      return false;
   }
   libretro_gpu_thread_set_wanted(threaded);
   mtl_gfx_set_output(output, scale);
   return video_backend_init_shared(gfx, gfx_perf_query_new(), bounding_box_new());
}
