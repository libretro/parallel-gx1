/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The Metal device and queue, which are the frontend's, what the device can do, its formats and the
 * form its shaders are in. The backend is Objective-C without ARC: what new and copy return, or is
 * retained, is released by hand. */

#ifndef METAL_MTL_CONTEXT_H
#define METAL_MTL_CONTEXT_H

#include <Metal/Metal.h>
#include <dispatch/dispatch.h>

#include <stdint.h>

#include <boolean.h>
#include <gfx/shaders/rslc.h>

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

/* What the backend can do, into g_backend_info: on the device in use, or before there is one on the
 * system's */
void mtl_fill_backend_info(void);
/* From here on that device and queue, which are kept, are in use, and what the device can do is
 * known */
void mtl_context_create(id<MTLDevice> device, id<MTLCommandQueue> queue);
void mtl_context_destroy(void);

/* Shaders are compiled to AIR, Metal's bitcode, by rslc: nothing is left to Metal's compiler but
 * the step from there to the GPU's code. For a compile to it: */
void mtl_air_opts(struct rslc_opts *opts, char *err, size_t err_cap);
/* The library that such bytes are, with the function main0; nil where Metal does not take them */
id<MTLLibrary> mtl_air_library(id<MTLDevice> device, dispatch_data_t air, NSError **error);

/* An enum gfx_texture_format's; MTLPixelFormatInvalid for one it has not */
MTLPixelFormat mtl_pixel_format(uint32_t format);

#endif
