/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLStateTracker.h"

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
   struct usage  usage;
   id<MTLBuffer> cpu_buffer;
   id<MTLBuffer> gpu_buffer;
   uint8_t      *cpu;
   size_t        uploaded;
};

/* Counts of the samples that passed, for the draws of one render pass or more. Whoever has it
 * owns it: the state tracker, then the command buffer it is submitted with, whose completion
 * handler hands it back through the progress' list. */
struct query_buffer
{
   mpsc_stack_node_t link; /* first: the lists' nodes are these */
   id<MTLBuffer>     buffer;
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
   NSString                  *label;
   id<MTLRenderPipelineState> pipeline;
   id<MTLBuffer>              vertex_buffers[2];
   id<MTLBuffer>              fragment_buffers[3];
   int                        width;
   int                        height;
   struct gfx_rect            scissor;
   MTLViewport                viewport;
   MTLDepthClipMode           depth_clip;
   MTLCullMode                cull;
   uint32_t                   depth_stencil;
   uint32_t                   query_group;
};

/* What the next draw is to have */
struct draw_state
{
   struct gfx_rect                  scissor;
   MTLViewport                      viewport;
   const struct mtl_pipeline       *pipeline;
   const struct mtl_compute_shader *compute;
   id<MTLTexture>                   textures[MAX_TEXTURES];
   id<MTLSamplerState>              samplers[MAX_SAMPLERS];
   float                            min_lod[MAX_SAMPLERS];
   float                            max_lod[MAX_SAMPLERS];
   struct gfx_sampler_state         sampler_words[MAX_SAMPLERS];
   const struct gfx_links          *links;
   id<MTLBuffer>                    box;
   id<MTLFence>                     box_upload;
   id<MTLFence>                     box_download;
   id<MTLBuffer>                    vertices;
   id<MTLBuffer>                    indices;
   id<MTLBuffer>                    texels;
   size_t                           texel_offset;
   size_t                           palette_offset;
   uint32_t                         query_group;
   uint32_t                         query_id;
   size_t                           utility_size;
   uint8_t                          utility[UTILITY_UNIFORM_BYTES];
};

static struct
{
   mtl_progress_t               *progress;
   /* those the GPU is done with */
   mpsc_stack_node_t            *free_queries;
   struct query_buffer          *query;
   uint32_t                      num_queries;

   id<MTLFence>                  fence;
   id<MTLCommandBuffer>          upload_cmdbuf;
   id<MTLBlitCommandEncoder>     upload_encoder;
   id<MTLCommandBuffer>          texture_cmdbuf;
   id<MTLBlitCommandEncoder>     texture_encoder;
   id<MTLCommandBuffer>          cmdbuf;
   id<MTLCommandBuffer>          last_cmdbuf;
   id<MTLRenderCommandEncoder>   render;
   id<MTLComputeCommandEncoder>  compute;
   MTLRenderPassDescriptor      *resolve_pass;
   id<MTLTexture>                dummy_texture;
   struct mtl_framebuffer       *framebuffer;

   struct stream                 texture_stream;
   struct stream                 streams[MTL_UPLOAD_BUFFERS];
   /* the command buffer being recorded, counted from 1 */
   int64_t                       draw;
   /* the streams are copied to the GPU in this one */
   bool                          copies_streams;

   bool                          labels;
   uint32_t                      has;
   uint32_t                      dirty_textures;
   uint32_t                      dirty_samplers;
   struct encoder_state          current;
   struct draw_state             next;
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
   [stream->cpu_buffer release];
   [stream->gpu_buffer release];
   free(stream->usage.entries);
   memset(stream, 0, sizeof(*stream));
}

/* New buffers of twice the size, or as much as size needs; what is recorded keeps the ones there
 * were. False when out of memory, with those still there. */
static bool stream_grow(struct stream *stream, size_t size, bool gpu_copy, NSString *label)
{
   size_t new_size = MAX(stream->usage.size * 2, 4096);
   id<MTLBuffer> cpu_buffer;
   id<MTLBuffer> gpu_buffer = nil;
   while (new_size < size)
      new_size *= 2;

   cpu_buffer = [g_mtl.device
         newBufferWithLength:new_size
                     options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
   if (gpu_copy)
      gpu_buffer = [g_mtl.device
            newBufferWithLength:new_size
                        options:MTLResourceStorageModePrivate
                              | MTLResourceHazardTrackingModeUntracked];
   if (!cpu_buffer || (gpu_copy && !gpu_buffer))
   {
      [cpu_buffer release];
      [gpu_buffer release];
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to allocate a Metal buffer of %u bytes", (unsigned)new_size);
      return false;
   }
   [cpu_buffer setLabel:label];
   [gpu_buffer setLabel:label];
   [stream->cpu_buffer release];
   [stream->gpu_buffer release];
   stream->cpu_buffer = cpu_buffer;
   stream->gpu_buffer = gpu_buffer;
   stream->cpu        = (uint8_t*)[cpu_buffer contents];
   usage_reset(&stream->usage, new_size);
   return true;
}

/* Copies run ahead of the render they are for, beside the one before it */
static id<MTLBlitCommandEncoder> upload_encoder(void)
{
   if (!s_state.upload_cmdbuf)
   {
      @autoreleasepool
      {
         s_state.upload_cmdbuf = [[g_mtl.queue commandBuffer] retain];
         [s_state.upload_cmdbuf setLabel:@"Vertex Upload"];
         s_state.upload_encoder = [[s_state.upload_cmdbuf blitCommandEncoder] retain];
         [s_state.upload_encoder setLabel:@"Vertex Upload"];
      }
   }
   return s_state.upload_encoder;
}

/* What was written up to end goes to the GPU's copy */
static void stream_upload(struct stream *stream, size_t end)
{
   if (!s_state.copies_streams || stream->uploaded == end)
      return;
   @autoreleasepool
   {
      [upload_encoder() copyFromBuffer:stream->cpu_buffer
                          sourceOffset:stream->uploaded
                              toBuffer:stream->gpu_buffer
                     destinationOffset:stream->uploaded
                                  size:end - stream->uploaded];
   }
   stream->uploaded = end;
}

struct mtl_map mtl_state_allocate_for_texture(size_t size)
{
   struct stream *stream = &s_state.texture_stream;
   struct mtl_map map    = {nil, 0, NULL};
   size = (size + MTL_ALIGN_OTHER - 1) & ~(size_t)(MTL_ALIGN_OTHER - 1);
   if (!usage_prepare(&stream->usage, mtl_progress_last_draw(s_state.progress), size)
         && !stream_grow(stream, size, false, @"Texture Upload Buffer"))
      return map;
   map.offset = usage_allocate(&stream->usage, s_state.draw, size);
   map.buffer = stream->cpu_buffer;
   map.cpu    = stream->cpu + map.offset;
   return map;
}

void *mtl_state_reserve(enum mtl_upload_buffer which, size_t size, size_t *pos)
{
   static NSString *const labels[MTL_UPLOAD_BUFFERS] = {
      @"Uniforms", @"Vertices", @"Indices", @"Texels"};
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
   struct mtl_map none = {nil, 0, NULL};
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
   [query->buffer release];
   free(query);
}

/* One the GPU is done with, or a new one; NULL when out of memory */
static struct query_buffer *query_new(void)
{
   struct query_buffer *query;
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
      query->buffer = [g_mtl.device
            newBufferWithLength:QUERY_COUNTS * sizeof(uint64_t)
                        options:MTLResourceStorageModeShared
                              | MTLResourceHazardTrackingModeUntracked];
      if (!query->buffer)
      {
         free(query);
         return NULL;
      }
      @autoreleasepool
      {
         [query->buffer setLabel:[NSString stringWithFormat:@"PerfQuery Buffer %u",
                                                            (unsigned)s_state.num_queries++]];
      }
      query->counts = (const uint64_t*)[query->buffer contents];
   }
   mtl_progress_begin_query(s_state.progress);
   query->count    = 0;
   query->query_id = s_state.next.query_id;
   return query;
}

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

/* It goes with the command buffer being recorded, whose completion returns what it counted */
static void query_submit(void)
{
   struct query_buffer *const query = s_state.query;
   mtl_progress_t *const progress   = s_state.progress;
   s_state.query = NULL;
   s_state.next.links->efb_size(&query->efb_width, &query->efb_height);
   query->samples = MAX(g_ActiveConfig.iMultisamples, 1u);
   mtl_progress_ref(progress);
   @autoreleasepool
   {
      [mtl_state_command_buffer() addCompletedHandler:^(id<MTLCommandBuffer> cmdbuf) {
         (void)cmdbuf;
         query_finish(progress, query);
         mtl_progress_unref(progress);
      }];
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

   @autoreleasepool
   {
      MTLRenderPassColorAttachmentDescriptor *color;
      MTLTextureDescriptor *desc =
         [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                            width:1
                                                           height:1
                                                        mipmapped:NO];
      [desc setTextureType:MTLTextureType2DArray];
      [desc setUsage:MTLTextureUsageShaderRead];
      [desc setStorageMode:MTLStorageModePrivate];
      s_state.dummy_texture = [g_mtl.device newTextureWithDescriptor:desc];
      [s_state.dummy_texture setLabel:@"Dummy Texture"];

      s_state.fence        = [g_mtl.device newFence];
      s_state.resolve_pass = [MTLRenderPassDescriptor new];
      color = [[s_state.resolve_pass colorAttachments] objectAtIndexedSubscript:0];
      [color setLoadAction:MTLLoadActionLoad];
      [color setStoreAction:MTLStoreActionMultisampleResolve];
   }
   for (i = 0; i < MAX_SAMPLERS; i++)
      sampler_set(i, &linear);
   for (i = 0; i < MAX_TEXTURES; i++)
      mtl_state_set_texture(i, nil);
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
   @autoreleasepool
   {
      mtl_state_flush();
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
   [s_state.last_cmdbuf release];
   [s_state.resolve_pass release];
   [s_state.dummy_texture release];
   [s_state.fence release];
   /* handlers still to run hold their own references */
   mtl_progress_unref(s_state.progress);
   memset(&s_state, 0, sizeof(s_state));
}

mtl_progress_t *mtl_state_progress(void)
{
   return s_state.progress;
}

/* ---- command buffers and passes */

id<MTLCommandBuffer> mtl_state_command_buffer(void)
{
   if (!s_state.cmdbuf)
   {
      @autoreleasepool
      {
         s_state.cmdbuf = [[g_mtl.queue commandBuffer] retain];
         [s_state.cmdbuf setLabel:@"Draw"];
      }
   }
   return s_state.cmdbuf;
}

id<MTLBlitCommandEncoder> mtl_state_texture_upload_encoder(void)
{
   if (!s_state.texture_cmdbuf)
   {
      @autoreleasepool
      {
         s_state.texture_cmdbuf = [[g_mtl.queue commandBuffer] retain];
         [s_state.texture_cmdbuf setLabel:@"Texture Upload"];
         s_state.texture_encoder = [[s_state.texture_cmdbuf blitCommandEncoder] retain];
         [s_state.texture_encoder setLabel:@"Texture Upload"];
      }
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
   MTLRenderPassDescriptor *desc;

   mtl_state_end_pass();
   mtl_framebuffer_set_load_action(framebuffer, load_action);
   desc = framebuffer->pass;
   if (s_state.query)
      [desc setVisibilityResultBuffer:s_state.query->buffer];
   s_state.render =
      [[mtl_state_command_buffer() renderCommandEncoderWithDescriptor:desc] retain];
   if (s_state.query)
      [desc setVisibilityResultBuffer:nil];
   if (s_state.copies_streams)
      [s_state.render waitForFence:s_state.fence beforeStages:MTLRenderStageVertex];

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
   s_state.compute = [[mtl_state_command_buffer() computeCommandEncoder] retain];
   [s_state.compute setLabel:@"Compute"];
   if (s_state.copies_streams)
      [s_state.compute waitForFence:s_state.fence];
   encoder_started();
}

void mtl_state_end_pass(void)
{
   if (!s_state.render && !s_state.compute)
      return;
   @autoreleasepool
   {
      if ((s_state.has & HAS_BOX) && s_state.next.box_download)
         [s_state.render updateFence:s_state.next.box_download afterStages:MTLRenderStageFragment];
      /* one of them is */
      [s_state.render endEncoding];
      [s_state.compute endEncoding];
   }
   [s_state.render release];
   [s_state.compute release];
   s_state.render  = nil;
   s_state.compute = nil;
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
   MTLRenderPassDescriptor *const pass = s_state.framebuffer->pass;
   [[[pass colorAttachments] objectAtIndexedSubscript:0] setClearColor:color];
   if (s_state.framebuffer->base.depth_attachment)
      [[pass depthAttachment] setClearDepth:depth];
   begin_pass(MTLLoadActionClear);
}

void mtl_state_begin_discard_pass(void)
{
   if (!s_state.render)
      begin_pass(MTLLoadActionDontCare);
}

/* Ends and commits a command buffer of blits */
static void commit_blits(id<MTLCommandBuffer> *cmdbuf, id<MTLBlitCommandEncoder> *encoder)
{
   [*encoder endEncoding];
   [*cmdbuf commit];
   [*encoder release];
   [*cmdbuf release];
   *encoder = nil;
   *cmdbuf  = nil;
}

void mtl_state_flush(void)
{
   mtl_progress_t *const progress = s_state.progress;
   const int64_t draw             = s_state.draw;
   int i;

   if (s_state.cmdbuf)
   {
      mtl_state_end_pass();
      for (i = 0; i < MTL_UPLOAD_BUFFERS; i++)
         stream_upload(&s_state.streams[i], s_state.streams[i].usage.pos);
   }
   if (s_state.upload_cmdbuf)
   {
      [s_state.upload_encoder updateFence:s_state.fence];
      commit_blits(&s_state.upload_cmdbuf, &s_state.upload_encoder);
   }
   if (s_state.texture_cmdbuf)
      commit_blits(&s_state.texture_cmdbuf, &s_state.texture_encoder);
   if (s_state.query)
      query_submit();
   if (!s_state.cmdbuf)
      return;

   mtl_progress_ref(progress);
   [s_state.cmdbuf addCompletedHandler:^(id<MTLCommandBuffer> cmdbuf) {
      (void)cmdbuf;
      mtl_progress_finish_draw(progress, draw);
      mtl_progress_unref(progress);
   }];
   [s_state.cmdbuf commit];
   [s_state.last_cmdbuf release];
   s_state.last_cmdbuf = s_state.cmdbuf;
   s_state.cmdbuf      = nil;
   s_state.draw++;
   if (g_mtl.manual_buffer_upload && !s_state.copies_streams)
      set_copies_streams(true);
}

void mtl_state_wait(void)
{
   [s_state.last_cmdbuf waitUntilCompleted];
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

void mtl_state_set_texture(uint32_t index, id<MTLTexture> texture)
{
   if (index >= MAX_TEXTURES)
      return;
   if (!texture)
      texture = s_state.dummy_texture;
   if (s_state.next.textures[index] == texture)
      return;
   s_state.next.textures[index] = texture;
   s_state.dirty_textures |= 1u << index;
}

void mtl_state_set_image(uint32_t index, id<MTLTexture> texture)
{
   mtl_state_set_texture(COMPUTE_SAMPLERS + index, texture);
}

void mtl_state_unbind_texture(id<MTLTexture> texture)
{
   uint32_t i;
   for (i = 0; i < MAX_TEXTURES; i++)
      if (s_state.next.textures[i] == texture)
         mtl_state_set_texture(i, nil);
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

void mtl_state_set_vertices(id<MTLBuffer> vertices, id<MTLBuffer> indices)
{
   if (s_state.next.vertices != vertices)
   {
      s_state.next.vertices = vertices;
      s_state.has &= ~HAS_VERTICES;
   }
   s_state.next.indices = indices;
}

void mtl_state_set_bounding_box(id<MTLBuffer> buffer, id<MTLFence> upload, id<MTLFence> download)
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
static void bind_vertex_buffer(uint32_t index, id<MTLBuffer> buffer, size_t offset)
{
   if (s_state.current.vertex_buffers[index] == buffer)
   {
      [s_state.render setVertexBufferOffset:offset atIndex:index];
      return;
   }
   [s_state.render setVertexBuffer:buffer offset:offset atIndex:index];
   s_state.current.vertex_buffers[index] = buffer;
}

static void bind_fragment_buffer(uint32_t index, id<MTLBuffer> buffer, size_t offset)
{
   if (s_state.current.fragment_buffers[index] == buffer)
   {
      [s_state.render setFragmentBufferOffset:offset atIndex:index];
      return;
   }
   [s_state.render setFragmentBuffer:buffer offset:offset atIndex:index];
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
   memcpy(map->cpu, constants->data, constants->size);
   return true;
}

static void bind_pipeline(const struct mtl_pipeline *pipeline, bool is_gx)
{
   struct encoder_state *const current    = &s_state.current;
   const id<MTLRenderCommandEncoder> enc  = s_state.render;
   const MTLDepthClipMode depth_clip      = is_gx && g_backend_info.bSupportsDepthClamp
      ? MTLDepthClipModeClamp : MTLDepthClipModeClip;

   if (pipeline->state != current->pipeline)
   {
      current->pipeline = pipeline->state;
      [enc setRenderPipelineState:pipeline->state];
   }
   if (pipeline->cull != current->cull)
   {
      current->cull = pipeline->cull;
      [enc setCullMode:pipeline->cull];
   }
   if (pipeline->depth_stencil != current->depth_stencil)
   {
      current->depth_stencil = pipeline->depth_stencil;
      [enc setDepthStencilState:mtl_depth_stencil(pipeline->depth_stencil)];
   }
   if (depth_clip != current->depth_clip)
   {
      current->depth_clip = depth_clip;
      [enc setDepthClipMode:depth_clip];
   }
   if (is_gx && s_state.next.box_upload && (pipeline->uses.fragment_buffers & (1u << 2)))
   {
      if (!(s_state.has & HAS_BOX))
      {
         s_state.has |= HAS_BOX;
         [enc waitForFence:s_state.next.box_upload beforeStages:MTLRenderStageFragment];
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
      [s_state.render setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
      return;
   }
   [s_state.render setVisibilityResultMode:MTLVisibilityResultModeCounting
                                    offset:s_state.query->count * sizeof(uint64_t)];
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
      [s_state.render setVertexBytes:links->geometry.data length:links->geometry.size atIndex:2];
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
   const id<MTLRenderCommandEncoder> enc = s_state.render;
   if (!(s_state.has & HAS_UTILITY_VS_UNIFORMS) && (pipeline->uses.vertex_buffers & (1u << 1)))
   {
      s_state.has = (s_state.has | HAS_UTILITY_VS_UNIFORMS) & ~HAS_GX_VS_UNIFORMS;
      s_state.current.vertex_buffers[1] = nil;
      [enc setVertexBytes:s_state.next.utility length:s_state.next.utility_size atIndex:1];
   }
   if (!(s_state.has & HAS_UTILITY_PS_UNIFORMS) && (pipeline->uses.fragment_buffers & 1u))
   {
      s_state.has = (s_state.has | HAS_UTILITY_PS_UNIFORMS) & ~HAS_GX_PS_UNIFORMS;
      s_state.current.fragment_buffers[0] = nil;
      [enc setFragmentBytes:s_state.next.utility length:s_state.next.utility_size atIndex:0];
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
   id<MTLRenderCommandEncoder> enc;
   NSString *label;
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
   label = is_gx ? @"GX Draw" : @"Utility Draw";
   if (s_state.labels && s_state.current.label != label)
   {
      s_state.current.label = label;
      [enc setLabel:label];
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
      [enc setViewport:s_state.next.viewport];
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
      [enc setScissorRect:rect];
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
      [enc setFragmentTextures:&s_state.next.textures[range.location] withRange:range];
   }
   dirty = s_state.dirty_samplers & pipeline->uses.samplers;
   if (dirty)
   {
      const NSRange range = range_of_bits(dirty);
      s_state.dirty_samplers &= ~dirty;
      [enc setFragmentSamplerStates:&s_state.next.samplers[range.location]
                       lodMinClamps:&s_state.next.min_lod[range.location]
                       lodMaxClamps:&s_state.next.max_lod[range.location]
                          withRange:range];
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
   id<MTLComputeCommandEncoder> enc;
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
      [enc setComputePipelineState:shader->state];
   }
   dirty = s_state.dirty_textures & shader->textures;
   s_state.dirty_textures &= ~dirty;
   /* a few of either set and none between: one range each */
   if (dirty & sampled)
   {
      const NSRange range = range_of_bits(dirty & sampled);
      [enc setTextures:&s_state.next.textures[range.location] withRange:range];
   }
   if (dirty & ~sampled)
   {
      const NSRange range = range_of_bits(dirty & ~sampled);
      [enc setTextures:&s_state.next.textures[range.location] withRange:range];
   }
   dirty = s_state.dirty_samplers & shader->samplers;
   if (dirty)
   {
      const NSRange range = range_of_bits(dirty);
      s_state.dirty_samplers &= ~dirty;
      [enc setSamplerStates:&s_state.next.samplers[range.location]
               lodMinClamps:&s_state.next.min_lod[range.location]
               lodMaxClamps:&s_state.next.max_lod[range.location]
                  withRange:range];
   }
   if (!(s_state.has & HAS_UTILITY_VS_UNIFORMS) && (shader->buffers & 1u))
   {
      s_state.has |= HAS_UTILITY_VS_UNIFORMS;
      [enc setBytes:s_state.next.utility length:s_state.next.utility_size atIndex:0];
   }
   if (!(s_state.has & HAS_TEXELS) && (shader->buffers & ((1u << 2) | (1u << 3))))
   {
      s_state.has |= HAS_TEXELS;
      [enc setBuffer:s_state.next.texels offset:s_state.next.texel_offset atIndex:2];
      [enc setBuffer:s_state.next.texels offset:s_state.next.palette_offset atIndex:3];
   }
   return true;
}

void mtl_state_draw(uint32_t base_vertex, uint32_t num_vertices)
{
   if (num_vertices && prepare_render())
      [s_state.render drawPrimitives:s_state.next.pipeline->primitive
                         vertexStart:base_vertex
                         vertexCount:num_vertices];
}

void mtl_state_draw_indexed(uint32_t base_index, uint32_t num_indices, uint32_t base_vertex)
{
   /* Metroid Prime draws none at times, which the validation layer refuses */
   if (num_indices && s_state.next.indices && prepare_render())
      [s_state.render drawIndexedPrimitives:s_state.next.pipeline->primitive
                                 indexCount:num_indices
                                  indexType:MTLIndexTypeUInt16
                                indexBuffer:s_state.next.indices
                          indexBufferOffset:base_index * sizeof(uint16_t)
                              instanceCount:1
                                 baseVertex:(NSInteger)base_vertex
                               baseInstance:0];
}

void mtl_state_dispatch(MTLSize group_size, MTLSize groups)
{
   if (prepare_compute())
      [s_state.compute dispatchThreadgroups:groups threadsPerThreadgroup:group_size];
}

void mtl_state_resolve(id<MTLTexture> src, id<MTLTexture> dst, uint32_t layer, uint32_t level)
{
   MTLRenderPassColorAttachmentDescriptor *const color =
      [[s_state.resolve_pass colorAttachments] objectAtIndexedSubscript:0];
   id<MTLRenderCommandEncoder> enc;
   mtl_state_end_pass();
   [color setTexture:src];
   [color setResolveTexture:dst];
   [color setResolveSlice:layer];
   [color setResolveLevel:level];
   enc = [mtl_state_command_buffer() renderCommandEncoderWithDescriptor:s_state.resolve_pass];
   [enc setLabel:@"Multisample Resolve"];
   [enc endEncoding];
   /* the descriptor would keep them */
   [color setTexture:nil];
   [color setResolveTexture:nil];
}
