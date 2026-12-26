/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The Metal device, what it can do, and its formats. The backend is Objective-C without ARC: what
 * new and copy return, or is retained, is released by hand. */

#ifndef METAL_MTL_CONTEXT_H
#define METAL_MTL_CONTEXT_H

#include <Metal/Metal.h>

#include <stdint.h>

#include <boolean.h>

/* clang alone knows of ARC */
#if defined(__has_feature)
#if __has_feature(objc_arc)
#error The Metal backend counts references by hand: compile it without -fobjc-arc
#endif
#endif

struct mtl_context
{
   id<MTLDevice>       device;
   id<MTLCommandQueue> queue;
   /* Buffers are copied to the GPU, instead of read from the CPU's memory. On discrete GPUs this
    * tends to be faster where the copy runs beside the render before it: unless a game uses the
    * bounding box or reads textures back. */
   bool                manual_buffer_upload;
   /* simdgroup functions, for the bounding box's subgroup reduction */
   bool                subgroup_ops;
};

/* The one in use, empty without */
extern struct mtl_context g_mtl;

/* What the backend can do on the device the settings pick, into g_backend_info */
void mtl_fill_backend_info(void);
/* The same, with that device in use from here on; false when there is none */
bool mtl_context_create(void);
void mtl_context_destroy(void);

/* An enum gfx_texture_format's; MTLPixelFormatInvalid for one it has not */
MTLPixelFormat mtl_pixel_format(uint32_t format);

#endif
