/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* Shaders, vertex formats and pipelines, and what is made once and shared: depth and sampler
 * states, and the pipeline states of equal pipelines. */

#ifndef METAL_MTL_OBJECTS_H
#define METAL_MTL_OBJECTS_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <queues/mpsc_stack.h>

#include "VideoBackends/Metal/MTLContext.h"
#include "VideoCommon/GfxBackend.h"

struct mtl_shader
{
   struct gfx_shader base;
   id<MTLFunction>   function;
   /* the AIR it is made from, which a shader cache keeps, and the bytes in it */
   dispatch_data_t   air;
   const void       *bytes;
   size_t            size;
   /* the shared pipeline states made with it, which any thread adds to */
   mpsc_stack_t      pipelines;
};

/* A compute shader is its own pipeline */
struct mtl_compute_shader
{
   struct mtl_shader           shader;
   id<MTLComputePipelineState> state;
   /* a bit for each index it reads */
   uint32_t                    textures;
   uint32_t                    samplers;
   uint32_t                    buffers;
};

/* What a pipeline's two functions read, a bit for each index */
struct mtl_pipeline_uses
{
   uint32_t textures;
   uint32_t samplers;
   uint32_t vertex_buffers;
   uint32_t fragment_buffers;
};

struct mtl_pipeline
{
   struct gfx_pipeline        base;
   id<MTLRenderPipelineState> state;
   MTLPrimitiveType           primitive;
   MTLCullMode                cull;
   uint32_t                   depth_stencil;
   struct mtl_pipeline_uses   uses;
};

/* A depth state by what it does: whether it writes, and a CompareMode */
#define MTL_DEPTH_STENCIL(update, compare) ((uint32_t)(update) | ((uint32_t)(compare) << 1))
#define MTL_DEPTH_STENCIL_OFF              MTL_DEPTH_STENCIL(0, 7)
#define MTL_DEPTH_STENCILS                 16u

/* False when out of memory */
bool mtl_objects_create(void);
/* Once no pipeline is made any more */
void mtl_objects_destroy(void);

id<MTLDepthStencilState> mtl_depth_stencil(uint32_t depth_stencil);
/* Of a sampler state's first word (TM0_* of GfxState.h): the limits of its second one are set as
 * it is bound */
id<MTLSamplerState> mtl_sampler(uint32_t tm0);
/* Those there are go: the next ones are made again */
void mtl_samplers_clear(void);

/* create_shader_*, shader_*, create_vertex_format, vertex_format_delete, create_pipeline and
 * pipeline_delete */
void mtl_objects_fill_ops(struct gfx_backend_ops *ops);

#endif
