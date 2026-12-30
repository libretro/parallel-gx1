/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* Metal for C89. An object is an id, and a message to one is objc_msgSend called as the function
 * its method is: msg_* below, one for each method the backend uses. Selectors, classes and the
 * strings that never change are looked up once. Nothing of Metal is linked to: the frontend, whose
 * device and queue these are, has loaded it.
 *
 * The names and numbers of the types are Metal's own. */

#ifndef METAL_MTL_API_H
#define METAL_MTL_API_H

#include <stddef.h>
#include <stdint.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>

#include <boolean.h>
#include <retro_inline.h>

/* ---- types */

typedef unsigned long NSUInteger;
typedef long          NSInteger;

/* What an id is of */
typedef id mtl_device_t;
typedef id mtl_queue_t;
typedef id mtl_cmdbuf_t;
typedef id mtl_blit_t;
typedef id mtl_render_t;
typedef id mtl_compute_t;
typedef id mtl_buffer_t;
typedef id mtl_texture_t;
typedef id mtl_fence_t;
typedef id mtl_library_t;
typedef id mtl_function_t;
typedef id mtl_render_state_t;
typedef id mtl_compute_state_t;
typedef id mtl_depth_state_t;
typedef id mtl_sampler_t;
/* any of the descriptors, and of what is in them */
typedef id mtl_desc_t;
/* a dispatch_data_t */
typedef struct mtl_data *mtl_data_t;

typedef struct { NSUInteger location, length; } NSRange;
typedef struct { NSUInteger width, height, depth; } MTLSize;
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { NSUInteger x, y, width, height; } MTLScissorRect;
typedef struct { double red, green, blue, alpha; } MTLClearColor;
typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;

static INLINE NSRange NSMakeRange(NSUInteger location, NSUInteger length)
{
   NSRange range;
   range.location = location;
   range.length   = length;
   return range;
}

static INLINE MTLSize MTLSizeMake(NSUInteger width, NSUInteger height, NSUInteger depth)
{
   MTLSize size;
   size.width  = width;
   size.height = height;
   size.depth  = depth;
   return size;
}

static INLINE MTLOrigin MTLOriginMake(NSUInteger x, NSUInteger y, NSUInteger z)
{
   MTLOrigin origin;
   origin.x = x;
   origin.y = y;
   origin.z = z;
   return origin;
}

static INLINE MTLClearColor MTLClearColorMake(double red, double green, double blue, double alpha)
{
   MTLClearColor color;
   color.red   = red;
   color.green = green;
   color.blue  = blue;
   color.alpha = alpha;
   return color;
}

#define NSUTF8StringEncoding 4

typedef NSUInteger MTLPixelFormat;
enum
{
   MTLPixelFormatInvalid               = 0,
   MTLPixelFormatR16Unorm              = 20,
   MTLPixelFormatR32Float              = 55,
   MTLPixelFormatRG16Float             = 65,
   MTLPixelFormatRGBA8Unorm            = 70,
   MTLPixelFormatBGRA8Unorm            = 80,
   MTLPixelFormatRGB10A2Unorm          = 90,
   MTLPixelFormatRGBA16Float           = 115,
   MTLPixelFormatBC1_RGBA              = 130,
   MTLPixelFormatBC2_RGBA              = 132,
   MTLPixelFormatBC3_RGBA              = 134,
   MTLPixelFormatBC7_RGBAUnorm         = 152,
   MTLPixelFormatDepth16Unorm          = 250,
   MTLPixelFormatDepth32Float          = 252,
   MTLPixelFormatDepth24Unorm_Stencil8 = 255,
   MTLPixelFormatDepth32Float_Stencil8 = 260
};

typedef NSUInteger MTLTextureType;
enum
{
   MTLTextureType2D                 = 2,
   MTLTextureType2DArray            = 3,
   MTLTextureType2DMultisample      = 4,
   MTLTextureTypeCube               = 5,
   MTLTextureType2DMultisampleArray = 8
};

typedef NSUInteger MTLTextureUsage;
enum
{
   MTLTextureUsageShaderRead   = 1,
   MTLTextureUsageShaderWrite  = 2,
   MTLTextureUsageRenderTarget = 4
};

enum
{
   MTLStorageModePrivate                  = 2,
   MTLResourceStorageModeShared           = 0,
   MTLResourceCPUCacheModeWriteCombined   = 1,
   MTLResourceStorageModePrivate          = 32,
   MTLResourceHazardTrackingModeUntracked = 256
};

typedef NSUInteger MTLSamplerAddressMode;
enum
{
   MTLSamplerAddressModeClampToEdge  = 0,
   MTLSamplerAddressModeRepeat       = 2,
   MTLSamplerAddressModeMirrorRepeat = 3,
   MTLSamplerMinMagFilterNearest     = 0,
   MTLSamplerMinMagFilterLinear      = 1,
   MTLSamplerMipFilterNearest        = 1,
   MTLSamplerMipFilterLinear         = 2
};

typedef NSUInteger MTLCompareFunction;
enum
{
   MTLCompareFunctionNever        = 0,
   MTLCompareFunctionLess         = 1,
   MTLCompareFunctionEqual        = 2,
   MTLCompareFunctionLessEqual    = 3,
   MTLCompareFunctionGreater      = 4,
   MTLCompareFunctionNotEqual     = 5,
   MTLCompareFunctionGreaterEqual = 6,
   MTLCompareFunctionAlways       = 7
};

typedef NSUInteger MTLVertexFormat;
enum
{
   MTLVertexFormatInvalid           = 0,
   MTLVertexFormatUChar2            = 1,
   MTLVertexFormatUChar3            = 2,
   MTLVertexFormatUChar4            = 3,
   MTLVertexFormatChar2             = 4,
   MTLVertexFormatChar3             = 5,
   MTLVertexFormatChar4             = 6,
   MTLVertexFormatUChar2Normalized  = 7,
   MTLVertexFormatUChar3Normalized  = 8,
   MTLVertexFormatUChar4Normalized  = 9,
   MTLVertexFormatChar2Normalized   = 10,
   MTLVertexFormatChar3Normalized   = 11,
   MTLVertexFormatChar4Normalized   = 12,
   MTLVertexFormatUShort2           = 13,
   MTLVertexFormatUShort3           = 14,
   MTLVertexFormatUShort4           = 15,
   MTLVertexFormatShort2            = 16,
   MTLVertexFormatShort3            = 17,
   MTLVertexFormatShort4            = 18,
   MTLVertexFormatUShort2Normalized = 19,
   MTLVertexFormatUShort3Normalized = 20,
   MTLVertexFormatUShort4Normalized = 21,
   MTLVertexFormatShort2Normalized  = 22,
   MTLVertexFormatShort3Normalized  = 23,
   MTLVertexFormatShort4Normalized  = 24,
   MTLVertexFormatFloat             = 28,
   MTLVertexFormatFloat2            = 29,
   MTLVertexFormatFloat3            = 30,
   MTLVertexFormatFloat4            = 31,
   MTLVertexFormatUChar             = 45,
   MTLVertexFormatChar              = 46,
   MTLVertexFormatUCharNormalized   = 47,
   MTLVertexFormatCharNormalized    = 48,
   MTLVertexFormatUShort            = 49,
   MTLVertexFormatShort             = 50,
   MTLVertexFormatUShortNormalized  = 51,
   MTLVertexFormatShortNormalized   = 52
};

typedef NSUInteger MTLBlendFactor;
enum
{
   MTLBlendFactorZero                     = 0,
   MTLBlendFactorOne                      = 1,
   MTLBlendFactorSourceColor              = 2,
   MTLBlendFactorOneMinusSourceColor      = 3,
   MTLBlendFactorSourceAlpha              = 4,
   MTLBlendFactorOneMinusSourceAlpha      = 5,
   MTLBlendFactorDestinationColor         = 6,
   MTLBlendFactorOneMinusDestinationColor = 7,
   MTLBlendFactorDestinationAlpha         = 8,
   MTLBlendFactorOneMinusDestinationAlpha = 9,
   MTLBlendFactorSource1Alpha             = 17,
   MTLBlendFactorOneMinusSource1Alpha     = 18,
   MTLBlendOperationAdd                   = 0,
   MTLBlendOperationReverseSubtract       = 2
};

typedef NSUInteger MTLColorWriteMask;
enum
{
   MTLColorWriteMaskNone  = 0,
   MTLColorWriteMaskAlpha = 1,
   MTLColorWriteMaskBlue  = 2,
   MTLColorWriteMaskGreen = 4,
   MTLColorWriteMaskRed   = 8
};

typedef NSUInteger MTLPrimitiveType;
typedef NSUInteger MTLPrimitiveTopologyClass;
enum
{
   MTLPrimitiveTypePoint                = 0,
   MTLPrimitiveTypeLine                 = 1,
   MTLPrimitiveTypeTriangle             = 3,
   MTLPrimitiveTypeTriangleStrip        = 4,
   MTLPrimitiveTopologyClassUnspecified = 0,
   MTLPrimitiveTopologyClassPoint       = 1,
   MTLPrimitiveTopologyClassLine        = 2,
   MTLPrimitiveTopologyClassTriangle    = 3,
   MTLIndexTypeUInt16                   = 0
};

typedef NSUInteger MTLCullMode;
typedef NSUInteger MTLDepthClipMode;
enum
{
   MTLCullModeNone                 = 0,
   MTLCullModeFront                = 1,
   MTLCullModeBack                 = 2,
   MTLDepthClipModeClip            = 0,
   MTLDepthClipModeClamp           = 1,
   MTLVisibilityResultModeDisabled = 0,
   MTLVisibilityResultModeCounting = 2,
   MTLRenderStageVertex            = 1,
   MTLRenderStageFragment          = 2
};

typedef NSUInteger MTLLoadAction;
enum
{
   MTLLoadActionDontCare            = 0,
   MTLLoadActionLoad                = 1,
   MTLLoadActionClear               = 2,
   MTLStoreActionStore              = 1,
   MTLStoreActionMultisampleResolve = 2
};

typedef NSUInteger MTLArgumentType;
enum
{
   MTLArgumentTypeBuffer           = 0,
   MTLArgumentTypeTexture          = 2,
   MTLArgumentTypeSampler          = 3,
   MTLPipelineOptionArgumentInfo   = 1,
   MTLCommandBufferStatusCompleted = 4
};

enum
{
   MTLGPUFamilyApple1 = 1001,
   MTLGPUFamilyApple4 = 1004,
   MTLGPUFamilyApple7 = 1007,
   MTLGPUFamilyMac2   = 2002
};

/* ---- what is looked up */

/* The field, and the method */
#define MTL_SELECTORS(X)                                                                          \
   X(new, "new")                                                                                  \
   X(alloc, "alloc")                                                                              \
   X(retain, "retain")                                                                            \
   X(release, "release")                                                                          \
   X(responds_to, "respondsToSelector:")                                                          \
   X(utf8_string, "UTF8String")                                                                   \
   X(init_with_utf8_string, "initWithUTF8String:")                                                \
   X(init_with_bytes, "initWithBytes:length:encoding:")                                           \
   X(localized_description, "localizedDescription")                                               \
   X(count, "count")                                                                              \
   X(object_at_index, "objectAtIndex:")                                                           \
   X(object_at, "objectAtIndexedSubscript:")                                                      \
   X(label, "label")                                                                              \
   X(set_label, "setLabel:")                                                                      \
   X(name, "name")                                                                                \
   X(supports_family, "supportsFamily:")                                                          \
   X(supports_sample_count, "supportsTextureSampleCount:")                                        \
   X(supports_bc_textures, "supportsBCTextureCompression")                                        \
   X(has_unified_memory, "hasUnifiedMemory")                                                      \
   X(set_maximize_compilation, "setShouldMaximizeConcurrentCompilation:")                         \
   X(new_command_queue, "newCommandQueue")                                                        \
   X(new_fence, "newFence")                                                                       \
   X(new_buffer, "newBufferWithLength:options:")                                                  \
   X(new_texture, "newTextureWithDescriptor:")                                                    \
   X(new_library, "newLibraryWithData:error:")                                                    \
   X(new_sampler_state, "newSamplerStateWithDescriptor:")                                         \
   X(new_depth_stencil_state, "newDepthStencilStateWithDescriptor:")                              \
   X(new_render_pipeline, "newRenderPipelineStateWithDescriptor:error:")                          \
   X(new_render_pipeline_reflected,                                                               \
      "newRenderPipelineStateWithDescriptor:options:reflection:error:")                           \
   X(new_compute_pipeline_reflected,                                                              \
      "newComputePipelineStateWithDescriptor:options:reflection:error:")                          \
   X(new_function, "newFunctionWithName:")                                                        \
   X(arguments, "arguments")                                                                      \
   X(vertex_arguments, "vertexArguments")                                                         \
   X(fragment_arguments, "fragmentArguments")                                                     \
   X(index, "index")                                                                              \
   X(array_length, "arrayLength")                                                                 \
   X(type, "type")                                                                                \
   X(contents, "contents")                                                                        \
   X(pixel_format, "pixelFormat")                                                                 \
   X(new_texture_view, "newTextureViewWithPixelFormat:textureType:levels:slices:")                \
   X(command_buffer, "commandBuffer")                                                             \
   X(blit_encoder, "blitCommandEncoder")                                                          \
   X(compute_encoder, "computeCommandEncoder")                                                    \
   X(render_encoder, "renderCommandEncoderWithDescriptor:")                                       \
   X(add_completed_handler, "addCompletedHandler:")                                               \
   X(commit, "commit")                                                                            \
   X(wait_until_completed, "waitUntilCompleted")                                                  \
   X(status, "status")                                                                            \
   X(end_encoding, "endEncoding")                                                                 \
   X(update_fence, "updateFence:")                                                                \
   X(wait_for_fence, "waitForFence:")                                                             \
   X(update_fence_after, "updateFence:afterStages:")                                              \
   X(wait_for_fence_before, "waitForFence:beforeStages:")                                         \
   X(copy_buffer, "copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:")                 \
   X(copy_buffer_to_texture,                                                                      \
      "copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"             \
      "toTexture:destinationSlice:destinationLevel:destinationOrigin:")                           \
   X(copy_texture_to_buffer,                                                                      \
      "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:"                 \
      "destinationOffset:destinationBytesPerRow:destinationBytesPerImage:")                       \
   X(copy_texture,                                                                                \
      "copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:"                \
      "destinationSlice:destinationLevel:destinationOrigin:")                                     \
   X(set_render_pipeline, "setRenderPipelineState:")                                              \
   X(set_cull_mode, "setCullMode:")                                                               \
   X(set_depth_clip_mode, "setDepthClipMode:")                                                    \
   X(set_depth_stencil_state, "setDepthStencilState:")                                            \
   X(set_viewport, "setViewport:")                                                                \
   X(set_scissor_rect, "setScissorRect:")                                                         \
   X(set_visibility_mode, "setVisibilityResultMode:offset:")                                      \
   X(set_vertex_buffer, "setVertexBuffer:offset:atIndex:")                                        \
   X(set_vertex_buffer_offset, "setVertexBufferOffset:atIndex:")                                  \
   X(set_vertex_bytes, "setVertexBytes:length:atIndex:")                                          \
   X(set_fragment_buffer, "setFragmentBuffer:offset:atIndex:")                                    \
   X(set_fragment_buffer_offset, "setFragmentBufferOffset:atIndex:")                              \
   X(set_fragment_bytes, "setFragmentBytes:length:atIndex:")                                      \
   X(set_fragment_textures, "setFragmentTextures:withRange:")                                     \
   X(set_fragment_samplers, "setFragmentSamplerStates:lodMinClamps:lodMaxClamps:withRange:")      \
   X(draw_primitives, "drawPrimitives:vertexStart:vertexCount:instanceCount:")                    \
   X(draw_indexed_primitives,                                                                     \
      "drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:"                 \
      "instanceCount:baseVertex:baseInstance:")                                                   \
   X(set_compute_pipeline, "setComputePipelineState:")                                            \
   X(set_buffer, "setBuffer:offset:atIndex:")                                                     \
   X(set_bytes, "setBytes:length:atIndex:")                                                       \
   X(set_textures, "setTextures:withRange:")                                                      \
   X(set_samplers, "setSamplerStates:lodMinClamps:lodMaxClamps:withRange:")                       \
   X(dispatch, "dispatchThreadgroups:threadsPerThreadgroup:")                                     \
   X(set_texture_type, "setTextureType:")                                                         \
   X(set_pixel_format, "setPixelFormat:")                                                         \
   X(set_width, "setWidth:")                                                                      \
   X(set_height, "setHeight:")                                                                    \
   X(set_level_count, "setMipmapLevelCount:")                                                     \
   X(set_array_length, "setArrayLength:")                                                         \
   X(set_sample_count, "setSampleCount:")                                                         \
   X(set_storage_mode, "setStorageMode:")                                                         \
   X(set_usage, "setUsage:")                                                                      \
   X(set_min_filter, "setMinFilter:")                                                             \
   X(set_mag_filter, "setMagFilter:")                                                             \
   X(set_mip_filter, "setMipFilter:")                                                             \
   X(set_s_address_mode, "setSAddressMode:")                                                      \
   X(set_t_address_mode, "setTAddressMode:")                                                      \
   X(set_max_anisotropy, "setMaxAnisotropy:")                                                     \
   X(set_depth_write_enabled, "setDepthWriteEnabled:")                                            \
   X(set_depth_compare_function, "setDepthCompareFunction:")                                      \
   X(set_texture, "setTexture:")                                                                  \
   X(set_load_action, "setLoadAction:")                                                           \
   X(set_store_action, "setStoreAction:")                                                         \
   X(set_resolve_texture, "setResolveTexture:")                                                   \
   X(set_slice, "setSlice:")                                                                      \
   X(set_target_array_length, "setRenderTargetArrayLength:")                                      \
   X(set_resolve_slice, "setResolveSlice:")                                                       \
   X(set_resolve_level, "setResolveLevel:")                                                       \
   X(set_clear_color, "setClearColor:")                                                           \
   X(set_clear_depth, "setClearDepth:")                                                           \
   X(set_clear_stencil, "setClearStencil:")                                                       \
   X(set_visibility_buffer, "setVisibilityResultBuffer:")                                         \
   X(set_compute_function, "setComputeFunction:")                                                 \
   X(set_vertex_function, "setVertexFunction:")                                                   \
   X(set_fragment_function, "setFragmentFunction:")                                               \
   X(set_vertex_descriptor, "setVertexDescriptor:")                                               \
   X(set_input_topology, "setInputPrimitiveTopology:")                                            \
   X(set_raster_sample_count, "setRasterSampleCount:")                                            \
   X(set_depth_pixel_format, "setDepthAttachmentPixelFormat:")                                    \
   X(set_stencil_pixel_format, "setStencilAttachmentPixelFormat:")                                \
   X(set_write_mask, "setWriteMask:")                                                             \
   X(set_blending_enabled, "setBlendingEnabled:")                                                 \
   X(set_source_rgb_factor, "setSourceRGBBlendFactor:")                                           \
   X(set_source_alpha_factor, "setSourceAlphaBlendFactor:")                                       \
   X(set_destination_rgb_factor, "setDestinationRGBBlendFactor:")                                 \
   X(set_destination_alpha_factor, "setDestinationAlphaBlendFactor:")                             \
   X(set_rgb_operation, "setRgbBlendOperation:")                                                  \
   X(set_alpha_operation, "setAlphaBlendOperation:")                                              \
   X(set_format, "setFormat:")                                                                    \
   X(set_offset, "setOffset:")                                                                    \
   X(set_buffer_index, "setBufferIndex:")                                                         \
   X(set_stride, "setStride:")                                                                    \
   X(color_attachments, "colorAttachments")                                                       \
   X(depth_attachment, "depthAttachment")                                                         \
   X(stencil_attachment, "stencilAttachment")                                                     \
   X(attributes, "attributes")                                                                    \
   X(layouts, "layouts")

/* The classes that are made anew */
#define MTL_CLASSES(X)                                                                            \
   X(NSString, "NSString")                                                                        \
   X(MTLComputePipelineDescriptor, "MTLComputePipelineDescriptor")                                \
   X(MTLDepthStencilDescriptor, "MTLDepthStencilDescriptor")                                      \
   X(MTLRenderPassDescriptor, "MTLRenderPassDescriptor")                                          \
   X(MTLRenderPipelineDescriptor, "MTLRenderPipelineDescriptor")                                  \
   X(MTLSamplerDescriptor, "MTLSamplerDescriptor")                                                \
   X(MTLTextureDescriptor, "MTLTextureDescriptor")                                                \
   X(MTLVertexDescriptor, "MTLVertexDescriptor")

/* NSStrings: a function's name, and labels */
#define MTL_STRINGS(X)                                                                            \
   X(main0, "main0")                                                                              \
   X(draw, "Draw")                                                                                \
   X(gx_draw, "GX Draw")                                                                          \
   X(utility_draw, "Utility Draw")                                                                \
   X(compute, "Compute")                                                                          \
   X(vertex_upload, "Vertex Upload")                                                              \
   X(texture_upload, "Texture Upload")                                                            \
   X(temp_texture_upload, "Temp Texture Upload")                                                  \
   X(texture_copy, "Texture Copy")                                                                \
   X(texture_download, "Texture Download")                                                        \
   X(multisample_resolve, "Multisample Resolve")                                                  \
   X(bbox_upload, "BBox Upload")

struct mtl_api
{
   /* objc_msgSend, of no type that a compiler could hold a call against */
   void (*send)(void);
#define MTL_SEL_FIELD(field, name) SEL field;
#define MTL_ID_FIELD(field, name) id field;
   struct { MTL_SELECTORS(MTL_SEL_FIELD) } sel;
   struct { MTL_CLASSES(MTL_ID_FIELD) } cls;
   struct { MTL_STRINGS(MTL_ID_FIELD) } str;
#undef MTL_ID_FIELD
#undef MTL_SEL_FIELD
   bool ready;
};

extern struct mtl_api g_mtl_api;

/* Before any message; and once there are none any more */
void mtl_api_init(void);
void mtl_api_deinit(void);

/* ---- messages, by receiver */

#define MTL_SEND(ret, params) ((ret (*)params)g_mtl_api.send)

/* any object */
#define msg_new(obj)                                                                               \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.new)
#define msg_alloc(obj)                                                                             \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.alloc)
#define msg_retain(obj)                                                                            \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.retain)
#define msg_release(obj)                                                                           \
   MTL_SEND(void, (id, SEL))(obj, g_mtl_api.sel.release)
#define msg_responds_to(obj, selector)                                                             \
   MTL_SEND(BOOL, (id, SEL, SEL))(obj, g_mtl_api.sel.responds_to, selector)
#define msg_utf8_string(obj)                                                                       \
   MTL_SEND(const char*, (id, SEL))(obj, g_mtl_api.sel.utf8_string)
#define msg_init_with_utf8_string(obj, text)                                                       \
   MTL_SEND(id, (id, SEL, const char*))(obj, g_mtl_api.sel.init_with_utf8_string, text)
#define msg_init_with_bytes(obj, bytes, length, encoding)                                          \
   MTL_SEND(id, (id, SEL, const void*, NSUInteger, NSUInteger))                                    \
      (obj, g_mtl_api.sel.init_with_bytes, bytes, length, encoding)
/* errors, arrays and strings */
#define msg_localized_description(obj)                                                             \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.localized_description)
#define msg_count(obj)                                                                             \
   MTL_SEND(NSUInteger, (id, SEL))(obj, g_mtl_api.sel.count)
#define msg_object_at_index(obj, index)                                                            \
   MTL_SEND(id, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.object_at_index, index)
#define msg_object_at(obj, subscript)                                                              \
   MTL_SEND(id, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.object_at, subscript)
/* whatever of Metal's has a label */
#define msg_label(obj)                                                                             \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.label)
#define msg_set_label(obj, label)                                                                  \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_label, label)
#define msg_name(obj)                                                                              \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.name)
/* the device */
#define msg_supports_family(obj, family)                                                           \
   MTL_SEND(BOOL, (id, SEL, NSInteger))(obj, g_mtl_api.sel.supports_family, family)
#define msg_supports_sample_count(obj, count)                                                      \
   MTL_SEND(BOOL, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.supports_sample_count, count)
#define msg_supports_bc_textures(obj)                                                              \
   MTL_SEND(BOOL, (id, SEL))(obj, g_mtl_api.sel.supports_bc_textures)
#define msg_has_unified_memory(obj)                                                                \
   MTL_SEND(BOOL, (id, SEL))(obj, g_mtl_api.sel.has_unified_memory)
#define msg_set_maximize_compilation(obj, enable)                                                  \
   MTL_SEND(void, (id, SEL, BOOL))(obj, g_mtl_api.sel.set_maximize_compilation, enable)
#define msg_new_command_queue(obj)                                                                 \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.new_command_queue)
#define msg_new_fence(obj)                                                                         \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.new_fence)
#define msg_new_buffer(obj, length, options)                                                       \
   MTL_SEND(id, (id, SEL, NSUInteger, NSUInteger))                                                 \
      (obj, g_mtl_api.sel.new_buffer, length, options)
#define msg_new_texture(obj, desc)                                                                 \
   MTL_SEND(id, (id, SEL, id))(obj, g_mtl_api.sel.new_texture, desc)
#define msg_new_library(obj, data, error)                                                          \
   MTL_SEND(id, (id, SEL, void*, id*))(obj, g_mtl_api.sel.new_library, data, error)
#define msg_new_sampler_state(obj, desc)                                                           \
   MTL_SEND(id, (id, SEL, id))(obj, g_mtl_api.sel.new_sampler_state, desc)
#define msg_new_depth_stencil_state(obj, desc)                                                     \
   MTL_SEND(id, (id, SEL, id))(obj, g_mtl_api.sel.new_depth_stencil_state, desc)
#define msg_new_render_pipeline(obj, desc, error)                                                  \
   MTL_SEND(id, (id, SEL, id, id*))(obj, g_mtl_api.sel.new_render_pipeline, desc, error)
#define msg_new_render_pipeline_reflected(obj, desc, options, reflection, error)                   \
   MTL_SEND(id, (id, SEL, id, NSUInteger, id*, id*))                                               \
      (obj, g_mtl_api.sel.new_render_pipeline_reflected, desc, options, reflection, error)
#define msg_new_compute_pipeline_reflected(obj, desc, options, reflection, error)                  \
   MTL_SEND(id, (id, SEL, id, NSUInteger, id*, id*))                                               \
      (obj, g_mtl_api.sel.new_compute_pipeline_reflected, desc, options, reflection, error)
/* libraries, and what a pipeline's functions read */
#define msg_new_function(obj, name)                                                                \
   MTL_SEND(id, (id, SEL, id))(obj, g_mtl_api.sel.new_function, name)
#define msg_arguments(obj)                                                                         \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.arguments)
#define msg_vertex_arguments(obj)                                                                  \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.vertex_arguments)
#define msg_fragment_arguments(obj)                                                                \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.fragment_arguments)
#define msg_index(obj)                                                                             \
   MTL_SEND(NSUInteger, (id, SEL))(obj, g_mtl_api.sel.index)
#define msg_array_length(obj)                                                                      \
   MTL_SEND(NSUInteger, (id, SEL))(obj, g_mtl_api.sel.array_length)
#define msg_type(obj)                                                                              \
   MTL_SEND(NSUInteger, (id, SEL))(obj, g_mtl_api.sel.type)
/* buffers and textures */
#define msg_contents(obj)                                                                          \
   MTL_SEND(void*, (id, SEL))(obj, g_mtl_api.sel.contents)
#define msg_pixel_format(obj)                                                                      \
   MTL_SEND(NSUInteger, (id, SEL))(obj, g_mtl_api.sel.pixel_format)
#define msg_new_texture_view(obj, format, type, levels, slices)                                    \
   MTL_SEND(id, (id, SEL, NSUInteger, NSUInteger, NSRange, NSRange))                               \
      (obj, g_mtl_api.sel.new_texture_view, format, type, levels, slices)
/* the queue and command buffers */
#define msg_command_buffer(obj)                                                                    \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.command_buffer)
#define msg_blit_encoder(obj)                                                                      \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.blit_encoder)
#define msg_compute_encoder(obj)                                                                   \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.compute_encoder)
#define msg_render_encoder(obj, desc)                                                              \
   MTL_SEND(id, (id, SEL, id))(obj, g_mtl_api.sel.render_encoder, desc)
#define msg_add_completed_handler(obj, handler)                                                    \
   MTL_SEND(void, (id, SEL, void*))(obj, g_mtl_api.sel.add_completed_handler, handler)
#define msg_commit(obj)                                                                            \
   MTL_SEND(void, (id, SEL))(obj, g_mtl_api.sel.commit)
#define msg_wait_until_completed(obj)                                                              \
   MTL_SEND(void, (id, SEL))(obj, g_mtl_api.sel.wait_until_completed)
#define msg_status(obj)                                                                            \
   MTL_SEND(NSUInteger, (id, SEL))(obj, g_mtl_api.sel.status)
/* encoders */
#define msg_end_encoding(obj)                                                                      \
   MTL_SEND(void, (id, SEL))(obj, g_mtl_api.sel.end_encoding)
#define msg_update_fence(obj, fence)                                                               \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.update_fence, fence)
#define msg_wait_for_fence(obj, fence)                                                             \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.wait_for_fence, fence)
#define msg_update_fence_after(obj, fence, stages)                                                 \
   MTL_SEND(void, (id, SEL, id, NSUInteger))                                                       \
      (obj, g_mtl_api.sel.update_fence_after, fence, stages)
#define msg_wait_for_fence_before(obj, fence, stages)                                              \
   MTL_SEND(void, (id, SEL, id, NSUInteger))                                                       \
      (obj, g_mtl_api.sel.wait_for_fence_before, fence, stages)
#define msg_copy_buffer(obj, buffer, offset, buffer2, offset2, size)                               \
   MTL_SEND(void, (id, SEL, id, NSUInteger, id, NSUInteger, NSUInteger))                           \
      (obj, g_mtl_api.sel.copy_buffer, buffer, offset, buffer2, offset2, size)
#define msg_copy_buffer_to_texture(obj, buffer, offset, row_bytes, image_bytes, size, texture,     \
      slice, level, origin)                                                                        \
   MTL_SEND(void, (id, SEL, id, NSUInteger, NSUInteger, NSUInteger, MTLSize, id, NSUInteger,       \
         NSUInteger, MTLOrigin))                                                                   \
      (obj, g_mtl_api.sel.copy_buffer_to_texture, buffer, offset, row_bytes, image_bytes, size,    \
         texture, slice, level, origin)
#define msg_copy_texture_to_buffer(obj, texture, slice, level, origin, size, buffer, offset,       \
      row_bytes, image_bytes)                                                                      \
   MTL_SEND(void, (id, SEL, id, NSUInteger, NSUInteger, MTLOrigin, MTLSize, id, NSUInteger,        \
         NSUInteger, NSUInteger))                                                                  \
      (obj, g_mtl_api.sel.copy_texture_to_buffer, texture, slice, level, origin, size, buffer,     \
         offset, row_bytes, image_bytes)
#define msg_copy_texture(obj, texture, slice, level, origin, size, texture2, slice2, level2,       \
      origin2)                                                                                     \
   MTL_SEND(void, (id, SEL, id, NSUInteger, NSUInteger, MTLOrigin, MTLSize, id, NSUInteger,        \
         NSUInteger, MTLOrigin))                                                                   \
      (obj, g_mtl_api.sel.copy_texture, texture, slice, level, origin, size, texture2, slice2,     \
         level2, origin2)
#define msg_set_render_pipeline(obj, state)                                                        \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_render_pipeline, state)
#define msg_set_cull_mode(obj, mode)                                                               \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_cull_mode, mode)
#define msg_set_depth_clip_mode(obj, mode)                                                         \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_depth_clip_mode, mode)
#define msg_set_depth_stencil_state(obj, state)                                                    \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_depth_stencil_state, state)
#define msg_set_viewport(obj, viewport)                                                            \
   MTL_SEND(void, (id, SEL, MTLViewport))(obj, g_mtl_api.sel.set_viewport, viewport)
#define msg_set_scissor_rect(obj, rect)                                                            \
   MTL_SEND(void, (id, SEL, MTLScissorRect))(obj, g_mtl_api.sel.set_scissor_rect, rect)
#define msg_set_visibility_mode(obj, mode, offset)                                                 \
   MTL_SEND(void, (id, SEL, NSUInteger, NSUInteger))                                               \
      (obj, g_mtl_api.sel.set_visibility_mode, mode, offset)
#define msg_set_vertex_buffer(obj, buffer, offset, index)                                          \
   MTL_SEND(void, (id, SEL, id, NSUInteger, NSUInteger))                                           \
      (obj, g_mtl_api.sel.set_vertex_buffer, buffer, offset, index)
#define msg_set_vertex_buffer_offset(obj, offset, index)                                           \
   MTL_SEND(void, (id, SEL, NSUInteger, NSUInteger))                                               \
      (obj, g_mtl_api.sel.set_vertex_buffer_offset, offset, index)
#define msg_set_vertex_bytes(obj, bytes, length, index)                                            \
   MTL_SEND(void, (id, SEL, const void*, NSUInteger, NSUInteger))                                  \
      (obj, g_mtl_api.sel.set_vertex_bytes, bytes, length, index)
#define msg_set_fragment_buffer(obj, buffer, offset, index)                                        \
   MTL_SEND(void, (id, SEL, id, NSUInteger, NSUInteger))                                           \
      (obj, g_mtl_api.sel.set_fragment_buffer, buffer, offset, index)
#define msg_set_fragment_buffer_offset(obj, offset, index)                                         \
   MTL_SEND(void, (id, SEL, NSUInteger, NSUInteger))                                               \
      (obj, g_mtl_api.sel.set_fragment_buffer_offset, offset, index)
#define msg_set_fragment_bytes(obj, bytes, length, index)                                          \
   MTL_SEND(void, (id, SEL, const void*, NSUInteger, NSUInteger))                                  \
      (obj, g_mtl_api.sel.set_fragment_bytes, bytes, length, index)
#define msg_set_fragment_textures(obj, textures, range)                                            \
   MTL_SEND(void, (id, SEL, const id*, NSRange))                                                   \
      (obj, g_mtl_api.sel.set_fragment_textures, textures, range)
#define msg_set_fragment_samplers(obj, states, clamps, clamps2, range)                             \
   MTL_SEND(void, (id, SEL, const id*, const float*, const float*, NSRange))                       \
      (obj, g_mtl_api.sel.set_fragment_samplers, states, clamps, clamps2, range)
#define msg_draw_primitives(obj, primitives, start, count, instances)                              \
   MTL_SEND(void, (id, SEL, NSUInteger, NSUInteger, NSUInteger, NSUInteger))                       \
      (obj, g_mtl_api.sel.draw_primitives, primitives, start, count, instances)
#define msg_draw_indexed_primitives(obj, primitives, count, type, buffer, offset, count2,          \
      vertex, instance)                                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger, NSUInteger, NSUInteger, id, NSUInteger, NSUInteger,        \
         NSInteger, NSUInteger))                                                                   \
      (obj, g_mtl_api.sel.draw_indexed_primitives, primitives, count, type, buffer, offset,        \
         count2, vertex, instance)
#define msg_set_compute_pipeline(obj, state)                                                       \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_compute_pipeline, state)
#define msg_set_buffer(obj, buffer, offset, index)                                                 \
   MTL_SEND(void, (id, SEL, id, NSUInteger, NSUInteger))                                           \
      (obj, g_mtl_api.sel.set_buffer, buffer, offset, index)
#define msg_set_bytes(obj, bytes, length, index)                                                   \
   MTL_SEND(void, (id, SEL, const void*, NSUInteger, NSUInteger))                                  \
      (obj, g_mtl_api.sel.set_bytes, bytes, length, index)
#define msg_set_textures(obj, textures, range)                                                     \
   MTL_SEND(void, (id, SEL, const id*, NSRange))                                                   \
      (obj, g_mtl_api.sel.set_textures, textures, range)
#define msg_set_samplers(obj, states, clamps, clamps2, range)                                      \
   MTL_SEND(void, (id, SEL, const id*, const float*, const float*, NSRange))                       \
      (obj, g_mtl_api.sel.set_samplers, states, clamps, clamps2, range)
#define msg_dispatch(obj, threadgroups, threadgroup)                                               \
   MTL_SEND(void, (id, SEL, MTLSize, MTLSize))                                                     \
      (obj, g_mtl_api.sel.dispatch, threadgroups, threadgroup)
/* descriptors */
#define msg_set_texture_type(obj, type)                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_texture_type, type)
#define msg_set_pixel_format(obj, format)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_pixel_format, format)
#define msg_set_width(obj, width)                                                                  \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_width, width)
#define msg_set_height(obj, height)                                                                \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_height, height)
#define msg_set_level_count(obj, count)                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_level_count, count)
#define msg_set_array_length(obj, length)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_array_length, length)
#define msg_set_sample_count(obj, count)                                                           \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_sample_count, count)
#define msg_set_storage_mode(obj, mode)                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_storage_mode, mode)
#define msg_set_usage(obj, usage)                                                                  \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_usage, usage)
#define msg_set_min_filter(obj, filter)                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_min_filter, filter)
#define msg_set_mag_filter(obj, filter)                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_mag_filter, filter)
#define msg_set_mip_filter(obj, filter)                                                            \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_mip_filter, filter)
#define msg_set_s_address_mode(obj, mode)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_s_address_mode, mode)
#define msg_set_t_address_mode(obj, mode)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_t_address_mode, mode)
#define msg_set_max_anisotropy(obj, anisotropy)                                                    \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_max_anisotropy, anisotropy)
#define msg_set_depth_write_enabled(obj, enable)                                                   \
   MTL_SEND(void, (id, SEL, BOOL))(obj, g_mtl_api.sel.set_depth_write_enabled, enable)
#define msg_set_depth_compare_function(obj, function)                                              \
   MTL_SEND(void, (id, SEL, NSUInteger))                                                           \
      (obj, g_mtl_api.sel.set_depth_compare_function, function)
#define msg_set_texture(obj, texture)                                                              \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_texture, texture)
#define msg_set_load_action(obj, action)                                                           \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_load_action, action)
#define msg_set_store_action(obj, action)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_store_action, action)
#define msg_set_resolve_texture(obj, texture)                                                      \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_resolve_texture, texture)
#define msg_set_slice(obj, slice)                                                                  \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_slice, slice)
#define msg_set_target_array_length(obj, length)                                                   \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_target_array_length, length)
#define msg_set_resolve_slice(obj, slice)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_resolve_slice, slice)
#define msg_set_resolve_level(obj, level)                                                          \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_resolve_level, level)
#define msg_set_clear_color(obj, color)                                                            \
   MTL_SEND(void, (id, SEL, MTLClearColor))(obj, g_mtl_api.sel.set_clear_color, color)
#define msg_set_clear_depth(obj, depth)                                                            \
   MTL_SEND(void, (id, SEL, double))(obj, g_mtl_api.sel.set_clear_depth, depth)
#define msg_set_clear_stencil(obj, stencil)                                                        \
   MTL_SEND(void, (id, SEL, uint32_t))(obj, g_mtl_api.sel.set_clear_stencil, stencil)
#define msg_set_visibility_buffer(obj, buffer)                                                     \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_visibility_buffer, buffer)
#define msg_set_compute_function(obj, function)                                                    \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_compute_function, function)
#define msg_set_vertex_function(obj, function)                                                     \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_vertex_function, function)
#define msg_set_fragment_function(obj, function)                                                   \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_fragment_function, function)
#define msg_set_vertex_descriptor(obj, desc)                                                       \
   MTL_SEND(void, (id, SEL, id))(obj, g_mtl_api.sel.set_vertex_descriptor, desc)
#define msg_set_input_topology(obj, topology)                                                      \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_input_topology, topology)
#define msg_set_raster_sample_count(obj, count)                                                    \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_raster_sample_count, count)
#define msg_set_depth_pixel_format(obj, format)                                                    \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_depth_pixel_format, format)
#define msg_set_stencil_pixel_format(obj, format)                                                  \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_stencil_pixel_format, format)
#define msg_set_write_mask(obj, mask)                                                              \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_write_mask, mask)
#define msg_set_blending_enabled(obj, enable)                                                      \
   MTL_SEND(void, (id, SEL, BOOL))(obj, g_mtl_api.sel.set_blending_enabled, enable)
#define msg_set_source_rgb_factor(obj, factor)                                                     \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_source_rgb_factor, factor)
#define msg_set_source_alpha_factor(obj, factor)                                                   \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_source_alpha_factor, factor)
#define msg_set_destination_rgb_factor(obj, factor)                                                \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_destination_rgb_factor, factor)
#define msg_set_destination_alpha_factor(obj, factor)                                              \
   MTL_SEND(void, (id, SEL, NSUInteger))                                                           \
      (obj, g_mtl_api.sel.set_destination_alpha_factor, factor)
#define msg_set_rgb_operation(obj, operation)                                                      \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_rgb_operation, operation)
#define msg_set_alpha_operation(obj, operation)                                                    \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_alpha_operation, operation)
#define msg_set_format(obj, format)                                                                \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_format, format)
#define msg_set_offset(obj, offset)                                                                \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_offset, offset)
#define msg_set_buffer_index(obj, index)                                                           \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_buffer_index, index)
#define msg_set_stride(obj, stride)                                                                \
   MTL_SEND(void, (id, SEL, NSUInteger))(obj, g_mtl_api.sel.set_stride, stride)
#define msg_color_attachments(obj)                                                                 \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.color_attachments)
#define msg_depth_attachment(obj)                                                                  \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.depth_attachment)
#define msg_stencil_attachment(obj)                                                                \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.stencil_attachment)
#define msg_attributes(obj)                                                                        \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.attributes)
#define msg_layouts(obj)                                                                           \
   MTL_SEND(id, (id, SEL))(obj, g_mtl_api.sel.layouts)

/* ---- what is more than one message */

/* An NSString, to be released */
id mtl_string_new(const char *text);
void mtl_set_label_text(id object, const char *text);
/* A descriptor of a 2D texture of one level that only the GPU has, to be released */
mtl_desc_t mtl_texture_desc_new(MTLPixelFormat format, NSUInteger width, NSUInteger height);

/* ---- not messages */

/* What @autoreleasepool is to clang */
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);

/* Without a destructor the bytes are copied; mtl_data_free has free() take them */
extern mtl_data_t dispatch_data_create(const void *bytes, size_t size, void *queue,
      const void *destructor);
extern void dispatch_release(mtl_data_t data);
extern const void *const _dispatch_data_destructor_free;
#define mtl_data_free _dispatch_data_destructor_free

/* The class of a block that is still on the stack */
extern void *_NSConcreteStackBlock[32];

#endif
