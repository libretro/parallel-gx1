/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VertexManager.h"

#include <math.h>
#include <string.h>

#if defined(_M_X86_64)
#include <xmmintrin.h>
#elif defined(_M_ARM_64)
#include <arm_neon.h>
#endif

#include <compat/intrinsics.h>
#include <retro_miscellaneous.h>

#include "Common/BitUtils.h"
#include "Common/CommonFuncs.h"
#include "Common/Inline.h"
#include "Common/Logging/LogC.h"
#include "Common/Matrix.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CPUCull.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/GraphicsMods.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VRCamera.h"
#include "VideoCommon/VertexComponents.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/VideoEvents.h"
#include "VideoCommon/XFMemory.h"

/* As few draws as a command buffer may have when a readback is tried to be ahead of */
#define MIN_DRAWS_FOR_READBACK 10

#define NUM_TEXTURES 8

struct gfx_vertex_manager g_vertex_manager;

/* the shaders' block of the frame before's matrices is the upscaler's */
typedef char motion_rows_match[(UPSCALER_PREV_ROWS == MV_BLOCK_ROWS
                                     && UPSCALER_PREV_SHORT_ROWS == MV_BLOCK_SHORT_ROWS) ?
            1 :
            -1];

/* What a GX primitive is drawn as, without primitive restart and with it */
static const u8 s_primitive_types[2][8] = {{PRIMITIVE_TYPE_TRIANGLES,      /* PRIM_QUADS */
                                                 PRIMITIVE_TYPE_TRIANGLES, /* PRIM_QUADS_2 */
                                                 PRIMITIVE_TYPE_TRIANGLES, /* PRIM_TRIANGLES */
                                                 PRIMITIVE_TYPE_TRIANGLES, /* PRIM_TRIANGLE_STRIP */
                                                 PRIMITIVE_TYPE_TRIANGLES, /* PRIM_TRIANGLE_FAN */
                                                 PRIMITIVE_TYPE_LINES,     /* PRIM_LINES */
                                                 PRIMITIVE_TYPE_LINES,     /* PRIM_LINE_STRIP */
                                                 PRIMITIVE_TYPE_POINTS},   /* PRIM_POINTS */
      {PRIMITIVE_TYPE_TRIANGLE_STRIP, PRIMITIVE_TYPE_TRIANGLE_STRIP, PRIMITIVE_TYPE_TRIANGLE_STRIP,
            PRIMITIVE_TYPE_TRIANGLE_STRIP, PRIMITIVE_TYPE_TRIANGLE_STRIP, PRIMITIVE_TYPE_LINES,
            PRIMITIVE_TYPE_LINES, PRIMITIVE_TYPE_POINTS}};

static void on_frame_end(void *user, void *data);

static void on_after_present(void *user, void *data)
{
   (void)user;
   g_vertex_manager.ticks_elapsed = ((const struct present_info *)data)->emulated_timestamp;
}

/* The indices' functions are for the backend and the vertex shaders there are */
void vertex_manager_on_config_change(void)
{
   index_generator_init(&g_vertex_manager.indices, g_backend_info.bSupportsPrimitiveRestart,
         video_config_vs_line_point_expand(&g_Config));
   vertex_manager_uids_changed();
}

bool vertex_manager_init(void)
{
   struct gfx_vertex_manager *const vm = &g_vertex_manager;
   memset(vm, 0, sizeof(*vm));
   vm->created = true;
   vm->is_flushed = true;
   vm->pipeline_config_changed = true;
   vm->uids_changed = true;
   vm->rasterization_state_changed = true;
   vm->depth_state_changed = true;
   vm->blending_state_changed = true;
   vm->texel_upload_waits = true;
   vm->primitive_type = PRIMITIVE_TYPE_POINTS;
   vm->cpu_vertices = (u8 *)common_allocate_memory_pages(VERTEX_MANAGER_MAX_VERTEX_BYTES);
   vm->cpu_indices = (u16 *)common_allocate_memory_pages(VERTEX_MANAGER_MAX_INDICES * sizeof(u16));
   return vm->cpu_vertices && vm->cpu_indices && g_gfx_ops->vertex_manager_initialize(vm);
}

bool vertex_manager_default_initialize(struct gfx_vertex_manager *self)
{
   video_events_t *const events = video_events_get();
   event_hook_register(&self->frame_end_hook, &events->after_frame_event, on_frame_end, NULL);
   event_hook_register(
         &self->after_present_hook, &events->after_present_event, on_after_present, NULL);
   vertex_manager_on_config_change();
   cpu_cull_init();
   return true;
}

void vertex_manager_free(void)
{
   if (g_vertex_manager.created)
      g_gfx_ops->vertex_manager_delete(&g_vertex_manager);
}

void vertex_manager_default_delete(struct gfx_vertex_manager *self)
{
   event_hook_remove(&self->after_present_hook);
   event_hook_remove(&self->frame_end_hook);
   if (self->cpu_vertices)
      common_free_memory_pages(self->cpu_vertices, VERTEX_MANAGER_MAX_VERTEX_BYTES);
   if (self->cpu_indices)
      common_free_memory_pages(self->cpu_indices, VERTEX_MANAGER_MAX_INDICES * sizeof(u16));
   self->cpu_vertices = NULL;
   self->cpu_indices = NULL;
   cpu_cull_free();
   self->created = false;
}

/* The vertices there is still room for in the indices left, each at most six */
static u32 vertices_for_indices(const struct gfx_vertex_manager *vm, u32 primitive, u32 left)
{
   const bool restart = g_backend_info.bSupportsPrimitiveRestart;
   if (primitive >= PRIM_LINES && vm->indices.vs_expand)
   {
      const u32 quads = restart ? left / 5 : left / 6;
      if (primitive == PRIM_LINES)
         return quads * 2;
      return primitive == PRIM_LINE_STRIP ? quads + 1 : quads;
   }
   switch (primitive)
   {
      case PRIM_QUADS:
      case PRIM_QUADS_2:
         return restart ? left / 5 * 4 : left / 6 * 4;
      case PRIM_TRIANGLES:
         return restart ? left / 4 * 3 : left;
      case PRIM_TRIANGLE_STRIP:
         return restart ? left - 1 : left / 3 + 2;
      case PRIM_TRIANGLE_FAN:
         return restart ? left / 6 * 4 + 1 : left / 3 + 2;
      case PRIM_LINE_STRIP:
         return left / 2 + 1;
      default: /* lines and points */
         return left;
   }
}

/* Whether count vertices more, of so many bytes, fit the batch */
static INLINE bool has_room(
      const struct gfx_vertex_manager *vm, u32 primitive, u32 count, u32 bytes)
{
   const u32 left = VERTEX_MANAGER_MAX_INDICES - index_generator_index_len(&vm->indices);
   if (bytes > (u32)(vm->end - vm->cur))
      return false;
   /* far from every limit: the fewest vertices an index tells apart, those of lines and points the
    * vertex shader expands */
   if (COMMON_LIKELY(vm->indices.base_index + count <= 0x3fff && count * 6 <= left))
      return true;
   return count <= index_generator_remaining(&vm->indices, primitive)
         && count <= vertices_for_indices(vm, primitive, left);
}

/* A command has more than a batch holds, in a few rare cases, such as very many lines with the
 * vertex shader expanding them. To draw it, it would have to be split, or have larger indices. */
static void too_large_for_batch(u32 primitive, u32 count, u32 bytes)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
             "An error occurred.\n\nA GX primitive (%u) of %u vertices and %u bytes does not fit "
             "a batch.\n\nIgnore and continue?",
             primitive, count, bytes))
      Crash();
}

struct gfx_data_reader vertex_manager_default_prepare_for_additional_data(
      struct gfx_vertex_manager *self, uint32_t primitive, uint32_t count, uint32_t stride,
      bool cullall)
{
   struct gfx_data_reader out;
   /* The SSE vertex loader can write up to 4 bytes past the end */
   const u32 bytes = count * stride + 4;
   const PrimitiveType type =
         s_primitive_types[g_backend_info.bSupportsPrimitiveRestart ? 1 : 0][primitive & 7];

   /* The buffer is shared: pokes of the EFB cannot be drawn while a batch is gathered */
   fbm_flush_pokes();

   if (COMMON_UNLIKELY(self->primitive_type != type))
   {
      /* Different kinds of primitives are different batches, and points and lines are culled in
       * other ways */
      vertex_manager_flush();
      self->primitive_type = type;
      self->rasterization_state_changed = true;
      self->uids_changed = true;
   }
   else if (COMMON_UNLIKELY(!self->is_flushed && !has_room(self, primitive, count, bytes)))
      vertex_manager_draw_batch();

   self->cull_all = cullall;

   if (COMMON_UNLIKELY(self->is_flushed))
   {
      if (cullall)
      {
         /* This does not go to the GPU */
         self->base = self->cpu_vertices;
         self->cur = self->cpu_vertices;
         self->end = self->cpu_vertices + VERTEX_MANAGER_MAX_VERTEX_BYTES;
         index_generator_start(&self->indices, self->cpu_indices);
      }
      else
         g_gfx_ops->reset_buffer(self, stride);
      self->is_flushed = false;
      if (COMMON_UNLIKELY(!has_room(self, primitive, count, bytes)))
         too_large_for_batch(primitive, count, bytes);
   }

   out.buffer = self->cur;
   out.end = self->end;
   return out;
}

u8 *vertex_manager_disable_cull_all(u32 stride)
{
   if (g_vertex_manager.cull_all)
   {
      g_vertex_manager.cull_all = false;
      g_gfx_ops->reset_buffer(&g_vertex_manager, stride);
   }
   return g_vertex_manager.cur;
}

void vertex_manager_take_statistics(struct flush_statistics *statistics)
{
   *statistics = g_vertex_manager.statistics;
   memset(&g_vertex_manager.statistics, 0, sizeof(g_vertex_manager.statistics));
}

void vertex_manager_default_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   (void)vertex_stride;
   self->base = self->cpu_vertices;
   self->cur = self->cpu_vertices;
   self->end = self->cpu_vertices + VERTEX_MANAGER_MAX_VERTEX_BYTES;
   index_generator_start(&self->indices, self->cpu_indices);
}

void vertex_manager_default_draw_current_batch(struct gfx_vertex_manager *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex)
{
   (void)self;
   gfx_draw_indexed(base_index, num_indices, base_vertex);
}

void gfx_vertex_manager_set_buffer(
      struct gfx_vertex_manager *self, uint8_t *base, uint8_t *cur, uint8_t *end, uint16_t *indices)
{
   self->base = base;
   self->cur = cur;
   self->end = end;
   index_generator_start(&self->indices, indices);
}

bool gfx_vertex_manager_waits(const struct gfx_vertex_manager *self)
{
   return self->texel_upload_waits;
}

void gfx_vertex_manager_invalidate_constants(void)
{
   core_system_t *const system = core_system_instance();
   core_system_vertex_shader_manager(system)->dirty = true;
   core_system_geometry_shader_manager(system)->dirty = true;
   core_system_pixel_shader_manager(system)->dirty = true;
}

void vertex_manager_upload_utility_vertices(const void *vertices, u32 stride, u32 num_vertices,
      const u16 *indices, u32 num_indices, u32 *out_base_vertex, u32 *out_base_index)
{
   struct gfx_vertex_manager *const vm = &g_vertex_manager;

   /* The game's batch comes first, as they share the buffers */
   if (!vm->is_flushed)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Utility drawing with a batch gathered");

   g_gfx_ops->reset_buffer(vm, stride ? stride : 1);
   if (vertices)
   {
      const u32 size = stride * num_vertices;
      memcpy(vm->cur, vertices, size);
      vm->cur += size;
   }
   if (indices)
      index_generator_add_external(&vm->indices, indices, num_indices, num_vertices);
   g_gfx_ops->commit_buffer(vm, num_vertices, stride, num_indices, out_base_vertex, out_base_index);
}

/* A bit for each texture the TEV stages read */
static u32 used_textures(void)
{
   const u32 num_stages = bpmem.genMode.numtevstages + 1u;
   u32 used = 0;
   u32 i;
   for (i = 0; i < num_stages; i++)
   {
      if (tev_order_enable(bpmem.tevorders[i / 2], i & 1))
         used |= COMMON_BIT(tev_order_texmap(bpmem.tevorders[i / 2], i & 1));
   }
   if (bpmem.genMode.numindstages > 0)
   {
      for (i = 0; i < num_stages; i++)
      {
         if (tev_indirect_is_active(bpmem.tevind[i])
               && bpmem.tevind[i].bt < bpmem.genMode.numindstages)
            used |= COMMON_BIT(iref_texmap(bpmem.tevindref, bpmem.tevind[i].bt));
      }
   }
   return used;
}

/* Due to the BT.601 standard which the GameCube is based on being a compromise between PAL and
 * NTSC, neither standard gets square pixels. They are each off by ~9% in opposite directions.
 * Just in case any game decides to take this into account, both tests have a large amount of
 * slop. */
static void count_projection(struct gfx_vertex_manager *vm)
{
   /* A projection whose aspect ratio is the viewport's times about 16:9 / 4:3 is anamorphic, about
    * 1 normal (a GameINI can override both). Cheats that change the aspect ratio to natively
    * unsupported ones won't be recognized here. */
   const float *const projection = xfmem.projection.rawProjection;
   const float projection_ar = projection[2] / projection[0];
   const float viewport_ar = xfmem.viewport.wd / xfmem.viewport.ht;
   const float ratio = fabsf(projection_ar / viewport_ar);
   const float slop = g_ActiveConfig.widescreen_heuristic_aspect_ratio_slop;
   const u32 num_indices = index_generator_index_len(&vm->indices);
   struct projection_counts *const counts = xfmem.projection.type == PROJECTION_TYPE_PERSPECTIVE ?
         &vm->statistics.perspective :
         &vm->statistics.orthographic;
   if (fabsf(ratio - g_ActiveConfig.widescreen_heuristic_widescreen_ratio) < slop)
      counts->anamorphic_vertices += num_indices;
   else if (fabsf(ratio - g_ActiveConfig.widescreen_heuristic_standard_ratio) < slop)
      counts->normal_vertices += num_indices;
}

/* A vector the vertices lack goes to the vertex shader as the last there was */
static void use_cached_vector(vertex_shader_manager_t *vsm, float *constant, float *cached)
{
   /* of 3 floats: what the loader stored with them is not looked at, nor written to before the
    * vector is read, which would be waited for */
   if (memcmp(constant, cached, 3 * sizeof(float)) || constant[3] != 0.0f)
   {
      memcpy(constant, cached, 3 * sizeof(float));
      constant[3] = 0.0f;
      vsm->dirty = true;
   }
}

static void use_cached_normals(vertex_shader_manager_t *vsm, const struct gfx_vertex_decl *decl)
{
   if (decl->normals[1].enable)
      return;
   use_cached_vector(vsm, vsm->constants.cached_tangent, vlm_tangent_cache);
   use_cached_vector(vsm, vsm->constants.cached_binormal, vlm_binormal_cache);
   if (!decl->normals[0].enable)
      use_cached_vector(vsm, vsm->constants.cached_normal, vlm_normal_cache);
}

/* A value of each of a triangle's vertices */
#if defined(_M_X86_64)
typedef __m128 lanes_t;
/* the last one twice, for the fourth lane to have nothing that the others do not */
#define LANES_SET(a, b, c) _mm_setr_ps(a, b, c, c)
#define LANES_SPLAT(a)     _mm_set1_ps(a)
#define LANES_ADD(a, b)    _mm_add_ps(a, b)
#define LANES_SUB(a, b)    _mm_sub_ps(a, b)
#define LANES_MUL(a, b)    _mm_mul_ps(a, b)
#define LANES_DIV(a, b)    _mm_div_ps(a, b)
/* whether each of a is more than that of b */
#define LANES_OVER(a, b)   (_mm_movemask_ps(_mm_cmpgt_ps(a, b)) == 15)
#define LANES_STORE(to, a) _mm_storeu_ps(to, a)
#elif defined(_M_ARM_64)
typedef float32x4_t lanes_t;
static INLINE lanes_t lanes_set(float a, float b, float c)
{
   lanes_t lanes = vdupq_n_f32(c);
   lanes = vsetq_lane_f32(a, lanes, 0);
   return vsetq_lane_f32(b, lanes, 1);
}
#define LANES_SET(a, b, c) lanes_set(a, b, c)
#define LANES_SPLAT(a)     vdupq_n_f32(a)
#define LANES_ADD(a, b)    vaddq_f32(a, b)
#define LANES_SUB(a, b)    vsubq_f32(a, b)
#define LANES_MUL(a, b)    vmulq_f32(a, b)
#define LANES_DIV(a, b)    vdivq_f32(a, b)
#define LANES_OVER(a, b)   (vminvq_u32(vcgtq_f32(a, b)) != 0)
#define LANES_STORE(to, a) vst1q_f32(to, a)
#else
typedef struct
{
   float v[3];
} lanes_t;
static INLINE lanes_t lanes_set(float a, float b, float c)
{
   lanes_t lanes;
   lanes.v[0] = a;
   lanes.v[1] = b;
   lanes.v[2] = c;
   return lanes;
}
#define LANES_OPERATION(name, op) \
   static INLINE lanes_t name(lanes_t a, lanes_t b) \
   { \
      return lanes_set(a.v[0] op b.v[0], a.v[1] op b.v[1], a.v[2] op b.v[2]); \
   }
LANES_OPERATION(lanes_add, +)
LANES_OPERATION(lanes_sub, -)
LANES_OPERATION(lanes_mul, *)
LANES_OPERATION(lanes_div, /)
static INLINE bool lanes_over(lanes_t a, lanes_t b)
{
   return a.v[0] > b.v[0] && a.v[1] > b.v[1] && a.v[2] > b.v[2];
}
#define LANES_SET(a, b, c) lanes_set(a, b, c)
#define LANES_SPLAT(a)     lanes_set(a, a, a)
#define LANES_ADD(a, b)    lanes_add(a, b)
#define LANES_SUB(a, b)    lanes_sub(a, b)
#define LANES_MUL(a, b)    lanes_mul(a, b)
#define LANES_DIV(a, b)    lanes_div(a, b)
#define LANES_OVER(a, b)   lanes_over(a, b)
#define LANES_STORE(to, a) memcpy(to, (a).v, sizeof((a).v))
#endif

/* A row of a matrix by the positions: @row has a value for each vertex */
static INLINE lanes_t transform_row(const lanes_t *position, const lanes_t *row)
{
   return LANES_ADD(LANES_ADD(LANES_ADD(LANES_MUL(position[0], row[0]),
         LANES_MUL(position[1], row[1])), LANES_MUL(position[2], row[2])), row[3]);
}

/* The last triangle's x, y, z and w in clip space, by the projection vsm_set_constants last
 * loaded */
static INLINE void transform_last_triangle(
      const vertex_shader_manager_t *vsm, const struct gfx_vertex_decl *decl, lanes_t *clip)
{
   const float *const v0 = vlm_position_cache[2];
   const float *const v1 = vlm_position_cache[1];
   const float *const v2 = vlm_position_cache[0];
   lanes_t position[3], world[3], row[4];
   u32 i, j;

   position[0] = LANES_SET(v0[0], v1[0], v2[0]);
   position[1] = LANES_SET(v0[1], v1[1], v2[1]);
   position[2] = decl->position.components == 2 ? LANES_SPLAT(0.0f)
                                                : LANES_SET(v0[2], v1[2], v2[2]);

   if (decl->posmtx.enable)
   {
      const float *const m0 = &xfmem.posMatrices[(vlm_position_matrix_index_cache[2] & 0x3f) * 4];
      const float *const m1 = &xfmem.posMatrices[(vlm_position_matrix_index_cache[1] & 0x3f) * 4];
      const float *const m2 = &xfmem.posMatrices[(vlm_position_matrix_index_cache[0] & 0x3f) * 4];
      for (i = 0; i < 3; i++)
      {
         for (j = 0; j < 4; j++)
            row[j] = LANES_SET(m0[i * 4 + j], m1[i * 4 + j], m2[i * 4 + j]);
         world[i] = transform_row(position, row);
      }
   }
   else
   {
      const u32 index = g_main_cp_state.matrix_index_a.PosNormalMtxIdx;
      const float *const matrix = &xfmem.posMatrices[(index & 0x3f) * 4];
      for (i = 0; i < 3; i++)
      {
         for (j = 0; j < 4; j++)
            row[j] = LANES_SPLAT(matrix[i * 4 + j]);
         world[i] = transform_row(position, row);
      }
   }

   for (i = 0; i < 4; i++)
   {
      for (j = 0; j < 4; j++)
         row[j] = LANES_SPLAT(vsm->projection_matrix[i * 4 + j]);
      clip[i] = transform_row(world, row);
   }
}

/* The depth slope of the last triangle, for a batch after this one with zfreeze: its vertices
 * transformed here */
static void calculate_zslope(struct gfx_vertex_manager *vm, const vertex_shader_manager_t *vsm,
      const struct gfx_vertex_decl *decl)
{
   const float view_x = xfmem.viewport.xOrig - bpmem.scissorOffset.x * 2;
   const float view_y = xfmem.viewport.yOrig - bpmem.scissorOffset.y * 2;
   const u32 vertices = index_generator_num_verts(&vm->indices);
   lanes_t clip[4];
   lanes_t inv_w;
   float x[4], y[4], z[4];

   if (vm->primitive_type != PRIMITIVE_TYPE_TRIANGLES
         && vm->primitive_type != PRIMITIVE_TYPE_TRIANGLE_STRIP)
      return;

   /* a triangle, at least: the buffers start before the batch */
   if (vertices < 3)
      return;

   transform_last_triangle(vsm, decl, clip);

   /* One all of which is past the same side of what is seen is dropped before it gets a slope, as
    * in the software renderer. After others of the batch the last one of them that is seen has it
    * then, which isn't kept: this one is likelier to lie as that does than an earlier batch. */
   if (vertices == 3)
   {
      const lanes_t zero = LANES_SPLAT(0.0f);
      const lanes_t minus_w = LANES_SUB(zero, clip[3]);
      if (LANES_OVER(clip[0], clip[3]) || LANES_OVER(minus_w, clip[0])
            || LANES_OVER(clip[1], clip[3]) || LANES_OVER(minus_w, clip[1])
            || LANES_OVER(clip[2], zero) || LANES_OVER(minus_w, clip[2]))
         return;
   }

   /* to the screen */
   inv_w = LANES_DIV(LANES_SPLAT(1.0f), clip[3]);
   LANES_STORE(x, LANES_ADD(LANES_MUL(LANES_MUL(clip[0], inv_w), LANES_SPLAT(xfmem.viewport.wd)),
         LANES_SPLAT(view_x)));
   LANES_STORE(y, LANES_ADD(LANES_MUL(LANES_MUL(clip[1], inv_w), LANES_SPLAT(xfmem.viewport.ht)),
         LANES_SPLAT(view_y)));
   LANES_STORE(z, LANES_ADD(LANES_MUL(LANES_MUL(clip[2], inv_w),
         LANES_SPLAT(xfmem.viewport.zRange)), LANES_SPLAT(xfmem.viewport.farZ)));

   {
      const float dx31 = x[2] - x[0];
      const float dx12 = x[0] - x[1];
      const float dy12 = y[0] - y[1];
      const float dy31 = y[2] - y[0];

      const float df31 = z[2] - z[0];
      const float df21 = z[1] - z[0];
      const float a = df31 * -dy12 - df21 * dy31;
      const float b = dx31 * df21 + dx12 * df31;
      const float c = -dx12 * dy31 - dx31 * -dy12;

      /* a degenerate one has none */
      if (c == 0)
         return;

      vm->zslope.dfdx = -a / c;
      vm->zslope.dfdy = -b / c;
      vm->zslope.f0 = z[0] - (x[0] * vm->zslope.dfdx + y[0] * vm->zslope.dfdy);
      vm->zslope.dirty = true;
   }
}

/* The shaders' part of the uids, from registers of which any may have changed */
static void update_shader_uids(struct gfx_vertex_manager *vm)
{
   struct gx_pipeline_uid *const uid = &vm->pipeline_uid;
   struct gx_uber_pipeline_uid *const uber = &vm->uber_pipeline_uid;
   struct vertex_shader_uid_data vs_uid;
   struct pixel_shader_uid_data ps_uid;
   struct geometry_shader_uid_data gs_uid;

   memset(&vs_uid, 0, sizeof(vs_uid));
   vertex_shader_uid_get(&vs_uid, vlm_current_components);
   if (memcmp(&vs_uid, &uid->vs_uid, sizeof(vs_uid)))
   {
      memcpy(&uid->vs_uid, &vs_uid, sizeof(vs_uid));
      uber_vertex_shader_uid_get(&uber->vs_uid);
      vm->pipeline_config_changed = true;
   }

   memset(&ps_uid, 0, sizeof(ps_uid));
   pixel_shader_uid_get(&ps_uid, vm->uids_bounding_box);
   if (memcmp(&ps_uid, &uid->ps_uid, sizeof(ps_uid)))
   {
      memcpy(&uid->ps_uid, &ps_uid, sizeof(ps_uid));
      uber_pixel_shader_uid_get(&uber->ps_uid, vm->uids_bounding_box);
      vm->pipeline_config_changed = true;
   }

   memset(&gs_uid, 0, sizeof(gs_uid));
   geometry_shader_uid_get(&gs_uid, vm->primitive_type);
   if (memcmp(&gs_uid, &uid->gs_uid, sizeof(gs_uid)))
   {
      memcpy(&uid->gs_uid, &gs_uid, sizeof(gs_uid));
      memcpy(&uber->gs_uid, &gs_uid, sizeof(gs_uid));
      vm->pipeline_config_changed = true;
   }
}

/* Makes the uids of the pipelines from what is set up now */
static void update_pipeline_uids(struct gfx_vertex_manager *vm)
{
   struct gx_pipeline_uid *const uid = &vm->pipeline_uid;
   struct gx_uber_pipeline_uid *const uber = &vm->uber_pipeline_uid;
   struct gfx_vertex_format *const vertex_format = vlm_get_current_vertex_format();
   const bool bounding_box = g_bounding_box->active;
   if (vertex_format != uid->vertex_format)
   {
      uid->vertex_format = vertex_format;
      uber->vertex_format = vlm_get_uber_vertex_format(&vertex_format->decl);
      vm->pipeline_config_changed = true;
   }

   if (vm->uids_changed || vm->uids_bounding_box != bounding_box)
   {
      vm->uids_changed = false;
      vm->uids_bounding_box = bounding_box;
      update_shader_uids(vm);
   }

   if (vm->rasterization_state_changed)
   {
      const RasterizationState state = rasterization_state_from_bp(&bpmem, vm->primitive_type);
      vm->rasterization_state_changed = false;
      if (state.hex != uid->rasterization_state.hex)
      {
         uid->rasterization_state = state;
         uber->rasterization_state = state;
         vm->pipeline_config_changed = true;
      }
   }

   if (vm->depth_state_changed)
   {
      const DepthState state = depth_state_from_bp(&bpmem);
      vm->depth_state_changed = false;
      if (state.hex != uid->depth_state.hex)
      {
         uid->depth_state = state;
         uber->depth_state = state;
         vm->pipeline_config_changed = true;
      }
   }

   if (vm->blending_state_changed)
   {
      const BlendingState state = blending_state_from_bp(&bpmem);
      vm->blending_state_changed = false;
      psm_set_blending_state(core_system_pixel_shader_manager(core_system_instance()), state);
      if (state.hex != uid->blending_state.hex)
      {
         uid->blending_state = state;
         uber->blending_state = state;
         vm->pipeline_config_changed = true;
      }
   }
}

/* The pipeline for them, NULL where there is none to draw with */
static void update_pipeline(struct gfx_vertex_manager *vm)
{
   const shader_compilation_mode_t mode = g_ActiveConfig.iShaderCompilationMode;

   vm->pipeline = NULL;
   vm->pipeline_config_changed = false;

   if (mode == SHADER_COMPILATION_SYNCHRONOUS_UBERSHADERS)
   {
      vm->pipeline = shader_cache_uber_pipeline(&vm->uber_pipeline_uid, &vm->draw_state);
      return;
   }

   /* Without threads to build on, asking for the pipeline in the background would build it on the
    * spot, then an ubershader one besides */
   if (mode == SHADER_COMPILATION_SYNCHRONOUS || !shader_cache_can_compile_in_background())
   {
      vm->pipeline = shader_cache_pipeline(&vm->pipeline_uid, &vm->draw_state);
      return;
   }

   {
      const struct gfx_pipeline *pipeline = NULL;
      const bool built = shader_cache_pipeline_async(&vm->pipeline_uid, &vm->draw_state, &pipeline);
      if (built && (!pipeline || gfx_pipeline_is_ready(pipeline)))
      {
         vm->pipeline = pipeline;
         return;
      }
      /* built and still compiling on the driver's threads: asked again next draw, until it is
       * ready */
      if (built)
         vm->pipeline_config_changed = true;
   }

   if (mode == SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS)
      vm->pipeline = shader_cache_uber_pipeline(&vm->uber_pipeline_uid, &vm->draw_state);
   else
   {
      /* Asked again next draw: where no register changes between frames, the object would never be
       * drawn, even when the shader is ready */
      vm->pipeline_config_changed = true;
   }
}

/* What the pipeline reads of the constants; an ubershader may read all of them */
static void update_constant_reads(const struct gfx_vertex_manager *vm)
{
   struct gfx_constant_spans vertex;
   struct gfx_constant_spans pixel;
   if (vm->pipeline->config.usage != GFX_PIPELINE_GX)
   {
      gfx_set_constant_reads(NULL, NULL);
      return;
   }
   vertex_shader_constant_reads(&vm->pipeline_uid.vs_uid, &vertex);
   pixel_shader_constant_reads(&pixel);
   gfx_set_constant_reads(&vertex, &pixel);
}

/* The draw's motion vector block: the viewport's scale and this frame's jitter, and for a GX
 * pipeline's specialized shaders (gx) the frame before's matrices of the draw it matches */
static void upload_motion_vectors(
      struct gfx_vertex_manager *vm, const VertexShaderConstants *c, bool gx)
{
   const bool indices = gx && (c->components & VB_HAS_POSMTXIDX) != 0;
   const u32 size = 16 * (1 + (indices ? MV_BLOCK_ROWS : MV_BLOCK_SHORT_ROWS));
   float(*const block)[4] = g_gfx_ops->map_motion_vectors(vm, size);
   float jitter_x, jitter_y;
   if (!block)
      return;

   /* mv_scale: half the viewport in pixels, y down */
   block[0][0] = 0.5f * fabsf(fbm_scale_xf(2.f * xfmem.viewport.wd));
   block[0][1] = -0.5f * fabsf(fbm_scale_xf(2.f * xfmem.viewport.ht));
   /* the jitter, in clip space: a pixel is 1 / mv_scale */
   upscaler_jitter(&jitter_x, &jitter_y);
   block[0][2] = block[0][0] != 0.0f ? jitter_x / block[0][0] : 0.0f;
   block[0][3] = block[0][1] != 0.0f ? jitter_y / block[0][1] : 0.0f;

   /* mv_prev: the matrices of the frame before's draw sent alike, written in place (the
    * ubershaders read none) */
   if (gx)
   {
      u32 words[7];
      words[0] = c->components;
      words[1] = vm->primitive_type;
      words[2] = index_generator_num_verts(&vm->indices);
      words[3] = index_generator_index_len(&vm->indices);
      words[4] = g_main_cp_state.matrix_index_a.PosNormalMtxIdx;
      words[5] = bpmem.genMode.numtexgens != 0 ? tex_unit(&bpmem.tex, 0)->texImage3.image_base : 0u;
      words[6] = bpmem.genMode.numtevstages;
      upscaler_match(upscaler_signature(words, 7), &c->projection[0][0], &c->posnormalmatrix[0][0],
            indices ? &c->transformmatrices[0][0] : NULL, block + 1);
   }
   g_gfx_ops->commit_motion_vectors(vm, size);
}

static void draw_with_pipeline(struct gfx_vertex_manager *vm, core_system_t *system)
{
   const struct gfx_pipeline *const pipeline = vm->pipeline;
   const u32 num_indices = index_generator_index_len(&vm->indices);
   u32 base_vertex, base_index;

   /* Nothing else changes the constants from here on */
   gsm_set_constants(core_system_geometry_shader_manager(system), vm->primitive_type);
   psm_set_constants(core_system_pixel_shader_manager(system));
   g_gfx_ops->upload_uniforms(vm);
   /* the draw's motion vectors (a GX pipeline's specialized shaders) and jitter (the
    * ubershaders') */
   if (FB_MOTION(pipeline->config.framebuffer) && pipeline->config.usage != GFX_PIPELINE_UTILITY)
      upload_motion_vectors(vm, &core_system_vertex_shader_manager(system)->constants,
            pipeline->config.usage == GFX_PIPELINE_GX);

   gfx_set_pipeline(pipeline);
   if (g_backend_info.uDrawStateRasterizationBits | g_backend_info.uDrawStateDepthBits
         | g_backend_info.uDrawStateBlendingBits)
      gfx_set_draw_state(
            vm->draw_state.rasterization, vm->draw_state.depth, vm->draw_state.blending);

   g_gfx_ops->commit_buffer(vm, index_generator_num_verts(&vm->indices),
         vlm_get_current_vertex_format()->decl.stride, num_indices, &base_vertex, &base_index);

   /* The vertex shader's point and line expansion puts the vertex id at gl_VertexID << 2, and the
    * base vertex has to match. (On D3D the shader adds this after shifting right.) */
   if (g_backend_info.api_type != API_TYPE_D3D && video_config_vs_line_point_expand(&g_ActiveConfig)
         && (vm->primitive_type == PRIMITIVE_TYPE_POINTS
               || vm->primitive_type == PRIMITIVE_TYPE_LINES))
      base_vertex <<= 2;

   /* What the game wrote to the bounding box goes first, and before a query is open: it is no part
    * of a render pass, which the query is within */
   if (g_bounding_box->active && g_ActiveConfig.bBBoxEnable && g_backend_info.bSupportsBBox)
      bounding_box_flush();

   if (g_ActiveConfig.bPerfQueriesEnable)
   {
      const u32 group = bpmem.zcontrol.early_ztest ? GFX_QUERY_GROUP_ZCOMP_ZCOMPLOC :
                                                     GFX_QUERY_GROUP_ZCOMP;
      gfx_enable_query(group);
      g_gfx_ops->draw_current_batch(vm, base_index, num_indices, base_vertex);
      gfx_disable_query(group);
   }
   else
      g_gfx_ops->draw_current_batch(vm, base_index, num_indices, base_vertex);
}

static void kick_command_buffer(struct gfx_vertex_manager *vm)
{
   gfx_flush();
   vm->unflushed_efb_copy = false;
   vm->last_efb_copy_draw_counter = vm->draw_counter;
}

static void after_draw(struct gfx_vertex_manager *vm)
{
   const u32 draw = ++vm->draw_counter;

   /* A copy of the EFB that was too close to the one before it is not forgotten until the next
    * one, which might not be for a long time */
   if (vm->unflushed_efb_copy && draw - vm->last_efb_copy_draw_counter > MIN_DRAWS_FOR_READBACK)
      kick_command_buffer(vm);

   /* The kicks rise, as the draws do: only the next one can be this draw's */
   while (vm->next_kick < vm->num_kicks && vm->kicks[vm->next_kick] < draw)
      vm->next_kick++;
   if (vm->next_kick < vm->num_kicks && vm->kicks[vm->next_kick] == draw)
   {
      vm->next_kick++;
      kick_command_buffer(vm);
   }
}

void vertex_manager_draw_batch(void)
{
   struct gfx_vertex_manager *const vm = &g_vertex_manager;
   core_system_t *const system = core_system_instance();
   vertex_shader_manager_t *vsm;
   pixel_shader_manager_t *psm;
   const struct gfx_vertex_decl *decl;
   u32 textures;
   bool textured = false;
   bool samples_copy = false;
   SamplerState samplers[NUM_TEXTURES];
   /* the names the bound cache entries hold, lent: they stay bound until texture_cache_bind */
   const char *names[NUM_TEXTURES];
   u32 num_names = 0;

   if (vm->is_flushed)
      return;
   vm->is_flushed = true;

   if (xfmem.numTexGen.numTexGens != bpmem.genMode.numtexgens
         || xfmem.numChan.numColorChans != bpmem.genMode.numcolchans)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Mismatched configuration between XF and BP stages - %u/%u texgens, %u/%u colors. "
            "Skipping draw. Please report on the issue tracker.",
            xfmem.numTexGen.numTexGens, bpmem.genMode.numtexgens, xfmem.numChan.numColorChans,
            bpmem.genMode.numcolchans);
      return;
   }

   /* the heuristic of anamorphic widescreen is for GameCube games: a Wii has a setting */
   if (!core_system_is_wii())
      count_projection(vm);

   vsm = core_system_vertex_shader_manager(system);
   psm = core_system_pixel_shader_manager(system);
   decl = &vlm_get_current_vertex_format()->decl;

   if (g_ActiveConfig.bGraphicMods)
   {
      const double seconds = (double)vm->ticks_elapsed
            / st_ticks_per_second(core_system_timers(system));
      psm->constants.time_ms = (u32)(seconds * 1000);
   }

   use_cached_normals(vsm, decl);

   textures = used_textures();
   if (!vm->cull_all)
   {
      u32 left;
      memset(samplers, 0, sizeof(samplers));
      for (left = textures; left != 0; left &= left - 1)
      {
         const u32 i = compat_ctz(left);
         const struct tcache_entry *const entry = texture_cache_load(i);
         if (!entry)
            continue;
         textured = true;
         samples_copy |= tcache_entry_is_copy(entry);
         samplers[i] = texture_cache_sampler_state(i, entry);
         if (g_ActiveConfig.bGraphicMods)
         {
            u32 n = 0;
            while (n < num_names && strcmp(names[n], entry->name))
               n++;
            if (n == num_names)
               names[num_names++] = entry->name;
         }
      }
   }
   g_libretro_vr_camera.draw_textured = textured;
   g_libretro_vr_camera.draw_samples_copy = samples_copy;

   vsm_set_constants(vsm, names, num_names, core_system_xf_state(system));
   if (!bpmem.genMode.zfreeze)
   {
      /* with the projection vsm_set_constants loaded */
      calculate_zslope(vm, vsm, decl);
   }
   else if (vm->zslope.dirty && !vm->cull_all)
   {
      psm_set_zslope(psm, vm->zslope.dfdx, vm->zslope.dfdy, vm->zslope.f0);
      vm->zslope.dirty = false;
   }

   if (vm->cull_all)
      return;

   {
      const bool skip = num_names && graphics_mods_skip_draw(names, num_names);
      if (index_generator_index_len(&vm->indices) == 0)
         return;

      /* Loading a texture can draw, to apply its palette: a full screen quad, which needs no
       * vertices, so the batch in the buffers is safe. Decoding on the GPU uses compute shaders.
       * Past commit_buffer nothing may upload vertices, which would lose the batch's. */
      texture_cache_bind(textures, samplers);

      if (!skip)
      {
         update_pipeline_uids(vm);
         /* one that failed is asked for again: it may be tried again by now */
         if (vm->pipeline_config_changed || !vm->pipeline)
         {
            update_pipeline(vm);
            if (vm->pipeline)
               update_constant_reads(vm);
         }
         if (vm->pipeline)
            draw_with_pipeline(vm, system);
      }
   }

   /* A draw left out is one for what is emulated all the same */
   after_draw(vm);
   fbm_flag_peeks_out_of_date();
}

void vertex_manager_do_state(struct pointer_wrap *p)
{
   /* What was gathered is from before the state that is loaded */
   if (pointer_wrap_is_read(p))
      vertex_manager_flush();

   POINTER_WRAP_DO(p, g_vertex_manager.zslope);
   POINTER_WRAP_DO(p, vlm_normal_cache);
   POINTER_WRAP_DO(p, vlm_tangent_cache);
   POINTER_WRAP_DO(p, vlm_binormal_cache);
}

void vertex_manager_on_cpu_efb_access(void)
{
   struct gfx_vertex_manager *const vm = &g_vertex_manager;
   const u32 n = vm->num_cpu_accesses;
   /* one without a draw in between is the same one */
   if (n < VERTEX_MANAGER_MAX_CPU_ACCESSES
         && (n == 0 || vm->cpu_accesses[n - 1] != vm->draw_counter))
      vm->cpu_accesses[vm->num_cpu_accesses++] = vm->draw_counter;
}

void vertex_manager_on_efb_copy_to_ram(void)
{
   struct gfx_vertex_manager *const vm = &g_vertex_manager;

   /* Read at once: the next frame tries to be ahead of it */
   if (!g_ActiveConfig.bDeferEFBCopies)
   {
      vertex_manager_on_cpu_efb_access();
      return;
   }

   /* Otherwise the command buffer is kicked when there are draws enough since the last copy */
   if (vm->draw_counter - vm->last_efb_copy_draw_counter < MIN_DRAWS_FOR_READBACK)
   {
      vm->last_efb_copy_draw_counter = vm->draw_counter;
      vm->unflushed_efb_copy = true;
      return;
   }
   kick_command_buffer(vm);
}

static void add_kick(struct gfx_vertex_manager *vm, u32 draw)
{
   if (vm->num_kicks < VERTEX_MANAGER_MAX_KICKS)
      vm->kicks[vm->num_kicks++] = draw;
}

static void on_frame_end(void *user, void *data)
{
   struct gfx_vertex_manager *const vm = &g_vertex_manager;
   (void)user;
   (void)data;

   vm->draw_counter = 0;
   vm->last_efb_copy_draw_counter = 0;
   vm->num_kicks = 0;
   vm->next_kick = 0;

   /* Where the CPU reads nothing, everything stays in one command buffer: the most the CPU and GPU
    * can do at a time, for a slightly higher latency */
   if (vm->num_cpu_accesses == 0)
      return;

   /* Where it does, it waits less with a command buffer kicked about halfway between the draws it
    * read after, or after so many draws, if that is sooner */
   if (g_ActiveConfig.iCommandBufferExecuteInterval > 0)
   {
      const u32 interval = (u32)g_ActiveConfig.iCommandBufferExecuteInterval;
      u32 last = 0;
      u32 i;
      for (i = 0; i < vm->num_cpu_accesses; i++)
      {
         const u32 draw = vm->cpu_accesses[i];
         const u32 count = draw - last;
         /* A few draws are not worth a command buffer: they count for the next */
         if (count < MIN_DRAWS_FOR_READBACK)
            continue;
         if (count <= interval)
            add_kick(vm, last + count / 2);
         else
         {
            u32 offset;
            for (offset = interval; offset < count; offset += interval)
               add_kick(vm, last + offset);
         }
         last = draw;
      }
   }

   vm->num_cpu_accesses = 0;

   /* For the rare case where only one pipeline is ever used: with the state never changing, the
    * specialized one that was compiled since would not take over from the ubershader */
   vertex_manager_invalidate_pipeline();
}
