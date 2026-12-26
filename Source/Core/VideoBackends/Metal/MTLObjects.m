/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLObjects.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gfx/shaders/rslc.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <rthreads/retro_eventcount.h>

#include "Common/AtomicMap.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "Common/Version.h"
#include "VideoBackends/Metal/MTLStateTracker.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderBuild.h"
#include "VideoCommon/ShaderDump.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/VideoConfigC.h"

struct mtl_vertex_format
{
   struct gfx_vertex_format base;
   MTLVertexDescriptor     *descriptor;
};

/* A sampler by the filters, the wraps and the anisotropy, 11 bits of its first word */
#define SAMPLERS         2048u
#define SAMPLER_KEY(tm0) (((tm0) & 0x7f) | (TM0_ANISOTROPY(tm0) << 7))

/* What the pipeline states differ by. Compared by its bytes, which are zeroed first. */
struct pipeline_key
{
   const struct gfx_shader *vertex_shader;
   const struct gfx_shader *pixel_shader;
   /* without what a pipeline state has not */
   uint32_t                 blending;
   uint32_t                 framebuffer;
   uint32_t                 stride;
   /* an MTLPrimitiveTopologyClass */
   uint32_t                 topology;
   /* an offset, and in the other the components less one, the type and whether it is of integers;
    * both 0xff for an attribute that is not there */
   uint8_t                  attributes[15][2];
};

/* A pipeline state, and whether it is there yet: written by the thread that makes it, then only
 * read. It stays while its shaders do, and who asks for it has them. */
struct pipeline_entry
{
   id<MTLRenderPipelineState> state; /* nil once ready where it could not be made */
   struct mtl_pipeline_uses   uses;
   retro_atomic_int_t         ready;
};

/* One of a shader's pipeline states, on its list */
struct shader_pipeline
{
   mpsc_stack_node_t   link; /* first: the list's nodes are these */
   retro_atomic_ptr_t *slot;
};

static struct
{
   id<MTLDepthStencilState> depth_stencils[MTL_DEPTH_STENCILS];
   id<MTLSamplerState>      samplers[SAMPLERS];
   /* struct pipeline_key to struct pipeline_entry */
   atomic_slot_map_t       *pipelines;
   retro_eventcount_t       made; /* an entry became ready */
   /* for the names of those that have none: by enum gfx_pipeline_usage and gfx_shader_stage */
   retro_atomic_int_t       num_pipelines[3];
   retro_atomic_int_t       num_shaders[4];
} s_objects;

/* ---- depth and sampler states */

static MTLCompareFunction compare_function(uint32_t compare)
{
   /* by CompareMode, and for a depth that runs the other way */
   static const MTLCompareFunction functions[2][8] = {
      {MTLCompareFunctionNever, MTLCompareFunctionGreater, MTLCompareFunctionEqual,
       MTLCompareFunctionGreaterEqual, MTLCompareFunctionLess, MTLCompareFunctionNotEqual,
       MTLCompareFunctionLessEqual, MTLCompareFunctionAlways},
      {MTLCompareFunctionNever, MTLCompareFunctionLess, MTLCompareFunctionEqual,
       MTLCompareFunctionLessEqual, MTLCompareFunctionGreater, MTLCompareFunctionNotEqual,
       MTLCompareFunctionGreaterEqual, MTLCompareFunctionAlways}
   };
   return functions[g_backend_info.bSupportsReversedDepthRange][compare & 7];
}

static bool depth_stencils_create(void)
{
   static const char names[8][7] = {
      "Never", "Less", "Equal", "LEqual", "Greater", "NEqual", "GEqual", "Always"};
   MTLDepthStencilDescriptor *desc = [MTLDepthStencilDescriptor new];
   uint32_t i;
   for (i = 0; i < MTL_DEPTH_STENCILS; i++)
   {
      [desc setDepthWriteEnabled:(i & 1) ? YES : NO];
      [desc setDepthCompareFunction:compare_function(i >> 1)];
      [desc setLabel:[NSString stringWithFormat:@"DSS %s%s", names[i >> 1],
                                                (i & 1) ? "+Write" : ""]];
      s_objects.depth_stencils[i] = [g_mtl.device newDepthStencilStateWithDescriptor:desc];
      if (!s_objects.depth_stencils[i])
         break;
   }
   [desc release];
   return i == MTL_DEPTH_STENCILS;
}

id<MTLDepthStencilState> mtl_depth_stencil(uint32_t depth_stencil)
{
   return s_objects.depth_stencils[depth_stencil];
}

static id<MTLSamplerState> sampler_new(uint32_t tm0)
{
   /* by WrapMode; there is no fourth */
   static const MTLSamplerAddressMode wraps[4] = {
      MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeRepeat,
      MTLSamplerAddressModeMirrorRepeat, MTLSamplerAddressModeRepeat};
   const unsigned anisotropy = 1u << MIN(TM0_ANISOTROPY(tm0), 4u);
   id<MTLSamplerState> sampler;
   @autoreleasepool
   {
      MTLSamplerDescriptor *desc = [MTLSamplerDescriptor new];
      [desc setMinFilter:TM0_MIN_LINEAR(tm0) ? MTLSamplerMinMagFilterLinear
                                             : MTLSamplerMinMagFilterNearest];
      [desc setMagFilter:TM0_MAG_LINEAR(tm0) ? MTLSamplerMinMagFilterLinear
                                             : MTLSamplerMinMagFilterNearest];
      [desc setMipFilter:TM0_MIP_LINEAR(tm0) ? MTLSamplerMipFilterLinear
                                             : MTLSamplerMipFilterNearest];
      [desc setSAddressMode:wraps[TM0_WRAP_U(tm0)]];
      [desc setTAddressMode:wraps[TM0_WRAP_V(tm0)]];
      [desc setMaxAnisotropy:anisotropy];
      [desc setLabel:[NSString stringWithFormat:@"%s%s%s %c%c%u",
                                                TM0_MIN_LINEAR(tm0) ? "Ln" : "Pt",
                                                TM0_MAG_LINEAR(tm0) ? "Ln" : "Pt",
                                                TM0_MIP_LINEAR(tm0) ? "Ln" : "Pt",
                                                "CRMR"[TM0_WRAP_U(tm0)],
                                                "CRMR"[TM0_WRAP_V(tm0)], anisotropy]];
      sampler = [g_mtl.device newSamplerStateWithDescriptor:desc];
      [desc release];
   }
   return sampler;
}

id<MTLSamplerState> mtl_sampler(uint32_t tm0)
{
   id<MTLSamplerState> *const sampler = &s_objects.samplers[SAMPLER_KEY(tm0)];
   if (!*sampler)
      *sampler = sampler_new(tm0);
   return *sampler;
}

void mtl_samplers_clear(void)
{
   uint32_t i;
   for (i = 0; i < SAMPLERS; i++)
   {
      [s_objects.samplers[i] release];
      s_objects.samplers[i] = nil;
   }
}

/* ---- what functions read */

/* Notes the indices the arguments are at. A vertex function has neither textures nor samplers. */
static void note_arguments(NSArray *arguments, uint32_t *textures, uint32_t *samplers,
      uint32_t *buffers)
{
   const NSUInteger count = [arguments count];
   NSUInteger i;
   for (i = 0; i < count; i++)
   {
      MTLArgument *const argument = [arguments objectAtIndex:i];
      const NSUInteger index      = [argument index];
      const NSUInteger length     = [argument arrayLength];
      const MTLArgumentType type  = [argument type];
      uint32_t *bits              = NULL;
      if (type == MTLArgumentTypeBuffer)
         bits = buffers;
      else if (type == MTLArgumentTypeTexture)
         bits = textures;
      else if (type == MTLArgumentTypeSampler)
         bits = samplers;
      else
         continue;
      if (!bits || index + length > 32)
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "A Metal function wants %s at %u, which nothing is bound at",
               [[argument name] UTF8String], (unsigned)index);
      else if (length)
         *bits |= (0xffffffffu >> (32 - length)) << index;
   }
}

/* ---- shaders */

/* The stages' headers. A binding is the Metal index the resource is bound at, as rslc prints it:
 * the vertex stage's uniform blocks at buffers 1 and 2 (that of expanded lines and points), the
 * vertices it loads itself at 0; the pixel stage's blocks at 0 and 1, the bounding box at 2;
 * textures and samplers at their own; compute's block at 0, its buffers at 2 and 3, and its images
 * after the eight samplers. */
#define HEADER_TYPES                                                                              \
   "// hlsl to glsl function translation\n"                                                       \
   "#define API_METAL 1\n"                                                                        \
   "#define float2 vec2\n"                                                                        \
   "#define float3 vec3\n"                                                                        \
   "#define float4 vec4\n"                                                                        \
   "#define uint2 uvec2\n"                                                                        \
   "#define uint3 uvec3\n"                                                                        \
   "#define uint4 uvec4\n"                                                                        \
   "#define int2 ivec2\n"                                                                         \
   "#define int3 ivec3\n"                                                                         \
   "#define int4 ivec4\n"                                                                         \
   "#define frac fract\n"                                                                         \
   "#define lerp mix\n"

/* The vertex and the pixel stage's */
#define HEADER_DRAWN                                                                              \
   "#version 450 core\n"                                                                          \
   "#define ATTRIBUTE_LOCATION(x) layout(location = x)\n"                                         \
   "#define FRAGMENT_OUTPUT_LOCATION(x) layout(location = x)\n"                                   \
   "#define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y) layout(location = x, index = y)\n"             \
   "#define SAMPLER_BINDING(x) layout(binding = x)\n"                                             \
   "#define TEXEL_BUFFER_BINDING(x) layout(binding = (x + 8))\n"                                  \
   "#define VARYING_LOCATION(x) layout(location = x)\n"                                           \
   "#define FORCE_EARLY_Z layout(early_fragment_tests) in\n" HEADER_TYPES                         \
   "// These were changed in Vulkan\n"                                                            \
   "#define gl_VertexID gl_VertexIndex\n"                                                         \
   "#define gl_InstanceID gl_InstanceIndex\n"

static const char s_vertex_header[] =
   HEADER_DRAWN
   "#define UBO_BINDING(packing, x) layout(packing, binding = (1 + (x) / 4))\n"
   "#define SSBO_BINDING(x) layout(std430, binding = ((x) - 1))\n";

static const char s_pixel_header[] =
   HEADER_DRAWN
   "#define UBO_BINDING(packing, x) layout(packing, binding = ((x) - 1))\n"
   "#define SSBO_BINDING(x) layout(std430, binding = ((x) + 2))\n"
   "#define INPUT_ATTACHMENT_BINDING(x, y, z) "
   "layout(set = x, binding = y, input_attachment_index = z)\n"
   "// Metal framebuffer fetch helpers.\n"
   "#define FB_FETCH_VALUE subpassLoad(in_ocol0)\n";

static const char s_compute_header[] =
   "#version 450 core\n"
   "#define UBO_BINDING(packing, x) layout(packing, binding = ((x) - 1))\n"
   "#define SAMPLER_BINDING(x) layout(binding = x)\n"
   "#define SSBO_BINDING(x) layout(std430, binding = ((x) + 2))\n"
   "#define IMAGE_BINDING(format, x) layout(format, binding = (8 + (x)))\n" HEADER_TYPES;

/* The bounding box's subgroup reduction, where the GPU has simdgroup functions, which rslc prints
 * it with */
static const char s_subgroup_header[] =
   "#extension GL_KHR_shader_subgroup_basic : enable\n"
   "#extension GL_KHR_shader_subgroup_arithmetic : enable\n"
   "#define SUPPORTS_SUBGROUP_REDUCTION 1\n"
   "#define IS_HELPER_INVOCATION gl_HelperInvocation\n"
   "#define IS_FIRST_ACTIVE_INVOCATION (subgroupElect())\n"
   "#define SUBGROUP_MIN(value) value = subgroupMin(value)\n"
   "#define SUBGROUP_MAX(value) value = subgroupMax(value)\n";

/* What the generators make has variables that are not used, and switches that Metal's compiler
 * does not see are exhaustive */
static const char s_msl_header[] =
   "#pragma clang diagnostic ignored \"-Wunused-variable\"\n"
   "#pragma clang diagnostic ignored \"-Wreturn-type\"\n";

/* The ubershaders' lighting loop is unrolled whatever the compiler makes of it: that takes far
 * fewer registers on AMD */
static const char s_loop[]   = "for (uint chan = 0u; chan < 2u; chan++)";
static const char s_unroll[] = "_Pragma(\"unroll\") ";

/* Takes compiled apart around the loops, into a block of its own with the header in front; NULL
 * when out of memory */
static char *msl_finish(const char *compiled, size_t compiled_len, size_t *len)
{
   const char *const end = compiled + compiled_len;
   const char *at        = compiled;
   const char *loop;
   size_t loops = 0;
   char *msl, *out;

   while ((loop = strstr(at, s_loop)))
   {
      loops++;
      at = loop + sizeof(s_loop) - 1;
   }
   *len = sizeof(s_msl_header) - 1 + compiled_len + loops * (sizeof(s_unroll) - 1);
   msl  = (char*)malloc(*len + 1);
   if (!msl)
      return NULL;

   memcpy(msl, s_msl_header, sizeof(s_msl_header) - 1);
   out = msl + sizeof(s_msl_header) - 1;
   at  = compiled;
   while (loops--)
   {
      loop = strstr(at, s_loop);
      memcpy(out, at, (size_t)(loop - at));
      out += loop - at;
      memcpy(out, s_unroll, sizeof(s_unroll) - 1);
      out += sizeof(s_unroll) - 1;
      memcpy(out, s_loop, sizeof(s_loop) - 1);
      out += sizeof(s_loop) - 1;
      at = loop + sizeof(s_loop) - 1;
   }
   memcpy(out, at, (size_t)(end - at));
   out[end - at] = '\0';
   return msl;
}

static const char *stage_name(uint32_t stage)
{
   static const char names[4][3] = {"vs", "gs", "ps", "cs"};
   return names[stage & 3];
}

/* False for a stage Metal has not */
static bool rslc_stage_of(uint32_t stage, enum rslc_stage *out)
{
   switch (stage)
   {
      case GFX_STAGE_VERTEX:
         *out = RSLC_STAGE_VERTEX;
         return true;
      case GFX_STAGE_PIXEL:
         *out = RSLC_STAGE_FRAGMENT;
         return true;
      case GFX_STAGE_COMPUTE:
         *out = RSLC_STAGE_COMPUTE;
         return true;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Metal has no geometry shaders");
         return false;
   }
}

/* MSL 2.3, for framebuffer fetch and the simdgroup reductions */
static void opts_init(struct rslc_opts *opts, char *err, size_t err_cap)
{
   memset(opts, 0, sizeof(*opts));
   opts->dst     = RSLC_DST_MSL;
   opts->version = 23;
   opts->err     = err;
   opts->err_cap = err_cap;
   err[0]        = '\0';
}

/* Into a file for whoever looks into it, said where */
static void dump_shader(uint32_t stage, const char *name, const char *msl, const char *what,
      NSError *error)
{
   char path[PATH_MAX_LENGTH];
   FILE *file;
   shader_dump_path(path, sizeof(path), stage_name(stage));
   common_file_create_full_path(path);
   file = fopen(path, "w");
   if (file)
   {
      fprintf(file, "%s\n/*\n%s %s\nError:\n%s\n\nDolphin Version: %s\nVideo Backend: %s\n*/\n",
            msl, what, name, error ? [[error localizedDescription] UTF8String] : "none",
            common_scm_rev_str(), video_backend_config_name());
      fclose(file);
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "%s %s (written to %s)", what, name, path);
}

static NSString *shader_label(uint32_t stage, const char *name, size_t name_len)
{
   static const char kinds[4][9] = {"Vertex", "Geometry", "Pixel", "Compute"};
   if (name_len)
      return [[[NSString alloc] initWithBytes:name length:name_len encoding:NSUTF8StringEncoding]
            autorelease];
   return [NSString stringWithFormat:@"%s shader %d", kinds[stage & 3],
                    retro_atomic_fetch_add_int(&s_objects.num_shaders[stage & 3], 1)];
}

/* The pipeline state of a compute shader whose function is there */
static bool compute_pipeline_create(struct mtl_compute_shader *shader, NSString *label,
      NSError **error)
{
   MTLComputePipelineDescriptor *const desc   = [MTLComputePipelineDescriptor new];
   MTLAutoreleasedComputePipelineReflection reflection = nil;
   [desc setComputeFunction:shader->shader.function];
   [desc setLabel:label];
   shader->state = [g_mtl.device newComputePipelineStateWithDescriptor:desc
                                                               options:MTLPipelineOptionArgumentInfo
                                                            reflection:&reflection
                                                                 error:error];
   [desc release];
   if (!shader->state)
      return false;
   note_arguments([reflection arguments], &shader->textures, &shader->samplers, &shader->buffers);
   return true;
}

static void mtl_shader_delete(struct gfx_shader *base);

/* Takes msl's block: the shader keeps it, or it is freed */
static struct gfx_shader *shader_from_msl(uint32_t stage, char *msl, size_t msl_len,
      const char *name, size_t name_len)
{
   const bool compute = stage == GFX_STAGE_COMPUTE;
   struct mtl_shader *shader;
   const char *failed = NULL;
   if (!msl)
      return NULL;
   shader = (struct mtl_shader*)calloc(1,
         compute ? sizeof(struct mtl_compute_shader) : sizeof(*shader));
   if (!shader)
   {
      free(msl);
      return NULL;
   }
   shader->base.stage = stage;
   shader->msl        = msl;
   shader->msl_len    = msl_len;
   mpsc_stack_init(&shader->pipelines);

   @autoreleasepool
   {
      NSString *const label = shader_label(stage, name, name_len);
      NSError *error        = nil;
      /* read where it is */
      NSString *const source = [[NSString alloc] initWithBytesNoCopy:msl
                                                              length:msl_len
                                                            encoding:NSUTF8StringEncoding
                                                        freeWhenDone:NO];
      id<MTLLibrary> library = source
         ? [g_mtl.device newLibraryWithSource:source options:nil error:&error] : nil;
      if (!library)
         failed = "Failed to compile";
      else
      {
         [library setLabel:label];
         shader->function = [library newFunctionWithName:@"main0"];
         [shader->function setLabel:label];
         if (!shader->function)
            failed = "There is no main0 function in";
         else if (compute
               && !compute_pipeline_create((struct mtl_compute_shader*)shader, label, &error))
            failed = "Failed to make a pipeline of";
      }
      if (failed)
         dump_shader(stage, [label UTF8String], msl, failed, error);
      [library release];
      [source release];
   }
   if (!failed)
      return &shader->base;
   mtl_shader_delete(&shader->base);
   return NULL;
}

/* What rslc made, whose block is released */
static struct gfx_shader *shader_from_result(uint32_t stage, const struct rslc_result *result,
      const char *name, size_t name_len)
{
   size_t len;
   char *const msl = msl_finish(result->text, result->text_len, &len);
   shader_arena_blob_release(result->blob);
   return shader_from_msl(stage, msl, len, name, name_len);
}

static struct gfx_shader *mtl_create_shader_from_source(struct gfx_device *self, uint32_t stage,
      struct shader_text *source, const char *name, size_t name_len)
{
   const char *parts[4];
   int count = 0;
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   enum rslc_stage rstage;
   const char *text;
   size_t len;
   (void)self;

   if (!rslc_stage_of(stage, &rstage))
      return NULL;
   if (stage == GFX_STAGE_VERTEX)
      parts[count++] = s_vertex_header;
   else if (stage == GFX_STAGE_PIXEL)
      parts[count++] = s_pixel_header;
   else
      parts[count++] = s_compute_header;
   if (g_mtl.subgroup_ops)
      parts[count++] = s_subgroup_header;
   if (driver_has_bug(DRIVER_BUG_INVERTED_IS_HELPER))
      parts[count++] = "#define gl_HelperInvocation !gl_HelperInvocation "
                       "// Work around broken AMD Metal driver\n";
   if (driver_has_bug(DRIVER_BUG_BROKEN_SUBGROUP_OPS_WITH_DISCARD))
      parts[count++] = "#define BROKEN_SUBGROUP_WITH_DISCARD 1\n";

   text = shader_text_prepend_parts(source, parts, count, &len);
   if (!text)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "The %s shader's header does not fit in front of it", stage_name(stage));
      return NULL;
   }
   len += shader_text_len(source);
   opts_init(&opts, err, sizeof(err));
   for (;;)
   {
      err[0] = '\0';
      shader_arena_use(&opts);
      if (rslc_compile(text, len, rstage, &opts, &result))
         return shader_from_result(stage, &result, name, name_len);
      if (!shader_arena_grow(err))
         break;
   }
   shader_dump_failed(stage_name(stage), text, len, err);
   return NULL;
}

static struct gfx_shader *mtl_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   char err[1024];
   struct rslc_opts opts;
   struct rslc_result result;
   enum rslc_stage rstage;
   /* what the text's header says of the device and its driver's bugs */
   unsigned flags = 0;
   (void)self;

   if (!rslc_stage_of(stage, &rstage))
      return NULL;
   if (g_mtl.subgroup_ops)
      flags |= SHADER_BUILD_SUBGROUP;
   if (driver_has_bug(DRIVER_BUG_INVERTED_IS_HELPER))
      flags |= SHADER_BUILD_INVERTED_HELPER;
   if (driver_has_bug(DRIVER_BUG_BROKEN_SUBGROUP_OPS_WITH_DISCARD))
      flags |= SHADER_BUILD_SUBGROUP_BROKEN_DISCARD;

   opts_init(&opts, err, sizeof(err));
   if (!shader_build_compile(fn, arg, rstage, SHADER_BUILD_METAL, flags, &opts, &result))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to build %s shader %.*s: %s", stage_name(stage), (int)name_len,
            name ? name : "", err);
      return NULL;
   }
   return shader_from_result(stage, &result, name, name_len);
}

/* Of what mtl_shader_get_binary gave */
static struct gfx_shader *mtl_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len)
{
   char *const msl = (char*)malloc(length + 1);
   (void)self;
   if (!msl)
      return NULL;
   memcpy(msl, data, length);
   msl[length] = '\0';
   return shader_from_msl(stage, msl, length, name, name_len);
}

static const uint8_t *mtl_shader_get_binary(const struct gfx_shader *base, size_t *size)
{
   const struct mtl_shader *const shader = (const struct mtl_shader*)base;
   *size = shader->msl_len;
   return (const uint8_t*)shader->msl;
}

static void entry_free(struct pipeline_entry *entry)
{
   if (!entry)
      return;
   [entry->state release];
   free(entry);
}

/* No pipeline is made with it any more, but another shader could be at its address: its pipeline
 * states go. Each is on two shaders' lists, and the first to go takes it. */
static void mtl_shader_delete(struct gfx_shader *base)
{
   struct mtl_shader *const shader = (struct mtl_shader*)base;
   mpsc_stack_node_t *node;
   if (!shader)
      return;
   node = mpsc_stack_drain(&shader->pipelines);
   while (node)
   {
      struct shader_pipeline *const item = (struct shader_pipeline*)node;
      node = node->next;
      entry_free((struct pipeline_entry*)retro_atomic_exchange_ptr(item->slot, NULL));
      free(item);
   }
   if (base->stage == GFX_STAGE_COMPUTE)
   {
      struct mtl_compute_shader *const compute = (struct mtl_compute_shader*)shader;
      mtl_state_forget_compute_shader(compute);
      [compute->state release];
   }
   [shader->function release];
   free(shader->msl);
   free(shader);
}

/* ---- vertex formats */

/* Each type's are in a row, from one component to four, but for the ones of one */
static MTLVertexFormat vertex_format(const struct gfx_attribute *attribute)
{
   static const MTLVertexFormat formats[2][4][4] = {
      {{MTLVertexFormatUCharNormalized, MTLVertexFormatUChar2Normalized,
        MTLVertexFormatUChar3Normalized, MTLVertexFormatUChar4Normalized},
       {MTLVertexFormatCharNormalized, MTLVertexFormatChar2Normalized,
        MTLVertexFormatChar3Normalized, MTLVertexFormatChar4Normalized},
       {MTLVertexFormatUShortNormalized, MTLVertexFormatUShort2Normalized,
        MTLVertexFormatUShort3Normalized, MTLVertexFormatUShort4Normalized},
       {MTLVertexFormatShortNormalized, MTLVertexFormatShort2Normalized,
        MTLVertexFormatShort3Normalized, MTLVertexFormatShort4Normalized}},
      {{MTLVertexFormatUChar, MTLVertexFormatUChar2, MTLVertexFormatUChar3,
        MTLVertexFormatUChar4},
       {MTLVertexFormatChar, MTLVertexFormatChar2, MTLVertexFormatChar3, MTLVertexFormatChar4},
       {MTLVertexFormatUShort, MTLVertexFormatUShort2, MTLVertexFormatUShort3,
        MTLVertexFormatUShort4},
       {MTLVertexFormatShort, MTLVertexFormatShort2, MTLVertexFormatShort3,
        MTLVertexFormatShort4}}
   };
   static const MTLVertexFormat floats[4] = {MTLVertexFormatFloat, MTLVertexFormatFloat2,
      MTLVertexFormatFloat3, MTLVertexFormatFloat4};
   const uint32_t type = attribute->type & 7;
   const int components = attribute->components - 1;
   if (components < 0 || components > 3)
      return MTLVertexFormatInvalid;
   return type < 4 ? formats[attribute->integer][type][components] : floats[components];
}

static void set_attributes(MTLVertexDescriptor *descriptor, uint32_t location,
      const struct gfx_attribute *attributes, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      MTLVertexAttributeDescriptor *desc;
      if (!attributes[i].enable)
         continue;
      desc = [[descriptor attributes] objectAtIndexedSubscript:location + i];
      [desc setFormat:vertex_format(&attributes[i])];
      [desc setOffset:(NSUInteger)attributes[i].offset];
      [desc setBufferIndex:0];
   }
}

static struct gfx_vertex_format *mtl_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   struct mtl_vertex_format *const format =
      (struct mtl_vertex_format*)calloc(1, sizeof(*format));
   (void)self;
   if (!format)
      return NULL;
   format->base.decl = *decl;
   @autoreleasepool
   {
      format->descriptor = [MTLVertexDescriptor new];
      [[[format->descriptor layouts] objectAtIndexedSubscript:0]
            setStride:(NSUInteger)decl->stride];
      set_attributes(format->descriptor, GFX_ATTRIB_POSITION, &decl->position, 1);
      set_attributes(format->descriptor, GFX_ATTRIB_POSITION_MATRIX, &decl->posmtx, 1);
      set_attributes(format->descriptor, GFX_ATTRIB_NORMAL, decl->normals, 3);
      set_attributes(format->descriptor, GFX_ATTRIB_COLOR0, decl->colors, 2);
      set_attributes(format->descriptor, GFX_ATTRIB_TEXCOORD0, decl->texcoords, 8);
   }
   return &format->base;
}

static void mtl_vertex_format_delete(struct gfx_vertex_format *base)
{
   if (!base)
      return;
   [((struct mtl_vertex_format*)base)->descriptor release];
   free(base);
}

/* ---- pipelines */

/* An ubershader's is of every primitive */
static MTLPrimitiveTopologyClass topology_of(const struct gfx_pipeline_config *config)
{
   static const MTLPrimitiveTopologyClass classes[4] = {MTLPrimitiveTopologyClassPoint,
      MTLPrimitiveTopologyClassLine, MTLPrimitiveTopologyClassTriangle,
      MTLPrimitiveTopologyClassTriangle};
   if (config->usage == GFX_PIPELINE_GX_UBER)
      return MTLPrimitiveTopologyClassUnspecified;
   return classes[RS_PRIMITIVE(config->rasterization)];
}

static void key_attributes(uint8_t (*out)[2], const struct gfx_attribute *attributes, int count)
{
   int i;
   for (i = 0; i < count; i++)
   {
      if (attributes[i].enable)
      {
         out[i][0] = (uint8_t)attributes[i].offset;
         out[i][1] = (uint8_t)(((attributes[i].components - 1) & 3)
               | ((attributes[i].type & 7) << 2) | (attributes[i].integer ? 0x20 : 0));
      }
      else
         out[i][0] = out[i][1] = 0xff;
   }
}

static void key_init(struct pipeline_key *key, const struct gfx_pipeline_config *config)
{
   /* the updates; and the rest, but for the logic op, which there is none of */
   const uint32_t updates = 3u << 3;
   const uint32_t blend   = updates | 1u | (0x7fffu << 5);
   memset(key, 0, sizeof(*key));
   key->vertex_shader = config->vertex_shader;
   key->pixel_shader  = config->pixel_shader;
   key->blending      = config->blending & (BS_BLEND(config->blending) ? blend : updates);
   key->framebuffer   = config->framebuffer & 0xffffffu;
   key->topology      = (uint32_t)topology_of(config);
   if (config->vertex_format)
   {
      const struct gfx_vertex_decl *const decl = &config->vertex_format->decl;
      key->stride = (uint32_t)decl->stride;
      key_attributes(&key->attributes[0], &decl->position, 1);
      key_attributes(&key->attributes[1], decl->normals, 3);
      key_attributes(&key->attributes[4], decl->colors, 2);
      key_attributes(&key->attributes[6], decl->texcoords, 8);
      key_attributes(&key->attributes[14], &decl->posmtx, 1);
   }
}

static MTLBlendFactor src_factor(uint32_t factor, uint32_t dual_src)
{
   /* by SrcBlendFactor */
   static const MTLBlendFactor factors[2][8] = {
      {MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorDestinationColor,
       MTLBlendFactorOneMinusDestinationColor, MTLBlendFactorSourceAlpha,
       MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationAlpha,
       MTLBlendFactorOneMinusDestinationAlpha},
      {MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorDestinationColor,
       MTLBlendFactorOneMinusDestinationColor, MTLBlendFactorSource1Alpha,
       MTLBlendFactorOneMinusSource1Alpha, MTLBlendFactorDestinationAlpha,
       MTLBlendFactorOneMinusDestinationAlpha}
   };
   return factors[dual_src][factor];
}

/* A DstBlendFactor is a SrcBlendFactor but for the two that are of the other's color */
static MTLBlendFactor dst_factor(uint32_t factor, uint32_t dual_src)
{
   if (factor == 2)
      return MTLBlendFactorSourceColor;
   if (factor == 3)
      return MTLBlendFactorOneMinusSourceColor;
   return src_factor(factor, dual_src);
}

static void set_blending(MTLRenderPipelineColorAttachmentDescriptor *color, uint32_t state)
{
   const uint32_t dual_src = BS_DUAL_SRC(state);
   MTLColorWriteMask mask  = MTLColorWriteMaskNone;
   if (BS_COLOR_UPDATE(state))
      mask |= MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
   if (BS_ALPHA_UPDATE(state))
      mask |= MTLColorWriteMaskAlpha;
   [color setWriteMask:mask];
   if (!BS_BLEND(state))
      return;
   [color setBlendingEnabled:YES];
   [color setSourceRGBBlendFactor:src_factor(BS_SRC(state), dual_src)];
   [color setSourceAlphaBlendFactor:src_factor(BS_SRC_A(state), dual_src)];
   [color setDestinationRGBBlendFactor:dst_factor(BS_DST(state), dual_src)];
   [color setDestinationAlphaBlendFactor:dst_factor(BS_DST_A(state), dual_src)];
   [color setRgbBlendOperation:BS_SUBTRACT(state) ? MTLBlendOperationReverseSubtract
                                                  : MTLBlendOperationAdd];
   [color setAlphaBlendOperation:BS_SUBTRACT_A(state) ? MTLBlendOperationReverseSubtract
                                                      : MTLBlendOperationAdd];
}

static void dump_blend(FILE *file, const char *name, uint32_t src, uint32_t dst, uint32_t subtract)
{
   if (subtract)
      fprintf(file, "%s: dst * %u - src * %u\n", name, (unsigned)dst, (unsigned)src);
   else
      fprintf(file, "%s: src * %u + dst * %u\n", name, (unsigned)src, (unsigned)dst);
}

static void dump_pipeline(const struct gfx_pipeline_config *config, NSError *error)
{
   const struct mtl_shader *const vs = (const struct mtl_shader*)config->vertex_shader;
   const struct mtl_shader *const ps = (const struct mtl_shader*)config->pixel_shader;
   const uint32_t blending           = config->blending;
   const char *const reason = error ? [[error localizedDescription] UTF8String] : "none";
   char path[PATH_MAX_LENGTH];
   FILE *file;
   shader_dump_path(path, sizeof(path), "pipeline");
   common_file_create_full_path(path);
   file = fopen(path, "w");
   if (file)
   {
      fprintf(file, "=============== Error ===============\n%s\n", reason);
      fprintf(file, "============== Pipeline =============\nVS: %s\nPS: %s\n",
            [[vs->function label] UTF8String], [[ps->function label] UTF8String]);
      fprintf(file, "Color Format: %u\nDepth Format: %u\nSample Count: %u\n",
            (unsigned)FB_COLOR_FORMAT(config->framebuffer),
            (unsigned)FB_DEPTH_FORMAT(config->framebuffer),
            (unsigned)FB_SAMPLES(config->framebuffer));
      fprintf(file, "Write Color: %u, Alpha: %u\n", (unsigned)BS_COLOR_UPDATE(blending),
            (unsigned)BS_ALPHA_UPDATE(blending));
      if (BS_BLEND(blending))
      {
         dump_blend(file, "Color Blend", BS_SRC(blending), BS_DST(blending),
               BS_SUBTRACT(blending));
         dump_blend(file, "Alpha Blend", BS_SRC_A(blending), BS_DST_A(blending),
               BS_SUBTRACT_A(blending));
         fprintf(file, "Blend Dual Source: %u\n", (unsigned)BS_DUAL_SRC(blending));
      }
      else
         fprintf(file, "Blend Disabled\n");
      fprintf(file, "========= Vertex Shader MSL =========\n%s\n", vs->msl);
      fprintf(file, "========== Pixel Shader MSL =========\n%s\n", ps->msl);
      fclose(file);
   }
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Failed to make a Metal pipeline of %s and %s, written to %s: %s",
         [[vs->function label] UTF8String], [[ps->function label] UTF8String], path, reason);
}

/* The state goes into entry, or stays nil */
static void entry_make(struct pipeline_entry *entry, const struct gfx_pipeline_config *config)
{
   static const char kinds[3][8]   = {"GX", "GX Uber", "Utility"};
   const uint32_t color_format     = FB_COLOR_FORMAT(config->framebuffer);
   const uint32_t depth_format     = FB_DEPTH_FORMAT(config->framebuffer);
   const uint32_t kind             = MIN(config->usage, (uint32_t)GFX_PIPELINE_UTILITY);

   if (color_format == GFX_TEXFMT_UNDEFINED && depth_format == GFX_TEXFMT_UNDEFINED)
   {
      /* the driver of Intel's HD 4000 asserts on these */
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "A pipeline that draws to nothing was asked for");
      return;
   }
   @autoreleasepool
   {
      MTLAutoreleasedRenderPipelineReflection reflection = nil;
      NSError *error                                     = nil;
      MTLRenderPipelineDescriptor *const desc            = [MTLRenderPipelineDescriptor new];
      MTLRenderPipelineColorAttachmentDescriptor *const color =
         [[desc colorAttachments] objectAtIndexedSubscript:0];

      [desc setLabel:[NSString stringWithFormat:@"%s Pipeline %d", kinds[kind],
                               retro_atomic_fetch_add_int(&s_objects.num_pipelines[kind], 1)]];
      [desc setVertexFunction:((const struct mtl_shader*)config->vertex_shader)->function];
      [desc setFragmentFunction:((const struct mtl_shader*)config->pixel_shader)->function];
      if (config->vertex_format)
         [desc setVertexDescriptor:((const struct mtl_vertex_format*)config->vertex_format)
                                         ->descriptor];
      [desc setInputPrimitiveTopology:topology_of(config)];
      set_blending(color, config->blending);
      [desc setRasterSampleCount:FB_SAMPLES(config->framebuffer)];
      [color setPixelFormat:mtl_pixel_format(color_format)];
      [desc setDepthAttachmentPixelFormat:mtl_pixel_format(depth_format)];
      if (gfx_format_is_stencil(depth_format))
         [desc setStencilAttachmentPixelFormat:mtl_pixel_format(depth_format)];

      entry->state =
         [g_mtl.device newRenderPipelineStateWithDescriptor:desc
                                                    options:MTLPipelineOptionArgumentInfo
                                                 reflection:&reflection
                                                      error:&error];
      if (entry->state)
      {
         note_arguments([reflection vertexArguments], NULL, NULL, &entry->uses.vertex_buffers);
         note_arguments([reflection fragmentArguments], &entry->uses.textures,
               &entry->uses.samplers, &entry->uses.fragment_buffers);
      }
      else
         dump_pipeline(config, error);
      [desc release];
   }
}

/* False when out of memory */
static bool shader_note_pipeline(const struct gfx_shader *shader, struct shader_pipeline *item,
      retro_atomic_ptr_t *slot)
{
   if (!item)
      return false;
   item->slot = slot;
   mpsc_stack_push(&((struct mtl_shader*)shader)->pipelines, &item->link);
   return true;
}

/* The pipeline state for config, made by the first thread to ask, which others wait for: lent, as
 * it stays while the shaders do. NULL when out of memory. */
static const struct pipeline_entry *entry_get(const struct gfx_pipeline_config *config)
{
   struct pipeline_entry *entry;
   struct pipeline_key key;
   retro_atomic_ptr_t *slot;

   key_init(&key, config);
   slot = atomic_slot_map_slot(s_objects.pipelines, &key, sizeof(key));
   if (!slot)
      return NULL;
   entry = (struct pipeline_entry*)retro_atomic_load_acquire_ptr(slot);
   if (!entry)
   {
      struct pipeline_entry *const made = (struct pipeline_entry*)calloc(1, sizeof(*made));
      struct shader_pipeline *const of_vs = (struct shader_pipeline*)malloc(sizeof(*of_vs));
      struct shader_pipeline *const of_ps = (struct shader_pipeline*)malloc(sizeof(*of_ps));
      if (made && of_vs && of_ps)
      {
         retro_atomic_int_init(&made->ready, 0);
         /* the place is taken first: other threads know that it is being made */
         if (retro_atomic_cas_ptr(slot, NULL, made))
         {
            shader_note_pipeline(config->vertex_shader, of_vs, slot);
            shader_note_pipeline(config->pixel_shader, of_ps, slot);
            entry_make(made, config);
            retro_atomic_store_release_int(&made->ready, 1);
            retro_eventcount_notify(&s_objects.made);
            return made;
         }
      }
      free(made);
      free(of_vs);
      free(of_ps);
      entry = (struct pipeline_entry*)retro_atomic_load_acquire_ptr(slot);
      if (!entry)
         return NULL;
   }
   while (!retro_atomic_load_acquire_int(&entry->ready))
   {
      const int key_of_wait = retro_eventcount_prepare_wait(&s_objects.made);
      if (retro_atomic_load_acquire_int(&entry->ready))
      {
         retro_eventcount_cancel_wait(&s_objects.made);
         break;
      }
      retro_eventcount_commit_wait(&s_objects.made, key_of_wait);
   }
   return entry;
}

static struct gfx_pipeline *mtl_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data, size_t cache_data_length)
{
   /* by PrimitiveType, and CullMode: what is culled whole does not get here */
   static const MTLPrimitiveType primitives[4] = {MTLPrimitiveTypePoint, MTLPrimitiveTypeLine,
      MTLPrimitiveTypeTriangle, MTLPrimitiveTypeTriangleStrip};
   static const MTLCullMode culls[4] = {
      MTLCullModeNone, MTLCullModeBack, MTLCullModeFront, MTLCullModeNone};
   const struct pipeline_entry *entry;
   struct mtl_pipeline *pipeline;
   (void)self;
   (void)cache_data;
   (void)cache_data_length;

   if (!config->vertex_shader || !config->pixel_shader)
      return NULL;
   entry = entry_get(config);
   if (!entry || !entry->state)
      return NULL;
   pipeline = (struct mtl_pipeline*)calloc(1, sizeof(*pipeline));
   if (!pipeline)
      return NULL;
   pipeline->base.config   = *config;
   pipeline->state         = [entry->state retain];
   pipeline->uses          = entry->uses;
   pipeline->primitive     = primitives[RS_PRIMITIVE(config->rasterization)];
   pipeline->cull          = culls[RS_CULL(config->rasterization)];
   pipeline->depth_stencil = DS_TEST(config->depth)
      ? MTL_DEPTH_STENCIL(DS_UPDATE(config->depth), DS_FUNC(config->depth))
      : MTL_DEPTH_STENCIL_OFF;
   return &pipeline->base;
}

static void mtl_pipeline_delete(struct gfx_pipeline *base)
{
   struct mtl_pipeline *const pipeline = (struct mtl_pipeline*)base;
   if (!pipeline)
      return;
   mtl_state_forget_pipeline(pipeline);
   [pipeline->state release];
   free(pipeline);
}

/* ---- all of it */

static void slot_free(retro_atomic_ptr_t *slot, void *ctx)
{
   (void)ctx;
   entry_free((struct pipeline_entry*)retro_atomic_exchange_ptr(slot, NULL));
}

bool mtl_objects_create(void)
{
   bool made;
   int i;
   memset(&s_objects, 0, sizeof(s_objects));
   for (i = 0; i < 3; i++)
      retro_atomic_int_init(&s_objects.num_pipelines[i], 0);
   for (i = 0; i < 4; i++)
      retro_atomic_int_init(&s_objects.num_shaders[i], 0);
   s_objects.pipelines = atomic_slot_map_new(1024);
   if (!s_objects.pipelines)
      return false;
   if (!retro_eventcount_init(&s_objects.made))
   {
      atomic_slot_map_free(s_objects.pipelines);
      s_objects.pipelines = NULL;
      return false;
   }
   @autoreleasepool
   {
      made = depth_stencils_create();
   }
   return made;
}

void mtl_objects_destroy(void)
{
   uint32_t i;
   if (!s_objects.pipelines)
      return;
   mtl_samplers_clear();
   for (i = 0; i < MTL_DEPTH_STENCILS; i++)
      [s_objects.depth_stencils[i] release];
   atomic_slot_map_for_each(s_objects.pipelines, slot_free, NULL);
   atomic_slot_map_free(s_objects.pipelines);
   retro_eventcount_free(&s_objects.made);
   memset(&s_objects, 0, sizeof(s_objects));
}

void mtl_objects_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_shader_from_source = mtl_create_shader_from_source;
   ops->create_shader_from_build  = mtl_create_shader_from_build;
   ops->create_shader_from_binary = mtl_create_shader_from_binary;
   ops->shader_delete             = mtl_shader_delete;
   ops->shader_get_binary         = mtl_shader_get_binary;
   ops->create_vertex_format      = mtl_create_vertex_format;
   ops->vertex_format_delete      = mtl_vertex_format_delete;
   ops->create_pipeline           = mtl_create_pipeline;
   ops->pipeline_delete           = mtl_pipeline_delete;
}
