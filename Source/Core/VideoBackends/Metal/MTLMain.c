/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The Metal backend, which is brought up on the frontend's device and queue
 * (DolphinLibretro/OutputMetal.h) */

#include "VideoBackends/Metal/MTLContext.h"
#include "VideoBackends/Metal/MTLGfx.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoConfig.h"

static void metal_shutdown(void)
{
   video_backend_shutdown_shared();
   mtl_gfx_destroy();
   mtl_context_destroy();
   video_config_activate();
}

const struct video_backend g_metal_backend = {
      VIDEO_BACKEND_METAL, "Metal", mtl_fill_backend_info, NULL, metal_shutdown};
