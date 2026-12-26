/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The Metal backend, on a device of its own and headless: it draws the game's frames and presents
 * none. */

#include "Common/MsgHandler.h"
#include "VideoBackends/Metal/MTLContext.h"
#include "VideoBackends/Metal/MTLGfx.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

/* What the backend has around VideoCommon's: nothing where there is none */
static void metal_free(void)
{
   mtl_gfx_destroy();
   mtl_context_destroy();
}

static bool metal_init(float backbuffer_scale)
{
   struct gfx_device *gfx;
   struct gfx_perf_query *perf_query;
   (void)backbuffer_scale;

   if (!mtl_context_create())
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "No Metal GPUs detected.");
      return false;
   }
   video_config_activate();
   if (mtl_gfx_create())
   {
      gfx        = gfx_device_new();
      perf_query = gfx_perf_query_new();
      if (video_backend_init_shared(gfx, perf_query, bounding_box_new()))
         return true;
   }
   metal_free();
   return false;
}

static void metal_shutdown(void)
{
   video_backend_shutdown_shared();
   metal_free();
   video_config_activate();
}

const struct video_backend g_metal_backend = {
      VIDEO_BACKEND_METAL, "Metal", mtl_fill_backend_info, metal_init, metal_shutdown};
