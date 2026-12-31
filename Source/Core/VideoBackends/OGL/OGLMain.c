/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/GL/GLContext.h"
#include "DolphinLibretro/VideoContexts/ContextStatus.h"
#include "DolphinLibretro/VideoContexts/GLContext.h"
#include "VideoBackends/OGL/OGLConfig.h"
#include "VideoBackends/OGL/OGLGfx.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

static void ogl_fill_info(void)
{
   gl_context_t context;
   if (libretro_gl_context(&context))
      ogl_fill_backend_info(&context);
}

static bool ogl_init(float backbuffer_scale)
{
   gl_context_t context;
   struct gfx_device *gfx;
   struct gfx_perf_query *perf_query;
   bool has_caches;
   bool is_up;

   if (!libretro_gl_context(&context) || !ogl_fill_backend_info(&context))
      return false;
   gfx = gfx_device_new();
   ogl_gfx_install(gfx, &context, backbuffer_scale);
   video_config_activate();
   has_caches = ogl_gfx_create_caches();
   /* nothing is made of the rest where there is no perf query */
   perf_query = has_caches ? gfx_perf_query_new() : NULL;
   is_up      = video_backend_init_shared(gfx, perf_query, bounding_box_new());
   if (!perf_query)
      ogl_gfx_destroy_caches();
   return is_up;
}

static void ogl_shutdown(void)
{
   video_backend_shutdown_shared();
   ogl_gfx_destroy_caches();
}

const struct video_backend g_ogl_backend = {
      VIDEO_BACKEND_OGL, "OGL", ogl_fill_info, ogl_init, ogl_shutdown};
