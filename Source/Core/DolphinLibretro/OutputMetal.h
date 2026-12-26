/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_OUTPUT_METAL_H
#define DOLPHIN_LIBRETRO_OUTPUT_METAL_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The Metal context is there: the backend comes up on the frontend's device and queue
 * (libretro_metal.h), with pictures at a scale of the frame the frontend was told of.
 *
 * The frontend draws from the texture a picture is in, on that queue, where command buffers run in
 * the order they are committed. Threaded, the GPU thread commits and publishes, and the frontend's
 * thread hands over (libretro_queue_t). */
bool libretro_metal_start(float scale);

RETRO_END_DECLS

#endif
