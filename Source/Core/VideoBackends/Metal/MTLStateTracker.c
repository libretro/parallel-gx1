/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLStateTracker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/MsgHandler.h"
#include "VideoBackends/Metal/MTLObjects.h"
#include "VideoBackends/Metal/MTLTexture.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoConfigC.h"

/* Compute has a set of samplers, and one of writable images after them */
#define COMPUTE_SAMPLERS 8u
#define MAX_TEXTURES     16u
#define MAX_SAMPLERS     16u
#define ALL_SLOTS        0xffffu

/* The most setVertexBytes takes */
#define UTILITY_UNIFORM_BYTES 4096u

/* The counts one query buffer holds */
#define QUERY_COUNTS 512u
#define NO_QUERY     0xffffffffu

/* What the encoder has of the state below; gone with it */
#define HAS_GX_VS_UNIFORMS (1u << 0)
#define HAS_GX_GS_UNIFORMS (1u << 1)
#define HAS_GX_PS_UNIFORMS (1u << 2)
/* the compute shader's too: there is one encoder at a time */
#define HAS_UTILITY_VS_UNIFORMS (1u << 3)
#define HAS_UTILITY_PS_UNIFORMS (1u << 4)
#define HAS_PIPELINE       (1u << 5)
#define HAS_SCISSOR        (1u << 6)
#define HAS_VIEWPORT       (1u << 7)
#define HAS_VERTICES       (1u << 8)
#define HAS_TEXELS         (1u << 9)
#define HAS_BOX            (1u << 10)
#define HAS_MOTION         (1u << 11)

/* Which draws use what is in a buffer: where each began to, the oldest first, in a ring of
 * capacity (a power of two) entries */
struct usage_entry
{
   int64_t draw;
   size_t  pos;
};

struct usage
{
   struct usage_entry *entries;
   size_t              head;
   size_t              count;
   size_t              capacity;
   size_t              size;
   size_t              pos;
};

/* A buffer written from its start to its end over and over, and the GPU's copy of it, where there
 * is one: up to date up to uploaded */
struct stream
{
   struct usage usage;
   mtl_buffer_t cpu_buffer;
   mtl_buffer_t gpu_buffer;
   uint8_t     *cpu;
   size_t       uploaded;
};

/* Counts of the samples that passed, for the draws of one render pass or more. Whoever has it
 * owns it: the state tracker, then the command buffer it is submitted with, whose completion
 * handler hands it back through the progress' list. */
struct query_buffer
{
   mpsc_stack_node_t link; /* first: the lists' nodes are these */
   mtl_buffer_t      buffer;
   const uint64_t   *counts; /* in it, read in place */
   uint32_t          query_id;
   /* what they are of, to be scaled to the native EFB's */
   uint32_t          efb_width;
   uint32_t          efb_height;
   uint32_t          samples;
   uint32_t          count;
   uint8_t           groups[QUERY_COUNTS];
};

/* What the render encoder has */
struct encoder_state
{
   id                 label;
   mtl_render_state_t pipeline;
   mtl_buffer_t       vertex_buffers[4];
   mtl_buffer_t       fragment_buffers[3];
   int                width;
   int                height;
   struct gfx_rect    scissor;
   MTLViewport        viewport;
   MTLDepthClipMode   depth_clip;
   MTLCullMode        cull;
   uint32_t           depth_stencil;
   uint32_t           query_group;
};

/* What the next draw is to have */
struct draw_state
{
   struct gfx_rect                  scissor;
   MTLViewport                      viewport;
   const struct mtl_pipeline       *pipeline;
   const struct mtl_compute_shader *compute;
   mtl_texture_t                    textures[MAX_TEXTURES];
   /* whose those are, NULL for the dummy */
   struct mtl_texture              *bound[MAX_TEXTURES];
   mtl_sampler_t                    samplers[MAX_SAMPLERS];
   float                            min_lod[MAX_SAMPLERS];
   float                            max_lod[MAX_SAMPLERS];
   struct gfx_sampler_state         sampler_words[MAX_SAMPLERS];
   const struct gfx_links          *links;
   mtl_buffer_t                     box;
   mtl_fence_t                      box_upload;
   mtl_fence_t                      box_download;
   mtl_buffer_t                     vertices;
   mtl_buffer_t                     indices;
   mtl_buffer_t                     texels;
   size_t                           texel_offset;
   size_t                           palette_offset;
   mtl_buffer_t                     motion;
   size_t                           motion_offset;
   uint32_t                         query_group;
   uint32_t                         query_id;
   size_t                           utility_size;
   uint8_t                          utility[UTILITY_UNIFORM_BYTES];
};

static struct
{
   mtl_progress_t      *progress;
   /* those the GPU is done with */
   mpsc_stack_node_t   *free_queries;
   struct query_buffer *query;
   uint32_t             num_queries;

   mtl_fence_t             fence;
   mtl_cmdbuf_t            upload_cmdbuf;
   mtl_blit_t              upload_encoder;
   mtl_cmdbuf_t            texture_cmdbuf;
   mtl_blit_t              texture_encoder;
   mtl_cmdbuf_t            cmdbuf;
   mtl_cmdbuf_t            last_cmdbuf;
   mtl_render_t            render;
   mtl_compute_t           compute;
   mtl_desc_t              resolve_pass;
   mtl_texture_t           dummy_texture;
   struct mtl_framebuffer *framebuffer;

   struct stream texture_stream;
   struct stream streams[MTL_UPLOAD_BUFFERS];
   /* the command buffer being recorded, counted from 1 */
   int64_t       draw;
   /* the streams are copied to the GPU in this one */
   bool          copies_streams;

   bool                 labels;
   uint32_t             has;
   uint32_t             dirty_textures;
   uint32_t             dirty_samplers;
   struct encoder_state current;
   struct draw_state    next;
} s_state;

/* ---- usage */

/* Drops what the GPU is done with, up to last_draw, and turns back to the start where size bytes
 * do not fit before the end. False when they do not fit at all, or are still in use. */
static bool usage_prepare(struct usage *usage, int64_t last_draw, size_t size)
{
   const bool wraps = usage->pos + size > usage->size;
   bool used        = false;

   while (usage->count && usage->entries[usage->head].draw <= last_draw)
   {
      usage->head = (usage->head + 1) & (usage->capacity - 1);
      usage->count--;
   }
   if (usage->count)
   {
      const size_t first = usage->entries[usage->head].pos;
      if (wraps)
         used = first >= usage->pos || first < size;
      else
         used = first >= usage->pos && first < usage->pos + size;
   }
   if (wraps)
      usage->pos = 0;
   return !used && size <= usage->size;
}

/* Twice the entries, or the first 64 */
static bool usage_grow(struct usage *usage)
{
   const size_t capacity     = usage->capacity ? usage->capacity * 2 : 64;
   struct usage_entry *grown = (struct usage_entry*)malloc(capacity * sizeof(*grown));
   size_t i;
   if (!grown)
      return false;
   for (i = 0; i < usage->count; i++)
      grown[i] = usage->entries[(usage->head + i) & (usage->capacity - 1)];
   free(usage->entries);
   usage->entries  = grown;
   usage->head     = 0;
   usage->capacity = capacity;
   return true;
}

/* size bytes are draw's: returns where. None at all would have the buffer look full, so they are
 * not noted. */
static size_t usage_allocate(struct usage *usage, int64_t draw, size_t size)
{
   const size_t pos = usage->pos;
   if (!size)
      return pos;
   if (!usage->count
         || usage->entries[(usage->head + usage->count - 1) & (usage->capacity - 1)].draw != draw)
   {
      if (usage->count < usage->capacity || usage_grow(usage))
      {
         struct usage_entry *entry =
            &usage->entries[(usage->head + usage->count) & (usage->capacity - 1)];
         entry->draw = draw;
         entry->pos  = pos;
         usage->count++;
      }
      /* no room to note it: what the last one has is in use for as long */
      else if (usage->count)
         usage->entries[(usage->head + usage->count - 1) & (usage->capacity - 1)].draw = draw;
   }
   usage->pos += size;
   return pos;
}

static void usage_reset(struct usage *usage, size_t size)
{
   usage->head  = 0;
   usage->count = 0;
   usage->size  = size;
   usage->pos   = 0;
}

/* ---- streams */

static void stream_free(struct stream *stream)
{
   msg_release(stream->cpu_buffer);
   msg_release(stream->gpu_buffer);
   free(stream->usage.entries);
   memset(stream, 0, sizeof(*stream));
}

/* New buffers of twice the size, or as much as size needs; what is recorded keeps the ones there
 * were. False when out of memory, with those still there. */
static bool stream_grow(struct stream *stream, size_t size, bool gpu_copy, const char *label)
{
   size_t new_size = MAX(stream->usage.size * 2, 4096);
   mtl_buffer_t cpu_buffer;
   mtl_buffer_t gpu_buffer = NULL;
   while (new_size < size)
      new_size *= 2;

   cpu_buffer = msg_new_buffer(g_mtl.device, new_size,
         MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined);
   if (gpu_copy)
      gpu_buffer = msg_new_buffer(g_mtl.device, new_size,
            MTLResourceStorageModePrivate | MTLResourceHazardTrackingModeUntracked);
   if (!cpu_buffer || (gpu_copy && !gpu_buffer))
   {
      msg_release(cpu_buffer);
      msg_release(gpu_buffer);
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to allocate a Metal buffer of %u bytes", (unsigned)new_size);
      return false;
   }
   mtl_set_label_text(cpu_buffer, label);
   if (gpu_buffer)
      mtl_set_label_text(gpu_buffer, label);
   msg_release(stream->cpu_buffer);
   msg_release(stream->gpu_buffer);
   stream->cpu_buffer = cpu_buffer;
   stream->gpu_buffer = gpu_buffer;
   stream->cpu        = (uint8_t*)msg_contents(cpu_buffer);
   usage_reset(&stream->usage, new_size);
   return true;
}

/* Copies run ahead of the render they are for, beside the one before it */
static mtl_blit_t upload_encoder(void)
{
   if (!s_state.upload_cmdbuf)
   {
      void *const pool      = objc_autoreleasePoolPush();
      s_state.upload_cmdbuf = msg_retain(msg_command_buffer(g_mtl.queue));
      msg_set_label(s_state.upload_cmdbuf, g_mtl_api.str.vertex_upload);
      s_state.upload_encoder = msg_retain(msg_blit_encoder(s_state.upload_cmdbuf));
      msg_set_label(s_state.upload_encoder, g_mtl_api.str.vertex_upload);
      objc_autoreleasePoolPop(pool);
   }
   return s_state.upload_encoder;
}

/* What was written up to end goes to the GPU's copy */
static void stream_upload(struct stream *stream, size_t end)
{
   if (!s_state.copies_streams || stream->uploaded == end)
      return;
   {
      void *const pool = objc_autoreleasePoolPush();
      msg_copy_buffer(upload_encoder(), stream->cpu_buffer, stream->uploaded, stream->gpu_buffer,
            stream->uploaded, end - stream->uploaded);
      objc_autoreleasePoolPop(pool);
   }
   stream->uploaded = end;
}

struct mtl_map mtl_state_allocate_for_texture(size_t size)
{
   struct stream *stream = &s_state.texture_stream;
   struct mtl_map map    = {NULL, 0, NULL};
   size                  = (size + MTL_ALIGN_OTHER - 1) & ~(size_t)(MTL_ALIGN_OTHER - 1);
   if (!usage_prepare(&stream->usage, mtl_progress_last_draw(s_state.progress), size)
         && !stream_grow(stream, size, false, "Texture Upload Buffer"))
      return map;
   map.offset = usage_allocate(&stream->usage, s_state.draw, size);
   map.buffer = stream->cpu_buffer;
   map.cpu    = stream->cpu + map.offset;
   return map;
}

void *mtl_state_reserve(enum mtl_upload_buffer which, size_t size, size_t *pos)
{
   static const char labels[MTL_UPLOAD_BUFFERS][9] = {"Uniforms", "Vertices", "Indices", "Texels"};
   struct stream *stream = &s_state.streams[which];
   const size_t end      = stream->usage.pos;
   const bool fits =
      usage_prepare(&stream->usage, mtl_progress_last_draw(s_state.progress), size);

   if (!fits || !stream->usage.pos)
   {
      /* these buffers are left, or written from the start again */
      stream_upload(stream, end);
      stream->uploaded = 0;
   }
   if (!fits && !stream_grow(stream, size, g_mtl.manual_buffer_upload, labels[which]))
      return NULL;
   *pos = stream->usage.pos;
   return stream->cpu + *pos;
}

struct mtl_map mtl_state_commit(enum mtl_upload_buffer which, size_t size, size_t align)
{
   struct stream *stream = &s_state.streams[which];
   struct mtl_map map;
   map.offset = usage_allocate(&stream->usage, s_state.draw,
         (size + align - 1) & ~(size_t)(align - 1));
   map.buffer = s_state.copies_streams ? stream->gpu_buffer : stream->cpu_buffer;
   map.cpu    = stream->cpu + map.offset;
   return map;
}

struct mtl_map mtl_state_allocate(enum mtl_upload_buffer which, size_t size, size_t align)
{
   struct mtl_map none = {NULL, 0, NULL};
   size_t pos;
   /* room for what commit rounds it up to */
   if (!mtl_state_reserve(which, (size + align - 1) & ~(size_t)(align - 1), &pos))
      return none;
   return mtl_state_commit(which, size, align);
}

/* The buffers draws read, from the next command buffer on. A game that has the CPU wait for the
 * GPU (it reads the bounding box or textures) has nothing for a copy to run beside, and is much
 * faster without. */
static void set_copies_streams(bool enable)
{
   int i;
   s_state.copies_streams = enable;
   if (enable)
      for (i = 0; i < MTL_UPLOAD_BUFFERS; i++)
         s_state.streams[i].uploaded = s_state.streams[i].usage.pos;
}

void mtl_state_cpu_waits(void)
{
   if (s_state.copies_streams && !s_state.upload_cmdbuf && !s_state.cmdbuf)
      set_copies_streams(false);
}

/* ---- queries */

static void query_free(mpsc_stack_node_t *node)
{
   struct query_buffer *query = (struct query_buffer*)node;
   msg_release(query->buffer);
   free(query);
}

/* One the GPU is done with, or a new one; NULL when out of memory */
static struct query_buffer *query_new(void)
{
   struct query_buffer *query;
   char label[32];
   if (!s_state.free_queries)
      s_state.free_queries = mtl_progress_take_buffers(s_state.progress);
   if (s_state.free_queries)
   {
      query                = (struct query_buffer*)s_state.free_queries;
      s_state.free_queries = s_state.free_queries->next;
   }
   else
   {
      query = (struct query_buffer*)calloc(1, sizeof(*query));
      if (!query)
         return NULL;
      query->buffer = msg_new_buffer(g_mtl.device, QUERY_COUNTS * sizeof(uint64_t),
            MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked);
      if (!query->buffer)
      {
         free(query);
         return NULL;
      }
      snprintf(label, sizeof(label), "PerfQuery Buffer %u", (unsigned)s_state.num_queries++);
      mtl_set_label_text(query->buffer, label);
      query->counts = (const uint64_t*)msg_contents(query->buffer);
   }
   mtl_progress_begin_query(s_state.progress);
   query->count    = 0;
   query->query_id = s_state.next.query_id;
   return query;
}

/* What Metal calls once a command buffer is done, on a thread of its own: a block, as clang lays
 * one out, with what it has captured at its end. Metal copies all of it, the size being in its
 * description, so there is nothing to keep. */
struct completion
{
   void *isa;
   int   flags;
   int   reserved;
   void (*invoke)(struct completion *self, id cmdbuf);
   const struct completion_desc *desc;
   mtl_progress_t               *progress;
   /* one of the two: a query buffer that comes back, or a draw that is done */
   struct query_buffer          *query;
   int64_t                       draw;
};

struct completion_desc
{
   unsigned long reserved;
   unsigned long size;
};

/* On one of Metal's threads */
static void query_finish(mtl_progress_t *progress, struct query_buffer *query)
{
   uint32_t i;
   for (i = 0; i < query->count; i++)
      mtl_progress_add_query(progress, query->groups[i], query->query_id,
            (uint32_t)(gfx_query_native_count(query->counts[i], query->efb_width,
                  query->efb_height) / query->samples));
   mtl_progress_end_query(progress, &query->link);
}

static void completion_invoke(struct completion *self, id cmdbuf)
{
   (void)cmdbuf;
   if (self->query)
      query_finish(self->progress, self->query);
   else
      mtl_progress_finish_draw(self->progress, self->draw);
   mtl_progress_unref(self->progress);
}

/* Holds the progress until then */
static void on_completion(mtl_cmdbuf_t cmdbuf, struct query_buffer *query, int64_t draw)
{
   static const struct completion_desc desc = {0, sizeof(struct completion)};
   struct completion block;
   block.isa      = _NSConcreteStackBlock;
   block.flags    = 0;
   block.reserved = 0;
   block.invoke   = completion_invoke;
   block.desc     = &desc;
   block.progress = s_state.progress;
   block.query    = query;
   block.draw     = draw;
   mtl_progress_ref(s_state.progress);
   msg_add_completed_handler(cmdbuf, &block);
}

/* It goes with the command buffer being recorded, whose completion returns what it counted */
static void query_submit(void)
{
   struct query_buffer *const query = s_state.query;
   s_state.query = NULL;
   s_state.next.links->efb_size(&query->efb_width, &query->efb_height);
   query->samples = MAX(g_ActiveConfig.iMultisamples, 1u);
   {
      void *const pool = objc_autoreleasePoolPush();
      on_completion(mtl_state_command_buffer(), query, 0);
      objc_autoreleasePoolPop(pool);
   }
}

void mtl_state_enable_query(uint32_t group, uint32_t query_id)
{
   s_state.next.query_group = group;
   s_state.next.query_id    = query_id;
   if (s_state.query
         && s_state.query->query_id != query_id)
   {
      mtl_state_end_pass();
      query_submit();
   }
}

void mtl_state_disable_query(void)
{
   s_state.next.query_group = NO_QUERY;
}

/* ---- up and down */

static void sampler_set(uint32_t index, const struct gfx_sampler_state *state)
{
   s_state.next.samplers[index]      = mtl_sampler(state->tm0);
   s_state.next.min_lod[index]       = TM1_MIN_LOD(state->tm1);
   s_state.next.max_lod[index]       = TM1_MAX_LOD(state->tm1);
   s_state.next.sampler_words[index] = *state;
   s_state.dirty_samplers |= 1u << index;
}

bool mtl_state_create(const struct gfx_links *links)
{
   /* linear, clamped, all levels */
   static const struct gfx_sampler_state linear = {7u, 255u << 8};
   uint32_t i;
   memset(&s_state, 0, sizeof(s_state));
   s_state.progress = mtl_progress_new(query_free);
   if (!s_state.progress)
      return false;
   s_state.draw             = 1;
   s_state.labels           = true;
   s_state.next.query_group = NO_QUERY;
   s_state.next.links       = links;
   /* zeros for a pipeline that wants some before there are any: Metal takes no fewer than one */
   s_state.next.utility_size = 16;

   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_desc_t color;
      const mtl_desc_t desc = mtl_texture_desc_new(MTLPixelFormatRGBA8Unorm, 1, 1);
      msg_set_texture_type(desc, MTLTextureType2DArray);
      msg_set_usage(desc, MTLTextureUsageShaderRead);
      s_state.dummy_texture = msg_new_texture(g_mtl.device, desc);
      msg_release(desc);
      mtl_set_label_text(s_state.dummy_texture, "Dummy Texture");

      s_state.fence        = msg_new_fence(g_mtl.device);
      s_state.resolve_pass = msg_new(g_mtl_api.cls.MTLRenderPassDescriptor);
      color                = msg_object_at(msg_color_attachments(s_state.resolve_pass), 0);
      msg_set_load_action(color, MTLLoadActionLoad);
      msg_set_store_action(color, MTLStoreActionMultisampleResolve);
      objc_autoreleasePoolPop(pool);
   }
   for (i = 0; i < MAX_SAMPLERS; i++)
      sampler_set(i, &linear);
   for (i = 0; i < MAX_TEXTURES; i++)
      mtl_state_set_texture(i, NULL);
   set_copies_streams(g_mtl.manual_buffer_upload);
   return s_state.dummy_texture && s_state.fence;
}

void mtl_state_destroy(void)
{
   int i;
   if (!s_state.progress)
      return;
   /* nobody asks for these counts any more; the command buffer holds what they go to */
   if (s_state.query)
      query_free(&s_state.query->link);
   s_state.query = NULL;
   {
      void *const pool = objc_autoreleasePoolPush();
      mtl_state_flush();
      objc_autoreleasePoolPop(pool);
   }
   while (s_state.free_queries)
   {
      mpsc_stack_node_t *const next = s_state.free_queries->next;
      query_free(s_state.free_queries);
      s_state.free_queries = next;
   }
   stream_free(&s_state.texture_stream);
   for (i = 0; i < MTL_UPLOAD_BUFFERS; i++)
      stream_free(&s_state.streams[i]);
   msg_release(s_state.last_cmdbuf);
   msg_release(s_state.resolve_pass);
   msg_release(s_state.dummy_texture);
   msg_release(s_state.fence);
   /* handlers still to run hold their own references */
   mtl_progress_unref(s_state.progress);
   memset(&s_state, 0, sizeof(s_state));
}

mtl_progress_t *mtl_state_progress(void)
{
   return s_state.progress;
}

/* ---- command buffers and passes */

mtl_cmdbuf_t mtl_state_command_buffer(void)
{
   if (!s_state.cmdbuf)
   {
      void *const pool = objc_autoreleasePoolPush();
      s_state.cmdbuf   = msg_retain(msg_command_buffer(g_mtl.queue));
      msg_set_label(s_state.cmdbuf, g_mtl_api.str.draw);
      objc_autoreleasePoolPop(pool);
   }
   return s_state.cmdbuf;
}

mtl_blit_t mtl_state_texture_upload_encoder(void)
{
   if (!s_state.texture_cmdbuf)
   {
      void *const pool       = objc_autoreleasePoolPush();
      s_state.texture_cmdbuf = msg_retain(msg_command_buffer(g_mtl.queue));
      msg_set_label(s_state.texture_cmdbuf, g_mtl_api.str.texture_upload);
      s_state.texture_encoder = msg_retain(msg_blit_encoder(s_state.texture_cmdbuf));
      msg_set_label(s_state.texture_encoder, g_mtl_api.str.texture_upload);
      objc_autoreleasePoolPop(pool);
   }
   return s_state.texture_encoder;
}

/* An encoder has nothing yet */
static void encoder_started(void)
{
   s_state.has            = 0;
   s_state.dirty_samplers = ALL_SLOTS;
   s_state.dirty_textures = ALL_SLOTS;
}

static void check_scissor(void)
{
   struct gfx_rect clipped = s_state.next.scissor;
   gfx_rect_clamp(&clipped, 0, 0, s_state.current.width, s_state.current.height);
   if (gfx_rect_equal(&clipped, &s_state.current.scissor))
      s_state.has |= HAS_SCISSOR;
   else
      s_state.has &= ~HAS_SCISSOR;
}

static void check_viewport(void)
{
   if (!memcmp(&s_state.next.viewport, &s_state.current.viewport, sizeof(MTLViewport)))
      s_state.has |= HAS_VIEWPORT;
   else
      s_state.has &= ~HAS_VIEWPORT;
}

static void begin_pass(MTLLoadAction load_action)
{
   struct mtl_framebuffer *const framebuffer = s_state.framebuffer;
   struct encoder_state *const current       = &s_state.current;
   mtl_desc_t desc;

   mtl_state_end_pass();
   mtl_framebuffer_set_load_action(framebuffer, load_action);
   mtl_state_texture_used((struct mtl_texture*)framebuffer->base.color_attachment);
   mtl_state_texture_used((struct mtl_texture*)framebuffer->base.depth_attachment);
   mtl_state_texture_used((struct mtl_texture*)framebuffer->base.mv_attachment);
   desc = framebuffer->pass;
   if (s_state.query)
      msg_set_visibility_buffer(desc, s_state.query->buffer);
   s_state.render = msg_retain(msg_render_encoder(mtl_state_command_buffer(), desc));
   if (s_state.query)
      msg_set_visibility_buffer(desc, NULL);
   if (s_state.copies_streams)
      msg_wait_for_fence_before(s_state.render, s_state.fence, MTLRenderStageVertex);

   /* what a new encoder has */
   memset(current, 0, sizeof(*current));
   current->width           = (int)framebuffer->base.width;
   current->height          = (int)framebuffer->base.height;
   current->scissor         = gfx_rect_make(0, 0, current->width, current->height);
   current->viewport.width  = current->width;
   current->viewport.height = current->height;
   current->viewport.zfar   = 1.0;
   current->depth_stencil   = MTL_DEPTH_STENCIL_OFF;
   current->depth_clip      = MTLDepthClipModeClip;
   current->cull            = MTLCullModeNone;
   current->query_group     = NO_QUERY;
   encoder_started();
   check_scissor();
   check_viewport();
}

static void begin_compute(void)
{
   mtl_state_end_pass();
   s_state.compute = msg_retain(msg_compute_encoder(mtl_state_command_buffer()));
   msg_set_label(s_state.compute, g_mtl_api.str.compute);
   if (s_state.copies_streams)
      msg_wait_for_fence(s_state.compute, s_state.fence);
   encoder_started();
}

void mtl_state_end_pass(void)
{
   if (!s_state.render && !s_state.compute)
      return;
   {
      void *const pool = objc_autoreleasePoolPush();
      if ((s_state.has & HAS_BOX) && s_state.next.box_download)
         msg_update_fence_after(s_state.render, s_state.next.box_download, MTLRenderStageFragment);
      /* one of them is */
      msg_end_encoding(s_state.render);
      msg_end_encoding(s_state.compute);
      objc_autoreleasePoolPop(pool);
   }
   msg_release(s_state.render);
   msg_release(s_state.compute);
   s_state.render  = NULL;
   s_state.compute = NULL;
}

void mtl_state_set_framebuffer(struct mtl_framebuffer *framebuffer)
{
   if (framebuffer == s_state.framebuffer)
      return;
   mtl_state_end_pass();
   s_state.framebuffer = framebuffer;
}

void mtl_state_begin_clear_pass(MTLClearColor color, float depth)
{
   const mtl_desc_t pass = s_state.framebuffer->pass;
   msg_set_clear_color(msg_object_at(msg_color_attachments(pass), 0), color);
   if (s_state.framebuffer->base.depth_attachment)
      msg_set_clear_depth(msg_depth_attachment(pass), depth);
   begin_pass(MTLLoadActionClear);
}

void mtl_state_begin_discard_pass(void)
{
   if (!s_state.render)
      begin_pass(MTLLoadActionDontCare);
}

/* Ends and commits a command buffer of blits */
static void commit_blits(mtl_cmdbuf_t *cmdbuf, mtl_blit_t *encoder)
{
   msg_end_encoding(*encoder);
   msg_commit(*cmdbuf);
   msg_release(*encoder);
   msg_release(*cmdbuf);
   *encoder = NULL;
   *cmdbuf  = NULL;
}

void mtl_state_flush(void)
{
   int i;

   if (s_state.cmdbuf)
   {
      mtl_state_end_pass();
      for (i = 0; i < MTL_UPLOAD_BUFFERS; i++)
         stream_upload(&s_state.streams[i], s_state.streams[i].usage.pos);
   }
   if (s_state.upload_cmdbuf)
   {
      msg_update_fence(s_state.upload_encoder, s_state.fence);
      commit_blits(&s_state.upload_cmdbuf, &s_state.upload_encoder);
   }
   if (s_state.texture_cmdbuf)
      commit_blits(&s_state.texture_cmdbuf, &s_state.texture_encoder);
   if (s_state.query)
      query_submit();
   if (!s_state.cmdbuf)
      return;

   on_completion(s_state.cmdbuf, NULL, s_state.draw);
   msg_commit(s_state.cmdbuf);
   msg_release(s_state.last_cmdbuf);
   s_state.last_cmdbuf = s_state.cmdbuf;
   s_state.cmdbuf      = NULL;
   s_state.draw++;
   if (g_mtl.manual_buffer_upload && !s_state.copies_streams)
      set_copies_streams(true);
}

void mtl_state_wait(void)
{
   msg_wait_until_completed(s_state.last_cmdbuf);
}

bool mtl_state_is_idle(void)
{
   return !s_state.cmdbuf && s_state.draw == 1 + mtl_progress_last_draw(s_state.progress);
}

/* ---- the next draw's state */

void mtl_state_set_pipeline(const struct mtl_pipeline *pipeline)
{
   if (pipeline == s_state.next.pipeline)
      return;
   s_state.next.pipeline = pipeline;
   s_state.has &= ~HAS_PIPELINE;
}

void mtl_state_set_compute_shader(const struct mtl_compute_shader *shader)
{
   if (shader == s_state.next.compute)
      return;
   s_state.next.compute = shader;
   s_state.has &= ~HAS_PIPELINE;
}

void mtl_state_set_scissor(const struct gfx_rect *rect)
{
   s_state.next.scissor = *rect;
   check_scissor();
}

void mtl_state_set_viewport(const MTLViewport *viewport)
{
   s_state.next.viewport = *viewport;
   check_viewport();
}

void mtl_state_texture_used(struct mtl_texture *texture)
{
   if (texture)
      texture->used = s_state.draw;
}

bool mtl_state_is_texture_used(const struct mtl_texture *texture)
{
   uint32_t i;
   if (texture->used == s_state.draw)
      return true;
   for (i = 0; i < MAX_TEXTURES; i++)
      if (s_state.next.bound[i] == texture)
         return true;
   return false;
}

void mtl_state_set_texture(uint32_t index, struct mtl_texture *texture)
{
   const mtl_texture_t object = texture ? texture->texture : s_state.dummy_texture;
   if (index >= MAX_TEXTURES || s_state.next.textures[index] == object)
      return;
   /* the one it takes the place of was drawn with until now */
   mtl_state_texture_used(s_state.next.bound[index]);
   s_state.next.bound[index]    = texture;
   s_state.next.textures[index] = object;
   s_state.dirty_textures      |= 1u << index;
}

void mtl_state_set_image(uint32_t index, struct mtl_texture *texture)
{
   mtl_state_set_texture(COMPUTE_SAMPLERS + index, texture);
}

void mtl_state_unbind_texture(const struct mtl_texture *texture)
{
   uint32_t i;
   for (i = 0; i < MAX_TEXTURES; i++)
      if (s_state.next.bound[i] == texture)
         mtl_state_set_texture(i, NULL);
}

void mtl_state_set_sampler(uint32_t index, const struct gfx_sampler_state *state)
{
   if (index < MAX_SAMPLERS
         && (s_state.next.sampler_words[index].tm0 != state->tm0
               || s_state.next.sampler_words[index].tm1 != state->tm1))
      sampler_set(index, state);
}

void mtl_state_reload_samplers(void)
{
   uint32_t i;
   for (i = 0; i < MAX_SAMPLERS; i++)
      s_state.next.samplers[i] = mtl_sampler(s_state.next.sampler_words[i].tm0);
   s_state.dirty_samplers = ALL_SLOTS;
}

void mtl_state_update_constants(void)
{
   const struct gfx_links *const links = s_state.next.links;
   if (*links->vertex.dirty)
      s_state.has &= ~HAS_GX_VS_UNIFORMS;
   if (*links->geometry.dirty)
      s_state.has &= ~HAS_GX_GS_UNIFORMS;
   if (*links->pixel.dirty)
      s_state.has &= ~HAS_GX_PS_UNIFORMS;
   *links->vertex.dirty   = false;
   *links->geometry.dirty = false;
   *links->pixel.dirty    = false;
}

void mtl_state_set_motion_vectors(const struct mtl_map *map)
{
   s_state.next.motion        = map->buffer;
   s_state.next.motion_offset = map->offset;
   s_state.has &= ~HAS_MOTION;
}

void mtl_state_set_utility_uniforms(const void *data, size_t size)
{
   if (size > UTILITY_UNIFORM_BYTES)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "%u bytes of uniforms are more than Metal takes", (unsigned)size);
      return;
   }
   memcpy(s_state.next.utility, data, size);
   /* the validation layer has a struct's padding at its end be there too */
   s_state.next.utility_size = (size + 15) & ~(size_t)15;
   s_state.has &= ~(HAS_UTILITY_VS_UNIFORMS | HAS_UTILITY_PS_UNIFORMS);
}

void mtl_state_set_texel_buffer(const struct mtl_map *map, size_t palette_offset)
{
   s_state.next.texels         = map->buffer;
   s_state.next.texel_offset   = map->offset;
   s_state.next.palette_offset = map->offset + palette_offset;
   s_state.has &= ~HAS_TEXELS;
}

void mtl_state_set_vertices(mtl_buffer_t vertices, mtl_buffer_t indices)
{
   if (s_state.next.vertices != vertices)
   {
      s_state.next.vertices = vertices;
      s_state.has &= ~HAS_VERTICES;
   }
   s_state.next.indices = indices;
}

void mtl_state_set_bounding_box(mtl_buffer_t buffer, mtl_fence_t upload, mtl_fence_t download)
{
   s_state.next.box          = buffer;
   s_state.next.box_upload   = upload;
   s_state.next.box_download = download;
}

void mtl_state_enable_labels(bool enable)
{
   s_state.labels = enable;
}

void mtl_state_forget_pipeline(const struct mtl_pipeline *pipeline)
{
   if (s_state.next.pipeline == pipeline)
      mtl_state_set_pipeline(NULL);
}

void mtl_state_forget_compute_shader(const struct mtl_compute_shader *shader)
{
   if (s_state.next.compute == shader)
      mtl_state_set_compute_shader(NULL);
}

void mtl_state_forget_framebuffer(const struct mtl_framebuffer *framebuffer)
{
   if (s_state.framebuffer == framebuffer)
      mtl_state_set_framebuffer(NULL);
}

/* ---- draws */

/* Moving the offset is cheaper than binding again */
static void bind_vertex_buffer(uint32_t index, mtl_buffer_t buffer, size_t offset)
{
   if (s_state.current.vertex_buffers[index] == buffer)
   {
      msg_set_vertex_buffer_offset(s_state.render, offset, index);
      return;
   }
   msg_set_vertex_buffer(s_state.render, buffer, offset, index);
   s_state.current.vertex_buffers[index] = buffer;
}

static void bind_fragment_buffer(uint32_t index, mtl_buffer_t buffer, size_t offset)
{
   if (s_state.current.fragment_buffers[index] == buffer)
   {
      msg_set_fragment_buffer_offset(s_state.render, offset, index);
      return;
   }
   msg_set_fragment_buffer(s_state.render, buffer, offset, index);
   s_state.current.fragment_buffers[index] = buffer;
}

/* From the lowest of its bits to the highest; not for 0 */
static NSRange range_of_bits(uint32_t bits)
{
   const unsigned low  = (unsigned)__builtin_ctz(bits);
   const unsigned high = 31 - (unsigned)__builtin_clz(bits);
   return NSMakeRange(low, high + 1 - low);
}

/* A stage's constants, into the memory it reads them from */
static bool constants_upload(const struct gfx_stage_constants *constants, struct mtl_map *map)
{
   *map = mtl_state_allocate(MTL_UPLOAD_UNIFORM, constants->size, MTL_ALIGN_UNIFORM);
   if (!map->cpu)
      return false;
   gfx_stage_constants_write(constants, map->cpu);
   return true;
}

static void bind_pipeline(const struct mtl_pipeline *pipeline, bool is_gx)
{
   struct encoder_state *const current    = &s_state.current;
   const mtl_render_t enc = s_state.render;
   const MTLDepthClipMode depth_clip      = is_gx && g_backend_info.bSupportsDepthClamp
      ? MTLDepthClipModeClamp : MTLDepthClipModeClip;

   if (pipeline->state != current->pipeline)
   {
      current->pipeline = pipeline->state;
      msg_set_render_pipeline(enc, pipeline->state);
   }
   if (pipeline->cull != current->cull)
   {
      current->cull = pipeline->cull;
      msg_set_cull_mode(enc, pipeline->cull);
   }
   if (pipeline->depth_stencil != current->depth_stencil)
   {
      current->depth_stencil = pipeline->depth_stencil;
      msg_set_depth_stencil_state(enc, mtl_depth_stencil(pipeline->depth_stencil));
   }
   if (depth_clip != current->depth_clip)
   {
      current->depth_clip = depth_clip;
      msg_set_depth_clip_mode(enc, depth_clip);
   }
   if (is_gx && s_state.next.box_upload && (pipeline->uses.fragment_buffers & (1u << 2)))
   {
      if (!(s_state.has & HAS_BOX))
      {
         s_state.has |= HAS_BOX;
         msg_wait_for_fence_before(enc, s_state.next.box_upload, MTLRenderStageFragment);
      }
      /* the slot is utility drawing's texels' too */
      if (current->fragment_buffers[2] != s_state.next.box)
      {
         bind_fragment_buffer(2, s_state.next.box, 0);
         s_state.has &= ~HAS_TEXELS;
      }
   }
}

static void bind_query(void)
{
   s_state.current.query_group = s_state.next.query_group;
   if (s_state.next.query_group == NO_QUERY || !s_state.query)
   {
      msg_set_visibility_mode(s_state.render, MTLVisibilityResultModeDisabled, 0);
      return;
   }
   msg_set_visibility_mode(
         s_state.render, MTLVisibilityResultModeCounting, s_state.query->count * sizeof(uint64_t));
   s_state.query->groups[s_state.query->count++] = (uint8_t)s_state.next.query_group;
}

static bool bind_gx_constants(const struct mtl_pipeline *pipeline)
{
   const struct gfx_links *const links = s_state.next.links;
   struct mtl_map map;
   if (!(s_state.has & HAS_GX_VS_UNIFORMS))
   {
      if (!constants_upload(&links->vertex, &map))
         return false;
      s_state.has = (s_state.has | HAS_GX_VS_UNIFORMS) & ~HAS_UTILITY_VS_UNIFORMS;
      bind_vertex_buffer(1, map.buffer, map.offset);
      /* per pixel lighting reads them too */
      bind_fragment_buffer(1, map.buffer, map.offset);
   }
   if (!(s_state.has & HAS_GX_GS_UNIFORMS) && (pipeline->uses.vertex_buffers & (1u << 2)))
   {
      s_state.has |= HAS_GX_GS_UNIFORMS;
      msg_set_vertex_bytes(s_state.render, links->geometry.data, links->geometry.size, 2);
   }
   if (!(s_state.has & HAS_MOTION) && (pipeline->uses.vertex_buffers & (1u << 3)))
   {
      s_state.has |= HAS_MOTION;
      bind_vertex_buffer(3, s_state.next.motion, s_state.next.motion_offset);
   }
   if (!(s_state.has & HAS_GX_PS_UNIFORMS))
   {
      if (!constants_upload(&links->pixel, &map))
         return false;
      s_state.has = (s_state.has | HAS_GX_PS_UNIFORMS) & ~HAS_UTILITY_PS_UNIFORMS;
      bind_fragment_buffer(0, map.buffer, map.offset);
   }
   return true;
}

static void bind_utility_constants(const struct mtl_pipeline *pipeline)
{
   const mtl_render_t enc = s_state.render;
   if (!(s_state.has & HAS_UTILITY_VS_UNIFORMS) && (pipeline->uses.vertex_buffers & (1u << 1)))
   {
      s_state.has = (s_state.has | HAS_UTILITY_VS_UNIFORMS) & ~HAS_GX_VS_UNIFORMS;
      s_state.current.vertex_buffers[1] = NULL;
      msg_set_vertex_bytes(enc, s_state.next.utility, s_state.next.utility_size, 1);
   }
   if (!(s_state.has & HAS_UTILITY_PS_UNIFORMS) && (pipeline->uses.fragment_buffers & 1u))
   {
      s_state.has = (s_state.has | HAS_UTILITY_PS_UNIFORMS) & ~HAS_GX_PS_UNIFORMS;
      s_state.current.fragment_buffers[0] = NULL;
      msg_set_fragment_bytes(enc, s_state.next.utility, s_state.next.utility_size, 0);
   }
   if (!(s_state.has & HAS_TEXELS) && (pipeline->uses.fragment_buffers & (1u << 2)))
   {
      s_state.has |= HAS_TEXELS;
      bind_fragment_buffer(2, s_state.next.texels, s_state.next.texel_offset);
   }
}

/* The encoder gets what it lacks of the next draw's; false when there is nothing to draw with */
static bool prepare_render(void)
{
   const struct mtl_pipeline *const pipeline = s_state.next.pipeline;
   mtl_render_t enc;
   id label;
   bool is_gx;
   uint32_t dirty;

   if (!pipeline || !s_state.framebuffer)
      return false;
   /* the pass is begun with it */
   if (s_state.next.query_group != NO_QUERY
         && (!s_state.query || s_state.query->count == QUERY_COUNTS))
   {
      mtl_state_end_pass();
      if (s_state.query)
         query_submit();
      s_state.query = query_new();
   }
   if (!s_state.render)
      begin_pass(MTLLoadActionLoad);
   enc = s_state.render;
   if (!enc)
      return false;

   is_gx = pipeline->base.config.usage != GFX_PIPELINE_UTILITY;
   label = is_gx ? g_mtl_api.str.gx_draw : g_mtl_api.str.utility_draw;
   if (s_state.labels && s_state.current.label != label)
   {
      s_state.current.label = label;
      msg_set_label(enc, label);
   }
   if (!(s_state.has & HAS_PIPELINE))
   {
      s_state.has |= HAS_PIPELINE;
      bind_pipeline(pipeline, is_gx);
   }
   if (!(s_state.has & HAS_VIEWPORT))
   {
      s_state.has |= HAS_VIEWPORT;
      s_state.current.viewport = s_state.next.viewport;
      msg_set_viewport(enc, s_state.next.viewport);
   }
   if (!(s_state.has & HAS_SCISSOR))
   {
      struct gfx_rect *const scissor = &s_state.current.scissor;
      MTLScissorRect rect;
      s_state.has |= HAS_SCISSOR;
      *scissor = s_state.next.scissor;
      gfx_rect_clamp(scissor, 0, 0, s_state.current.width, s_state.current.height);
      rect.x      = (NSUInteger)scissor->left;
      rect.y      = (NSUInteger)scissor->top;
      rect.width  = (NSUInteger)gfx_rect_width(scissor);
      rect.height = (NSUInteger)gfx_rect_height(scissor);
      msg_set_scissor_rect(enc, rect);
   }
   if (!(s_state.has & HAS_VERTICES) && (pipeline->uses.vertex_buffers & 1u))
   {
      s_state.has |= HAS_VERTICES;
      if (s_state.next.vertices)
         bind_vertex_buffer(0, s_state.next.vertices, 0);
   }
   dirty = s_state.dirty_textures & pipeline->uses.textures;
   if (dirty)
   {
      const NSRange range = range_of_bits(dirty);
      s_state.dirty_textures &= ~dirty;
      msg_set_fragment_textures(enc, &s_state.next.textures[range.location], range);
   }
   dirty = s_state.dirty_samplers & pipeline->uses.samplers;
   if (dirty)
   {
      const NSRange range = range_of_bits(dirty);
      s_state.dirty_samplers &= ~dirty;
      msg_set_fragment_samplers(enc, &s_state.next.samplers[range.location],
            &s_state.next.min_lod[range.location], &s_state.next.max_lod[range.location], range);
   }
   if (s_state.next.query_group != s_state.current.query_group)
      bind_query();
   if (is_gx)
      return bind_gx_constants(pipeline);
   bind_utility_constants(pipeline);
   return true;
}

static bool prepare_compute(void)
{
   const struct mtl_compute_shader *const shader = s_state.next.compute;
   const uint32_t sampled = (1u << COMPUTE_SAMPLERS) - 1;
   mtl_compute_t enc;
   uint32_t dirty;

   if (!shader)
      return false;
   if (!s_state.compute)
      begin_compute();
   enc = s_state.compute;
   if (!enc)
      return false;

   if (!(s_state.has & HAS_PIPELINE))
   {
      s_state.has |= HAS_PIPELINE;
      msg_set_compute_pipeline(enc, shader->state);
   }
   dirty = s_state.dirty_textures & shader->textures;
   s_state.dirty_textures &= ~dirty;
   /* a few of either set and none between: one range each */
   if (dirty & sampled)
   {
      const NSRange range = range_of_bits(dirty & sampled);
      msg_set_textures(enc, &s_state.next.textures[range.location], range);
   }
   if (dirty & ~sampled)
   {
      const NSRange range = range_of_bits(dirty & ~sampled);
      msg_set_textures(enc, &s_state.next.textures[range.location], range);
   }
   dirty = s_state.dirty_samplers & shader->samplers;
   if (dirty)
   {
      const NSRange range = range_of_bits(dirty);
      s_state.dirty_samplers &= ~dirty;
      msg_set_samplers(enc, &s_state.next.samplers[range.location],
            &s_state.next.min_lod[range.location], &s_state.next.max_lod[range.location], range);
   }
   if (!(s_state.has & HAS_UTILITY_VS_UNIFORMS) && (shader->buffers & 1u))
   {
      s_state.has |= HAS_UTILITY_VS_UNIFORMS;
      msg_set_bytes(enc, s_state.next.utility, s_state.next.utility_size, 0);
   }
   if (!(s_state.has & HAS_TEXELS) && (shader->buffers & ((1u << 2) | (1u << 3))))
   {
      s_state.has |= HAS_TEXELS;
      msg_set_buffer(enc, s_state.next.texels, s_state.next.texel_offset, 2);
      msg_set_buffer(enc, s_state.next.texels, s_state.next.palette_offset, 3);
   }
   return true;
}

static uint32_t instances(void)
{
   return gfx_pipeline_instances(
         &s_state.next.pipeline->base.config, s_state.framebuffer->base.layers);
}

void mtl_state_draw(uint32_t base_vertex, uint32_t num_vertices)
{
   if (num_vertices && prepare_render())
      msg_draw_primitives(
            s_state.render, s_state.next.pipeline->primitive, base_vertex, num_vertices,
            instances());
}

void mtl_state_draw_indexed(uint32_t base_index, uint32_t num_indices, uint32_t base_vertex)
{
   /* Metroid Prime draws none at times, which the validation layer refuses */
   if (num_indices && s_state.next.indices && prepare_render())
      msg_draw_indexed_primitives(s_state.render, s_state.next.pipeline->primitive, num_indices,
            MTLIndexTypeUInt16, s_state.next.indices, base_index * sizeof(uint16_t), instances(),
            (NSInteger)base_vertex, 0);
}

void mtl_state_dispatch(MTLSize group_size, MTLSize groups)
{
   if (prepare_compute())
      msg_dispatch(s_state.compute, groups, group_size);
}

void mtl_state_resolve(mtl_texture_t src, mtl_texture_t dst, uint32_t layer, uint32_t level)
{
   const mtl_desc_t color = msg_object_at(msg_color_attachments(s_state.resolve_pass), 0);
   mtl_render_t enc;
   mtl_state_end_pass();
   msg_set_texture(color, src);
   msg_set_slice(color, layer);
   msg_set_resolve_texture(color, dst);
   msg_set_resolve_slice(color, layer);
   msg_set_resolve_level(color, level);
   enc = msg_render_encoder(mtl_state_command_buffer(), s_state.resolve_pass);
   msg_set_label(enc, g_mtl_api.str.multisample_resolve);
   msg_end_encoding(enc);
   /* the descriptor would keep them */
   msg_set_texture(color, NULL);
   msg_set_resolve_texture(color, NULL);
}
