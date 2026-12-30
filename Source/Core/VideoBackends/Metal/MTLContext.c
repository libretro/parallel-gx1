/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLContext.h"

#include <dlfcn.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/VideoConfigC.h"

struct mtl_context g_mtl;
struct mtl_api g_mtl_api;

/* ---- the Objective-C runtime */

void mtl_api_init(void)
{
   static const char *const selectors[] = {
#define MTL_NAME(field, name) name,
      MTL_SELECTORS(MTL_NAME)
   };
   static const char *const classes[] = {
      MTL_CLASSES(MTL_NAME)
   };
   static const char *const strings[] = {
      MTL_STRINGS(MTL_NAME)
#undef MTL_NAME
   };
   /* the fields of each are all of one type */
   SEL *const sels = (SEL*)&g_mtl_api.sel;
   id *const cls   = (id*)&g_mtl_api.cls;
   id *const str   = (id*)&g_mtl_api.str;
   size_t i;
   if (g_mtl_api.ready)
      return;
   g_mtl_api.send = (void (*)(void))objc_msgSend;
   for (i = 0; i < ARRAY_SIZE(selectors); i++)
      sels[i] = sel_registerName(selectors[i]);
   for (i = 0; i < ARRAY_SIZE(classes); i++)
      cls[i] = (id)objc_getClass(classes[i]);
   for (i = 0; i < ARRAY_SIZE(strings); i++)
      str[i] = mtl_string_new(strings[i]);
   g_mtl_api.ready = true;
}

/* What a completion handler still running needs, the selectors, stays */
void mtl_api_deinit(void)
{
   id *const str = (id*)&g_mtl_api.str;
   size_t i;
   if (!g_mtl_api.ready)
      return;
   for (i = 0; i < sizeof(g_mtl_api.str) / sizeof(id); i++)
   {
      msg_release(str[i]);
      str[i] = NULL;
   }
   g_mtl_api.ready = false;
}

id mtl_string_new(const char *text)
{
   return msg_init_with_utf8_string(msg_alloc(g_mtl_api.cls.NSString), text);
}

void mtl_set_label_text(id object, const char *text)
{
   const id label = mtl_string_new(text);
   msg_set_label(object, label);
   msg_release(label);
}

id mtl_texture_desc_new(MTLPixelFormat format, NSUInteger width, NSUInteger height)
{
   const id desc = msg_new(g_mtl_api.cls.MTLTextureDescriptor);
   msg_set_texture_type(desc, MTLTextureType2D);
   msg_set_pixel_format(desc, format);
   msg_set_width(desc, width);
   msg_set_height(desc, height);
   msg_set_storage_mode(desc, MTLStorageModePrivate);
   return desc;
}

/* ---- shaders */

void mtl_air_opts(struct rslc_opts *opts, char *err, size_t err_cap)
{
   memset(opts, 0, sizeof(*opts));
   opts->dst = RSLC_DST_AIR;
#if TARGET_OS_OSX
   opts->version = RSLC_AIR_MACOS_11;
#else
   opts->version = RSLC_AIR_IOS_14;
#endif
   opts->err     = err;
   opts->err_cap = err_cap;
   err[0]        = '\0';
}

mtl_library_t mtl_air_library(mtl_device_t device, mtl_data_t air, id *error)
{
   return msg_new_library(device, air, error);
}

/* ---- what the device can do */

/* The function that source is, for a probe; NULL where it does not compile */
static mtl_function_t probe_function(mtl_device_t device, const char *source, enum rslc_stage stage)
{
   char err[256];
   struct rslc_opts opts;
   struct rslc_result result;
   mtl_library_t library = NULL;
   mtl_function_t function;
   mtl_air_opts(&opts, err, sizeof(err));
   if (!rslc_compile(source, strlen(source), stage, &opts, &result))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "A Metal probe does not compile: %s", err);
      return NULL;
   }
   {
      mtl_data_t air = dispatch_data_create(result.spirv, result.spirv_len * 4, NULL, NULL);
      library        = mtl_air_library(device, air, NULL);
      dispatch_release(air);
   }
   rslc_result_free(&result, &opts);
   function = msg_new_function(library, g_mtl_api.str.main0);
   msg_release(library);
   return function;
}

/* Draws one pixel over px_in with the fragment stage that source is, and reads it back into
 * *px_out, to find out what a driver does. False where a library, the pipeline or the draw
 * fails. */
static bool draw_pixel(mtl_device_t device, const char *source, uint32_t px_in, uint32_t *px_out)
{
   static const char triangle[] =
      "#version 450\n"
      "void main() {\n"
      "  gl_Position = vec4((gl_VertexIndex & 1) != 0 ? 3.0 : -1.0,\n"
      "      (gl_VertexIndex & 2) != 0 ? 3.0 : -1.0, 0.0, 1.0);\n"
      "}\n";
   mtl_desc_t pipeline_desc;
   mtl_desc_t pass;
   mtl_desc_t color;
   mtl_desc_t texture_desc;
   mtl_render_state_t pipeline = NULL;
   mtl_buffer_t buffer         = NULL;
   mtl_texture_t texture       = NULL;
   mtl_queue_t queue           = NULL;
   mtl_cmdbuf_t cmdbuf;
   mtl_blit_t blit;
   mtl_render_t render;
   mtl_function_t vs;
   mtl_function_t fs;
   bool ok = false;

   vs            = probe_function(device, triangle, RSLC_STAGE_VERTEX);
   fs            = probe_function(device, source, RSLC_STAGE_FRAGMENT);
   pipeline_desc = msg_new(g_mtl_api.cls.MTLRenderPipelineDescriptor);
   msg_set_vertex_function(pipeline_desc, vs);
   msg_set_fragment_function(pipeline_desc, fs);
   msg_set_pixel_format(
         msg_object_at(msg_color_attachments(pipeline_desc), 0), MTLPixelFormatRGBA8Unorm);
   if (vs && fs)
      pipeline = msg_new_render_pipeline(device, pipeline_desc, NULL);
   if (pipeline)
   {
      buffer = msg_new_buffer(device, 4, MTLResourceStorageModeShared);
      memcpy(msg_contents(buffer), &px_in, sizeof(px_in));
      texture_desc = mtl_texture_desc_new(MTLPixelFormatRGBA8Unorm, 1, 1);
      msg_set_usage(texture_desc, MTLTextureUsageRenderTarget);
      texture = msg_new_texture(device, texture_desc);
      msg_release(texture_desc);
      queue  = msg_new_command_queue(device);
      cmdbuf = msg_command_buffer(queue);

      blit = msg_blit_encoder(cmdbuf);
      msg_copy_buffer_to_texture(
            blit, buffer, 0, 4, 4, MTLSizeMake(1, 1, 1), texture, 0, 0, MTLOriginMake(0, 0, 0));
      msg_end_encoding(blit);

      pass  = msg_new(g_mtl_api.cls.MTLRenderPassDescriptor);
      color = msg_object_at(msg_color_attachments(pass), 0);
      msg_set_texture(color, texture);
      msg_set_load_action(color, MTLLoadActionLoad);
      msg_set_store_action(color, MTLStoreActionStore);
      render = msg_render_encoder(cmdbuf, pass);
      msg_set_render_pipeline(render, pipeline);
      msg_draw_primitives(render, MTLPrimitiveTypeTriangle, 0, 3, 1);
      msg_end_encoding(render);
      msg_release(pass);

      blit = msg_blit_encoder(cmdbuf);
      msg_copy_texture_to_buffer(
            blit, texture, 0, 0, MTLOriginMake(0, 0, 0), MTLSizeMake(1, 1, 1), buffer, 0, 4, 4);
      msg_end_encoding(blit);

      msg_commit(cmdbuf);
      msg_wait_until_completed(cmdbuf);
      memcpy(px_out, msg_contents(buffer), sizeof(*px_out));
      ok = msg_status(cmdbuf) == MTLCommandBufferStatusCompleted;
   }
   msg_release(queue);
   msg_release(texture);
   msg_release(buffer);
   msg_release(pipeline);
   msg_release(pipeline_desc);
   msg_release(fs);
   msg_release(vs);
   return ok;
}

#if TARGET_OS_OSX
/* Some Intel GPUs fetch from the framebuffer though no feature set says so, and others build the
 * pipeline but leave the fetch out: the pixel doubles what it reads, which Skylake and later do.
 * Broadwell leaves it as it is and Haswell blackens it. */
static bool has_intel_fb_fetch(mtl_device_t device)
{
   static const char source[] =
      "#version 450\n"
      "layout(input_attachment_index = 0, binding = 0) uniform subpassInput before;\n"
      "layout(location = 0) out vec4 color;\n"
      "void main() { color = subpassLoad(before) * 2.0; }\n";
   uint32_t px = 0;
   return draw_pixel(device, source, 0x11223344, &px) && px == 0x22446688;
}
#endif

/* What asking for helper invocations gives */
enum helper_answer
{
   HELPER_MISSING = 0, /* no pipeline has the question */
   HELPER_WORKS,
   HELPER_INVERTED,
   HELPER_UNSURE
};

/* Whether gl_HelperInvocation answers inverted: the drawn pixel is no helper (0.5) and its
 * right and lower neighbours are (1.0), so a working driver gives 0.5 and derivatives of
 * 0.5 + 0.5, an inverted one 1.0 and derivatives of -0.5 + 0.5. */
static enum helper_answer ask_helper(mtl_device_t device)
{
   static const char source[] =
      "#version 450\n"
      "layout(location = 0) out vec4 color;\n"
      "void main() {\n"
      "  float val = gl_HelperInvocation ? 1.0 : 0.5;\n"
      "  color = vec4(val, dFdx(val) + 0.5, dFdy(val) + 0.5, 0.0);\n"
      "}\n";
   uint32_t px = 0;
   if (!draw_pixel(device, source, 0, &px))
      return HELPER_MISSING;
   if (px == 0xffff80)
      return HELPER_WORKS;
   if (px == 0x0000ff)
      return HELPER_INVERTED;
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "gl_HelperInvocation might be broken! Test shader returned %06x!",
         (unsigned)px);
   return HELPER_UNSURE;
}

static enum driver_vendor vendor_of(mtl_device_t device)
{
   const char *const name = msg_utf8_string(msg_name(device));
   if (name && strstr(name, "NVIDIA"))
      return DRIVER_VENDOR_NVIDIA;
   if (name && strstr(name, "AMD"))
      return DRIVER_VENDOR_ATI;
   if (name && strstr(name, "Intel"))
      return DRIVER_VENDOR_INTEL;
   if (name && strstr(name, "Apple"))
      return DRIVER_VENDOR_APPLE;
   return DRIVER_VENDOR_UNKNOWN;
}

/* What any device can do */
static void fill_common_info(void)
{
   g_backend_info.api_type                          = API_TYPE_METAL;
   g_backend_info.bSupportsDualSourceBlend          = true;
   g_backend_info.bSupportsPrimitiveRestart         = true;
   g_backend_info.bSupportsComputeShaders           = true;
   g_backend_info.bSupportsEarlyZ                   = true;
   g_backend_info.bSupportsBindingLayout            = true;
   g_backend_info.bSupportsBBox                     = true;
   g_backend_info.bSupportsPaletteConversion        = true;
   g_backend_info.bSupportsClipControl              = true;
   g_backend_info.bSupportsSSAA                     = true;
   g_backend_info.bSupportsFragmentStoresAndAtomics = true;
   g_backend_info.bSupportsGPUTextureDecoding       = true;
   g_backend_info.bSupportsCopyToVram               = true;
   g_backend_info.bSupportsBitfield                 = true;
   g_backend_info.bSupportsDynamicSamplerIndexing   = true;
   g_backend_info.bSupportsBackgroundCompiling      = true;
   g_backend_info.bSupportsLargePoints              = true;
   g_backend_info.bSupportsPartialDepthCopies       = true;
   g_backend_info.bSupportsDepthReadback            = true;
   g_backend_info.bSupportsTextureQueryLevels       = true;
   g_backend_info.bSupportsSettingObjectNames       = true;
   g_backend_info.bSupportsDynamicVertexLoader      = true;
   g_backend_info.bSupportsVSLinePointExpand        = true;
   g_backend_info.bSupportsMotionVectors            = true;
   g_backend_info.bClearsMotionByDrawing            = true;
   /* and not: a multisample resolve is a render pass, over the whole of the texture */
   g_backend_info.bSupportsPartialMultisampleResolve = false;
}

/* What the device can do, with its driver's bugs known first; what has to be drawn to be known only
 * where it is asked for */
static void fill_device_info(mtl_device_t device, bool probes)
{
   const enum driver_vendor vendor = vendor_of(device);
   uint32_t samples;

   driver_details_init(DRIVER_API_METAL, vendor, DRIVER_NAME_APPLE, 0.0, DRIVER_FAMILY_UNKNOWN);

#if TARGET_OS_OSX
   g_backend_info.bSupportsDepthClamp   = true;
   g_backend_info.bSupportsVertexLayer  = true;
   g_backend_info.bSupportsST3CTextures = true;
   g_backend_info.bSupportsBPTCTextures = true;
#else
   g_backend_info.bSupportsDepthClamp  = msg_supports_family(device, MTLGPUFamilyApple4);
   g_backend_info.bSupportsVertexLayer = msg_supports_family(device, MTLGPUFamilyApple5);
   /* of iOS 16.4 */
   if (msg_responds_to(device, g_mtl_api.sel.supports_bc_textures))
   {
      g_backend_info.bSupportsST3CTextures = msg_supports_bc_textures(device);
      g_backend_info.bSupportsBPTCTextures = g_backend_info.bSupportsST3CTextures;
   }
#endif

   g_backend_info.MaxTextureSize = 16384;
   g_backend_info.AAModes        = 0;
   for (samples = 1; samples <= 64; samples <<= 1)
      if (msg_supports_sample_count(device, samples))
         g_backend_info.AAModes |= backend_aa_mode_bit(samples);

   if (g_Config.iManuallyUploadBuffers == TRI_STATE_AUTO)
#if TARGET_OS_OSX
      g_mtl.manual_buffer_upload = !msg_has_unified_memory(device);
#else
      g_mtl.manual_buffer_upload = false; /* all of them have unified memory */
#endif
   else
      g_mtl.manual_buffer_upload = g_Config.iManuallyUploadBuffers == TRI_STATE_ON;

   g_mtl.subgroup_ops = msg_supports_family(device, MTLGPUFamilyMac2)
         || msg_supports_family(device, MTLGPUFamilyApple7);
   if (g_mtl.subgroup_ops && probes)
   {
      const enum helper_answer answer = ask_helper(device);
      const bool inverted = answer == HELPER_INVERTED;
      if (answer == HELPER_MISSING)
         g_mtl.subgroup_ops = false;
      else if (answer != HELPER_UNSURE && inverted != driver_has_bug(DRIVER_BUG_INVERTED_IS_HELPER))
         driver_override_bug(DRIVER_BUG_INVERTED_IS_HELPER, inverted);
   }

   g_backend_info.bSupportsFramebufferFetch = msg_supports_family(device, MTLGPUFamilyApple1);
#if TARGET_OS_OSX
   if (probes && vendor == DRIVER_VENDOR_INTEL && has_intel_fb_fetch(device))
      g_backend_info.bSupportsFramebufferFetch = true;
#endif
   if (driver_has_bug(DRIVER_BUG_BROKEN_DYNAMIC_SAMPLER_INDEXING))
      g_backend_info.bSupportsDynamicSamplerIndexing = false;
}

static void fill_info(mtl_device_t device, bool probes)
{
   memset(&g_backend_info, 0, sizeof(g_backend_info));
   fill_common_info();
   if (device)
      fill_device_info(device, probes);
}

void mtl_fill_backend_info(void)
{
   /* Metal is not linked to: where the frontend has loaded it, it is there */
   id (*create)(void);
   *(void**)&create = dlsym(RTLD_DEFAULT, "MTLCreateSystemDefaultDevice");
   mtl_api_init();
   {
      void *const pool    = objc_autoreleasePoolPush();
      mtl_device_t device = create ? create() : NULL;
      fill_info(device, false);
      msg_release(device);
      objc_autoreleasePoolPop(pool);
   }
}

void mtl_context_create(mtl_device_t device, mtl_queue_t queue)
{
   mtl_api_init();
   g_mtl.device = msg_retain(device);
   g_mtl.queue  = msg_retain(queue);
   {
      void *const pool = objc_autoreleasePoolPush();
      fill_info(device, true);
#if TARGET_OS_OSX
      /* macOS 13.3 has it, but some devices with the drivers of OpenCore Legacy Patcher (Intel's
       * Ivy Bridge and Haswell and NVIDIA's Kepler) do not: found out at runtime */
      if (msg_responds_to(device, g_mtl_api.sel.set_maximize_compilation))
         msg_set_maximize_compilation(device, YES);
#endif
      objc_autoreleasePoolPop(pool);
   }
}

void mtl_context_destroy(void)
{
   msg_release(g_mtl.queue);
   msg_release(g_mtl.device);
   memset(&g_mtl, 0, sizeof(g_mtl));
   mtl_api_deinit();
}

/* ---- formats */

MTLPixelFormat mtl_pixel_format(uint32_t format)
{
   switch (format)
   {
      case GFX_TEXFMT_RGBA8:
         return MTLPixelFormatRGBA8Unorm;
      case GFX_TEXFMT_BGRA8:
         return MTLPixelFormatBGRA8Unorm;
      case GFX_TEXFMT_RGB10_A2:
         return MTLPixelFormatRGB10A2Unorm;
      case GFX_TEXFMT_RGBA16F:
         return MTLPixelFormatRGBA16Float;
      case GFX_TEXFMT_DXT1:
         return MTLPixelFormatBC1_RGBA;
      case GFX_TEXFMT_DXT3:
         return MTLPixelFormatBC2_RGBA;
      case GFX_TEXFMT_DXT5:
         return MTLPixelFormatBC3_RGBA;
      case GFX_TEXFMT_BPTC:
         return MTLPixelFormatBC7_RGBAUnorm;
      case GFX_TEXFMT_R16:
         return MTLPixelFormatR16Unorm;
      case GFX_TEXFMT_D16:
         return MTLPixelFormatDepth16Unorm;
#if TARGET_OS_OSX
      case GFX_TEXFMT_D24_S8:
         return MTLPixelFormatDepth24Unorm_Stencil8;
#endif
      case GFX_TEXFMT_R32F:
         return MTLPixelFormatR32Float;
      case GFX_TEXFMT_D32F:
         return MTLPixelFormatDepth32Float;
      case GFX_TEXFMT_D32F_S8:
         return MTLPixelFormatDepth32Float_Stencil8;
      case GFX_TEXFMT_RG16F:
         return MTLPixelFormatRG16Float;
      default:
         return MTLPixelFormatInvalid;
   }
}
