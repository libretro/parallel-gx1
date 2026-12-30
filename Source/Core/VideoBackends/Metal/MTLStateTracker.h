/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The command buffers being recorded and their encoders, what is bound in them and what the next
 * draw wants bound, and the buffers what the CPU writes goes through. The video thread's. */

#ifndef METAL_MTL_STATE_TRACKER_H
#define METAL_MTL_STATE_TRACKER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#include "VideoBackends/Metal/MTLContext.h"
#include "VideoBackends/Metal/MTLProgress.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxRect.h"

struct mtl_compute_shader;
struct mtl_framebuffer;
struct mtl_pipeline;
struct mtl_texture;

enum mtl_upload_buffer
{
   MTL_UPLOAD_UNIFORM = 0,
   MTL_UPLOAD_VERTEX,
   MTL_UPLOAD_INDEX,
   MTL_UPLOAD_TEXELS,
   MTL_UPLOAD_BUFFERS
};

/* What an offset into a buffer is a multiple of; the least is what a copy to the GPU takes */
#define MTL_ALIGN_COPY    4u
#define MTL_ALIGN_OTHER   16u
#define MTL_ALIGN_UNIFORM 256u

/* Memory the CPU writes at cpu and the GPU reads in buffer at offset; cpu is NULL when out of
 * memory */
struct mtl_map
{
   mtl_buffer_t buffer;
   size_t       offset;
   void        *cpu;
};

/* links, which are to stay, are where the constants are; false when out of memory */
bool mtl_state_create(const struct gfx_links *links);
/* Ends what is recorded. Nothing below does anything after. */
void mtl_state_destroy(void);

/* The framebuffer drawn to, whose render pass starts with the next draw, or with these */
void mtl_state_set_framebuffer(struct mtl_framebuffer *framebuffer);
void mtl_state_begin_clear_pass(MTLClearColor color, float depth);
void mtl_state_begin_discard_pass(void);
/* Before anything that is not a draw or a dispatch is recorded in the command buffer */
void mtl_state_end_pass(void);

/* The one draws are recorded in, for blits after them; and one ahead of all of it, for textures
 * that are filled before any of it has them */
mtl_cmdbuf_t mtl_state_command_buffer(void);
mtl_blit_t mtl_state_texture_upload_encoder(void);

/* Sends what is recorded to the GPU, and waits until the last of it is done */
void mtl_state_flush(void);
void mtl_state_wait(void);
/* Nothing is recorded, and the GPU is done with all there was */
bool mtl_state_is_idle(void);
/* The CPU is about to wait for the GPU, so no copy of the next buffers would run beside a render:
 * they are read from the CPU's memory */
void mtl_state_cpu_waits(void);
/* What the GPU has finished, which completion handlers report without a lock */
mtl_progress_t *mtl_state_progress(void);

/* size bytes to upload a texture or the like from */
struct mtl_map mtl_state_allocate_for_texture(size_t size);
struct mtl_map mtl_state_allocate(enum mtl_upload_buffer which, size_t size, size_t align);
/* The same in two steps: room for size bytes, at *pos in the buffer, and then as many of them as
 * are used */
void *mtl_state_reserve(enum mtl_upload_buffer which, size_t size, size_t *pos);
struct mtl_map mtl_state_commit(enum mtl_upload_buffer which, size_t size, size_t align);

/* What the next draw or dispatch has */
void mtl_state_set_pipeline(const struct mtl_pipeline *pipeline);
void mtl_state_set_compute_shader(const struct mtl_compute_shader *shader);
void mtl_state_set_scissor(const struct gfx_rect *rect);
void mtl_state_set_viewport(const MTLViewport *viewport);
void mtl_state_set_texture(uint32_t index, struct mtl_texture *texture);
/* A compute shader's writable image */
void mtl_state_set_image(uint32_t index, struct mtl_texture *texture);
void mtl_state_unbind_texture(const struct mtl_texture *texture);
/* What is recorded in the command buffer has it, for whatever is no draw or dispatch; and whether
 * any of it has, or the next draw may */
void mtl_state_texture_used(struct mtl_texture *texture);
bool mtl_state_is_texture_used(const struct mtl_texture *texture);
void mtl_state_set_sampler(uint32_t index, const struct gfx_sampler_state *state);
/* They were all made again */
void mtl_state_reload_samplers(void);
/* VideoCommon's constants that changed go up with the next draw of the game's */
void mtl_state_update_constants(void);
/* The block the next draw's motion vectors are made with */
void mtl_state_set_motion_vectors(const struct mtl_map *map);
void mtl_state_set_utility_uniforms(const void *data, size_t size);
void mtl_state_set_texel_buffer(const struct mtl_map *map, size_t palette_offset);
void mtl_state_set_vertices(mtl_buffer_t vertices, mtl_buffer_t indices);
void mtl_state_set_bounding_box(mtl_buffer_t buffer, mtl_fence_t upload, mtl_fence_t download);
/* Draws that are often just before the game's in the same pass leave the pass its label */
void mtl_state_enable_labels(bool enable);

/* The samples that pass are counted for group (enum gfx_query_group) of query_id, or not */
void mtl_state_enable_query(uint32_t group, uint32_t query_id);
void mtl_state_disable_query(void);

void mtl_state_draw(uint32_t base_vertex, uint32_t num_vertices);
void mtl_state_draw_indexed(uint32_t base_index, uint32_t num_indices, uint32_t base_vertex);
void mtl_state_dispatch(MTLSize group_size, MTLSize groups);
/* Averages all of a multisampled texture into one's layer and level */
void mtl_state_resolve(mtl_texture_t src, mtl_texture_t dst, uint32_t layer, uint32_t level);

/* These go, and are not what is bound */
void mtl_state_forget_pipeline(const struct mtl_pipeline *pipeline);
void mtl_state_forget_compute_shader(const struct mtl_compute_shader *shader);
void mtl_state_forget_framebuffer(const struct mtl_framebuffer *framebuffer);

#endif
