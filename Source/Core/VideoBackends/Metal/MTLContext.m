/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Metal/MTLContext.h"

#include <TargetConditionals.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/VideoConfigC.h"

struct mtl_context g_mtl;

/* ---- shaders */

void mtl_air_opts(struct rslc_opts *opts, char *err, size_t err_cap)
{
   memset(opts, 0, sizeof(*opts));
   opts->dst     = RSLC_DST_AIR;
#if TARGET_OS_OSX
   opts->version = RSLC_AIR_MACOS_11;
#else
   opts->version = RSLC_AIR_IOS_14;
#endif
   opts->err     = err;
   opts->err_cap = err_cap;
   err[0]        = '\0';
}

id<MTLLibrary> mtl_air_library(id<MTLDevice> device, dispatch_data_t air, NSError **error)
{
   return [device newLibraryWithData:air error:error];
}

/* ---- what the device can do */

/* The function that source is, for a probe; nil where it does not compile */
static id<MTLFunction> probe_function(id<MTLDevice> device, const char *source,
      enum rslc_stage stage)
{
   char err[256];
   struct rslc_opts opts;
   struct rslc_result result;
   id<MTLLibrary> library = nil;
   id<MTLFunction> function;
   mtl_air_opts(&opts, err, sizeof(err));
   if (!rslc_compile(source, strlen(source), stage, &opts, &result))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "A Metal probe does not compile: %s", err);
      return nil;
   }
   {
      dispatch_data_t air = dispatch_data_create(result.spirv, result.spirv_len * 4, NULL,
            DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      library = mtl_air_library(device, air, NULL);
      dispatch_release(air);
   }
   rslc_result_free(&result, &opts);
   function = [library newFunctionWithName:@"main0"];
   [library release];
   return function;
}

/* Draws one pixel over px_in with the fragment stage that source is, and reads it back into
 * *px_out, to find out what a driver does. False where a library, the pipeline or the draw
 * fails. */
static bool draw_pixel(id<MTLDevice> device, const char *source, uint32_t px_in,
      uint32_t *px_out)
{
   static const char triangle[] =
      "#version 450\n"
      "void main() {\n"
      "  gl_Position = vec4((gl_VertexIndex & 1) != 0 ? 3.0 : -1.0,\n"
      "      (gl_VertexIndex & 2) != 0 ? 3.0 : -1.0, 0.0, 1.0);\n"
      "}\n";
   MTLRenderPipelineDescriptor *pipeline_desc;
   MTLRenderPassDescriptor *pass;
   MTLRenderPassColorAttachmentDescriptor *color;
   MTLTextureDescriptor *texture_desc;
   id<MTLRenderPipelineState> pipeline = nil;
   id<MTLBuffer> buffer                = nil;
   id<MTLTexture> texture              = nil;
   id<MTLCommandQueue> queue           = nil;
   id<MTLCommandBuffer> cmdbuf;
   id<MTLBlitCommandEncoder> blit;
   id<MTLRenderCommandEncoder> render;
   id<MTLFunction> vs;
   id<MTLFunction> fs;
   bool ok = false;

   vs            = probe_function(device, triangle, RSLC_STAGE_VERTEX);
   fs            = probe_function(device, source, RSLC_STAGE_FRAGMENT);
   pipeline_desc = [MTLRenderPipelineDescriptor new];
   [pipeline_desc setVertexFunction:vs];
   [pipeline_desc setFragmentFunction:fs];
   [[[pipeline_desc colorAttachments] objectAtIndexedSubscript:0]
         setPixelFormat:MTLPixelFormatRGBA8Unorm];
   if (vs && fs)
      pipeline = [device newRenderPipelineStateWithDescriptor:pipeline_desc error:NULL];
   if (pipeline)
   {
      buffer = [device newBufferWithLength:4 options:MTLResourceStorageModeShared];
      memcpy([buffer contents], &px_in, sizeof(px_in));
      texture_desc =
         [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                            width:1
                                                           height:1
                                                        mipmapped:NO];
      [texture_desc setUsage:MTLTextureUsageRenderTarget];
      [texture_desc setStorageMode:MTLStorageModePrivate];
      texture = [device newTextureWithDescriptor:texture_desc];
      queue   = [device newCommandQueue];
      cmdbuf  = [queue commandBuffer];

      blit = [cmdbuf blitCommandEncoder];
      [blit copyFromBuffer:buffer
                 sourceOffset:0
            sourceBytesPerRow:4
          sourceBytesPerImage:4
                   sourceSize:MTLSizeMake(1, 1, 1)
                    toTexture:texture
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
      [blit endEncoding];

      pass  = [MTLRenderPassDescriptor new];
      color = [[pass colorAttachments] objectAtIndexedSubscript:0];
      [color setTexture:texture];
      [color setLoadAction:MTLLoadActionLoad];
      [color setStoreAction:MTLStoreActionStore];
      render = [cmdbuf renderCommandEncoderWithDescriptor:pass];
      [render setRenderPipelineState:pipeline];
      [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [render endEncoding];
      [pass release];

      blit = [cmdbuf blitCommandEncoder];
      [blit copyFromTexture:texture
                       sourceSlice:0
                       sourceLevel:0
                      sourceOrigin:MTLOriginMake(0, 0, 0)
                        sourceSize:MTLSizeMake(1, 1, 1)
                          toBuffer:buffer
                 destinationOffset:0
            destinationBytesPerRow:4
          destinationBytesPerImage:4];
      [blit endEncoding];

      [cmdbuf commit];
      [cmdbuf waitUntilCompleted];
      memcpy(px_out, [buffer contents], sizeof(*px_out));
      ok = [cmdbuf status] == MTLCommandBufferStatusCompleted;
   }
   [queue release];
   [texture release];
   [buffer release];
   [pipeline release];
   [pipeline_desc release];
   [fs release];
   [vs release];
   return ok;
}

#if TARGET_OS_OSX
/* Some Intel GPUs fetch from the framebuffer though no feature set says so, and others build the
 * pipeline but leave the fetch out: the pixel doubles what it reads, which Skylake and later do.
 * Broadwell leaves it as it is and Haswell blackens it. */
static bool has_intel_fb_fetch(id<MTLDevice> device)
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
static enum helper_answer ask_helper(id<MTLDevice> device)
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

static enum driver_vendor vendor_of(id<MTLDevice> device)
{
   const char *const name = [[device name] UTF8String];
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
   /* and not: a multisample resolve is a render pass, over the whole of the texture */
   g_backend_info.bSupportsPartialMultisampleResolve = false;
}

/* What the device can do, with its driver's bugs known first; what has to be drawn to be known only
 * where it is asked for */
static void fill_device_info(id<MTLDevice> device, bool probes)
{
   const enum driver_vendor vendor = vendor_of(device);
   uint32_t samples;

   driver_details_init(DRIVER_API_METAL, vendor, DRIVER_NAME_APPLE, 0.0, DRIVER_FAMILY_UNKNOWN);

#if TARGET_OS_OSX
   g_backend_info.bSupportsDepthClamp   = true;
   g_backend_info.bSupportsST3CTextures = true;
   g_backend_info.bSupportsBPTCTextures = true;
#else
   g_backend_info.bSupportsDepthClamp   = [device supportsFamily:MTLGPUFamilyApple4];
   if (@available(iOS 16.4, *))
   {
      g_backend_info.bSupportsST3CTextures = [device supportsBCTextureCompression];
      g_backend_info.bSupportsBPTCTextures = g_backend_info.bSupportsST3CTextures;
   }
#endif

   g_backend_info.MaxTextureSize = 16384;
   g_backend_info.AAModes        = 0;
   for (samples = 1; samples <= 64; samples <<= 1)
      if ([device supportsTextureSampleCount:samples])
         g_backend_info.AAModes |= backend_aa_mode_bit(samples);

   if (g_Config.iManuallyUploadBuffers == TRI_STATE_AUTO)
#if TARGET_OS_OSX
      g_mtl.manual_buffer_upload = ![device hasUnifiedMemory];
#else
      g_mtl.manual_buffer_upload = false; /* all of them have unified memory */
#endif
   else
      g_mtl.manual_buffer_upload = g_Config.iManuallyUploadBuffers == TRI_STATE_ON;

   g_mtl.subgroup_ops = [device supportsFamily:MTLGPUFamilyMac2]
         || [device supportsFamily:MTLGPUFamilyApple7];
   if (g_mtl.subgroup_ops && probes)
   {
      const enum helper_answer answer = ask_helper(device);
      const bool inverted             = answer == HELPER_INVERTED;
      if (answer == HELPER_MISSING)
         g_mtl.subgroup_ops = false;
      else if (answer != HELPER_UNSURE && inverted != driver_has_bug(DRIVER_BUG_INVERTED_IS_HELPER))
         driver_override_bug(DRIVER_BUG_INVERTED_IS_HELPER, inverted);
   }

   g_backend_info.bSupportsFramebufferFetch = [device supportsFamily:MTLGPUFamilyApple1];
#if TARGET_OS_OSX
   if (probes && vendor == DRIVER_VENDOR_INTEL && has_intel_fb_fetch(device))
      g_backend_info.bSupportsFramebufferFetch = true;
#endif
   if (driver_has_bug(DRIVER_BUG_BROKEN_DYNAMIC_SAMPLER_INDEXING))
      g_backend_info.bSupportsDynamicSamplerIndexing = false;
}

static void fill_info(id<MTLDevice> device, bool probes)
{
   memset(&g_backend_info, 0, sizeof(g_backend_info));
   fill_common_info();
   if (device)
      fill_device_info(device, probes);
}

void mtl_fill_backend_info(void)
{
   @autoreleasepool
   {
      id<MTLDevice> device = MTLCreateSystemDefaultDevice();
      fill_info(device, false);
      [device release];
   }
}

void mtl_context_create(id<MTLDevice> device, id<MTLCommandQueue> queue)
{
   g_mtl.device = [device retain];
   g_mtl.queue  = [queue retain];
   @autoreleasepool
   {
      fill_info(device, true);
#if TARGET_OS_OSX
      /* macOS 13.3 has it, but some devices with the drivers of OpenCore Legacy Patcher (Intel's
       * Ivy Bridge and Haswell and NVIDIA's Kepler) do not: found out at runtime */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability"
      if ([device respondsToSelector:@selector(setShouldMaximizeConcurrentCompilation:)])
         [device setShouldMaximizeConcurrentCompilation:YES];
#pragma clang diagnostic pop
#endif
   }
}

void mtl_context_destroy(void)
{
   [g_mtl.queue release];
   [g_mtl.device release];
   memset(&g_mtl, 0, sizeof(g_mtl));
}

/* ---- formats */

/* The BCn ones need iOS 16.4, but these are only numbers */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability"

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

#pragma clang diagnostic pop
