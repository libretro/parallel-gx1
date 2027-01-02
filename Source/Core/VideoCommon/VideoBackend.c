/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VideoBackend.h"

#include <retro_miscellaneous.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/VideoContexts/ContextStatus.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/BPStructs.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GraphicsMods.h"
#include "VideoCommon/HiresTextures.h"
#include "VideoCommon/PixelEngine.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderDump.h"
#include "VideoCommon/TMEM.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/TextureDecoder.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VideoState.h"
#include "VideoCommon/Widescreen.h"
#include "VideoCommon/XFStateManager.h"

#ifdef _WIN32
#include <windows.h>

/* Laptops with two GPUs give a program that exports these the fast one: NVIDIA's drivers from 302
 * on, and AMD's from 13.35 on */
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
#endif

/* Every one this build has, the default first */
static const struct video_backend *const s_backends[] = {
#if defined(HAS_VULKAN) && defined(__APPLE__)
      /* macOS has OpenGL as deprecated */
      &g_vulkan_backend,
#endif
#ifdef _WIN32
      &g_d3d11_backend, &g_d3d12_backend,
#endif
#ifdef HAS_OPENGL
      &g_ogl_backend,
#endif
#if defined(HAS_VULKAN) && !defined(__APPLE__)
      &g_vulkan_backend,
#endif
#ifdef HAVE_DEKO3D
      &g_deko3d_backend,
#endif
#ifdef HAVE_METAL
      &g_metal_backend,
#endif
#ifdef HAS_OPENGL
      &g_software_backend,
#endif
      &g_null_backend};

const struct video_backend *g_video_backend;

/* The video code is up for the CPU thread to ask things of */
static bool s_initialized;
/* The game reads the performance counters */
static bool s_reads_queries;

/* What the game drew that is on the GPU alone, between a context and the next */
static u8 *s_kept;
static size_t s_kept_size;

const char *video_backend_config_name(void)
{
   return g_video_backend->name;
}

static void activate_named(void *user, const char *name)
{
   size_t i;
   (void)user;
   if (!*name || !g_video_backend)
      g_video_backend = s_backends[0];
   for (i = 0; i < ARRAY_SIZE(s_backends); i++)
   {
      if (!strcmp(s_backends[i]->name, name))
      {
         g_video_backend = s_backends[i];
         return;
      }
   }
}

void video_backend_activate(void)
{
   config_read_string(&MAIN_GFX_BACKEND, activate_named, NULL);
}

void video_backend_populate_info(void)
{
   /* The info is there while the core runs, and the GPU thread reads it */
   if (!core_is_uninitialized(core_system_instance()))
      return;

   video_config_refresh(&g_Config);
   /* nothing is left of another backend's */
   memset(&g_backend_info, 0, sizeof(g_backend_info));
   video_backend_activate();
   g_video_backend->fill_info();
   if (g_backend_info.api_type == API_TYPE_NOTHING)
      return;
   /* after the info, which says what the system can do of the settings */
   video_config_verify_validity(&g_Config);
}

struct vi_swap
{
   u32 xfb_addr;
   u32 fb_width;
   u32 fb_stride;
   u32 fb_height;
   u64 ticks;
};

static void vi_swap_on_gpu(void *data)
{
   const struct vi_swap *const swap = (const struct vi_swap *)data;
   presenter_vi_swap(swap->xfb_addr, swap->fb_width, swap->fb_stride, swap->fb_height, swap->ticks);
}

static void flush_copies_on_gpu(void *data)
{
   (void)data;
   texture_cache_flush_efb_copies();
}

static void set_next_swap_on_gpu(void *data)
{
   presenter_set_next_swap_ticks(*(const u64 *)data);
}

void video_output_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks)
{
   core_system_t *const system = core_system_instance();
   const video_interface_t *vi;
   u64 next_ticks;

   if (!s_initialized || !presenter_active())
      return;

   if (!video_config_cpu_has(VIDEO_CPU_IMMEDIATE_XFB))
   {
      struct vi_swap swap;
      swap.xfb_addr = xfb_addr;
      swap.fb_width = fb_width;
      swap.fb_stride = fb_stride;
      swap.fb_height = fb_height;
      swap.ticks = ticks;
      fifo_sync_gpu(core_system_fifo(system), true);
      /* The swap has them written to RAM, which is to be at the same time for the CPU each time.
       * The GPU thread is done, so this one can look. */
      if (       fifo_use_deterministic_gpu_thread(core_system_fifo(system))
            && texture_cache_has_pending_copies())
         async_requests_push_blocking(flush_copies_on_gpu, NULL);
      async_requests_push(vi_swap_on_gpu, &swap, sizeof(swap));
   }

   /* when the next one is likely shown */
   vi = core_system_video_interface(system);
   next_ticks = ticks
         + (u64)st_ticks_per_second(core_system_timers(system))
               * vi_target_refresh_rate_denominator(vi) / vi_target_refresh_rate_numerator(vi);
   async_requests_push(set_next_swap_on_gpu, &next_ticks, sizeof(next_ticks));
}

static void flush_queries_on_gpu(void *data)
{
   (void)data;
   gfx_flush_query_results();
}

u32 video_query_result(u32 type)
{
   core_system_t *const system = core_system_instance();
   if (!video_config_cpu_has(VIDEO_CPU_PERF_QUERIES))
      return 0;
   s_reads_queries = true;
   libretro_picture_is_read();
   fifo_sync_gpu(core_system_fifo(system), true);
   /* on a single core what was gathered last may be yet to be drawn */
   if (!gfx_is_query_flushed() || !core_system_is_dual_core(system))
      async_requests_push_blocking(flush_queries_on_gpu, NULL);
   return gfx_get_query_result(type);
}

struct bounding_box_read
{
   u32 side;
   u16 value;
};

static void read_bounding_box_on_gpu(void *data)
{
   struct bounding_box_read *const read = (struct bounding_box_read *)data;
   read->value = bounding_box_get(read->side);
}

u16 video_bounding_box(u32 side)
{
   static bool told_disabled;
   static bool told_unsupported;
   struct bounding_box_read read;

   if (!video_config_cpu_has(VIDEO_CPU_BBOX))
   {
      if (!told_disabled)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "BBox shall be used but it is disabled. Please use a gameini to enable it for "
               "this game.");
      told_disabled = true;
   }
   else if (!g_backend_info.bSupportsBBox)
   {
      if (!told_unsupported)
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "This game requires bounding box emulation to run properly but your graphics card "
               "or its drivers do not support it. As a result you will experience bugs or "
               "freezes while running this game.");
      told_unsupported = true;
   }

   fifo_sync_gpu(core_system_fifo(core_system_instance()), true);
   if (video_config_cpu_has(VIDEO_CPU_BBOX))
      libretro_picture_is_read();
   read.side = side;
   read.value = 0;
   async_requests_push_blocking(read_bounding_box_on_gpu, &read);
   return read.value;
}

static void do_state_on_gpu(void *data)
{
   video_state_do((pointer_wrap_t *)data);
}

void video_do_state(pointer_wrap_t *p)
{
   if (core_system_is_dual_core(core_system_instance()))
      async_requests_push_blocking(do_state_on_gpu, p);
   else
      video_state_do(p);
}

static void do_queries(pointer_wrap_t *p)
{
   u32 counts[GFX_QUERY_COUNTS] = {0};
   if (!pointer_wrap_is_read(p))
      gfx_save_query(counts);
   pointer_wrap_do(p, counts, sizeof(counts));
   if (pointer_wrap_is_read(p))
      gfx_load_query(counts);
}

void video_do_query_state(pointer_wrap_t *p)
{
   /* To have all of them takes the GPU to be done: not each time a frontend runs ahead, in a game
    * that does not read them */
   bool is_whole = s_reads_queries;
   pointer_wrap_do_bool(p, &is_whole);
   if (!is_whole && p->mode != POINTER_WRAP_MEASURE)
      return;
   if (p->mode == POINTER_WRAP_WRITE)
      gfx_flush_query_results();
   do_queries(p);
}

/* The emulated state, set up once: a context given back in the middle of a game keeps it */
static void init_emulated_state(void)
{
   core_system_t *const system = core_system_instance();
   cp_init(core_system_command_processor(system));
   fifo_init(core_system_fifo(system));
   pe_init(core_system_pixel_engine(system));
   bp_init();
   vlm_init();
   vsm_init(core_system_vertex_shader_manager(system));
   gsm_init(core_system_geometry_shader_manager(system));
   psm_init(core_system_pixel_shader_manager(system));
   xf_state_init(core_system_xf_state(system));
   tmem_init();
}

/* The EFB, the copies made of it, what the stages draw with, and what goes with the objects
 * a context has */
static void do_kept(pointer_wrap_t *p)
{
   vertex_manager_do_state(p);
   fbm_do_state(p);
   tmem_do_state(p);
   texture_cache_do_state(p);
   bounding_box_do_state(p);
   widescreen_do_state(p);
   do_queries(p);
}

void video_backend_forget_pictures(void)
{
   free(s_kept);
   s_kept = NULL;
   s_kept_size = 0;
}

void video_backend_keep_pictures(void)
{
   pointer_wrap_t p;
   u8 *cursor = NULL; /* counted up from 0 */

   /* where the backend did not come up, those of the last that did are for the next */
   if (!s_initialized || !libretro_context_is_initialized())
      return;
   video_backend_forget_pictures();

   /* what was gathered is drawn to this EFB, and counted */
   vertex_manager_flush();
   gfx_flush_query_results();

   pointer_wrap_init(&p, &cursor, 0, POINTER_WRAP_MEASURE);
   do_kept(&p);
   s_kept_size = (size_t)(uintptr_t)cursor;
   s_kept = (u8 *)malloc(s_kept_size);
   if (!s_kept)
      return;

   cursor = s_kept;
   pointer_wrap_init(&p, &cursor, s_kept_size, POINTER_WRAP_WRITE);
   do_kept(&p);
   if (p.mode != POINTER_WRAP_WRITE)
      video_backend_forget_pictures();
}

/* Into the context there is now */
static void give_pictures_back(void)
{
   pointer_wrap_t p;
   u8 *cursor = s_kept;
   if (!s_kept)
      return;
   pointer_wrap_init(&p, &cursor, s_kept_size, POINTER_WRAP_READ);
   do_kept(&p);
   texture_cache_load_binds();
   video_backend_forget_pictures();
}

/* What is made of the emulated state is on a GPU that had none of it: all of it again */
static void redo_from_state(void)
{
   video_config_redo_constants();
   psm_redo(core_system_pixel_shader_manager(core_system_instance()));
   gfx_vertex_manager_invalidate_constants();
   bp_reload();
}

bool video_backend_init_shared(struct gfx_device *gfx, struct gfx_perf_query *perf_query,
      struct gfx_bounding_box *bounding_box)
{
   const bool game_goes_on = libretro_context_is_initialized();
   bool has_texture_cache;

   if (!gfx || !perf_query || !bounding_box)
   {
      bounding_box_delete(bounding_box);
      gfx_perf_query_delete(perf_query);
      gfx_device_delete(gfx);
      return false;
   }

   if (!game_goes_on)
   {
      s_reads_queries = false;
      memset(&g_main_cp_state, 0, sizeof(g_main_cp_state));
      memset(&g_preprocess_cp_state, 0, sizeof(g_preprocess_cp_state));
      memset(s_tex_mem, 0, sizeof(s_tex_mem));
   }
   s_initialized = true;

   /* until video_backend_shutdown_shared */
   g_gfx = gfx;
   g_perf_query = perf_query;
   g_bounding_box = bounding_box;

   /* before what is made here takes from the settings: nothing tells it of them again until they
    * change */
   video_config_verify_validity(&g_Config);
   video_config_activate();
   has_texture_cache = texture_cache_init();
   widescreen_init();
   if (!vertex_manager_init() || !shader_cache_init()
         || !g_gfx_ops->perf_query_initialize(g_perf_query) || !presenter_init()
         || !fbm_init(g_ActiveConfig.iEFBScale) || !has_texture_cache
         || (g_backend_info.bSupportsBBox && !bounding_box_initialize(g_bounding_box)))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to initialize renderer classes");
      g_video_backend->shutdown();
      return false;
   }

   graphics_mods_init();
   if (!game_goes_on)
      init_emulated_state();

   if (g_Config.bDumpTextures)
      core_display_message("Texture Dumping is enabled. This will reduce performance.");

   shader_cache_load();
   hires_textures_init();
   /* the texture pack went with the context before */
   if (game_goes_on)
   {
      hires_textures_update();
      give_pictures_back();
      redo_from_state();
   }
   return true;
}

void video_backend_shutdown_shared(void)
{
   hires_textures_free();
   /* the GBAs render into the GPU's memory: given back before it goes */
   gba_screens_revoke();
   presenter_free();

   shader_cache_shutdown();
   texture_cache_shutdown();

   bounding_box_delete(g_bounding_box);
   g_bounding_box = NULL;
   gfx_perf_query_delete(g_perf_query);
   g_perf_query = NULL;
   graphics_mods_free();
   texture_cache_free();
   fbm_free();
   shader_cache_free();
   /* nothing compiles now: every thread's rslc block goes */
   shader_arenas_free();
   vertex_manager_free();
   widescreen_free();
   gfx_device_delete(g_gfx);
   g_gfx = NULL;

   s_initialized = false;

   /* the loaders stay with the emulated state, for a context given back mid-game */
   vlm_clear_native_formats();
}
