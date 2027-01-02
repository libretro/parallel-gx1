/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <libretro.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCode.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/WiimoteReal/WiimoteReal.h"
#include "Core/IOS/Network/MacAddress.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"
#include "DiscIO/Enums.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/Common/PatchManager.h"
#include "DolphinLibretro/Input.h"
#include "DolphinLibretro/Log.h"
#include "DolphinLibretro/VR.h"
#include "VideoCommon/GBAScreens.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfig.h"

/* ---- The options that are a setting */

/* An option that is on or off, or a number; def is for a frontend without a value for it. Those
 * that are live change while the game runs. */
typedef struct bool_option
{
   config_bool_t *setting;
   const char *key;
   bool def;
   bool is_live;
} bool_option_t;

typedef struct int_option
{
   config_int_t *setting;
   const char *key;
   int def;
   bool is_live;
} int_option_t;

static const bool_option_t s_bool_options[] = {
   /* the core */
   { &MAIN_ACCURATE_CPU_CACHE, libretro_option_core_main_accurate_cpu_cache, false, false },
#if !defined(_DEBUG) && !defined(__SWITCH__)
   { &MAIN_FASTMEM, libretro_option_core_fastmem, true, false },
   { &MAIN_FASTMEM_ARENA, libretro_option_core_fastmem_arena, true, false },
#endif
   { &MAIN_CPU_THREAD, libretro_option_core_main_cpu_thread, true, false },
   /* dual core's GPU thread kept in step with the CPU thread */
   { &MAIN_SYNC_GPU, libretro_option_core_main_sync_gpu, false, false },
   { &MAIN_LOAD_GAME_INTO_MEMORY, libretro_option_core_main_load_game_into_memory, false, false },
   { &MAIN_ENABLE_CHEATS, libretro_option_core_cheats_enabled, false, false },
   { &MAIN_SKIP_IPL, libretro_option_core_skip_gc_bios, true, false },
   { &MAIN_MMU, libretro_option_core_main_mmu, false, false },
   { &MAIN_FAST_DISC_SPEED, libretro_option_core_fast_disc_speed, false, false },
   { &MAIN_DSP_HLE, libretro_option_audio_dsp_hle, true, false },
   { &MAIN_DSP_JIT, libretro_option_audio_dsp_jit, true, false },
   { &MAIN_BLUETOOTH_PASSTHROUGH_ENABLED, libretro_option_main_bluetooth_bluetooth_passthrough,
     false, false },
   /* the Wii's own */
   { &SYSCONF_WIDESCREEN, libretro_option_sysconf_widescreen, true, false },
   { &SYSCONF_PROGRESSIVE_SCAN, libretro_option_sysconf_progressive_scan, true, false },
   { &SYSCONF_PAL60, libretro_option_sysconf_pal60, true, false },
   { &SYSCONF_WIIMOTE_MOTOR, libretro_option_sysconf_enable_rumble, true, false },
   /* the picture */
   { &GFX_WIDESCREEN_HACK, libretro_option_gfx_settings_widescreen_hack, false, false },
   { &GFX_ENABLE_PIXEL_LIGHTING, libretro_option_gfx_settings_enable_pixel_lighting, false,
     true },
   { &GFX_FAST_DEPTH_CALC, libretro_option_gfx_settings_fast_depth_calculation, true, true },
   { &GFX_WAIT_FOR_SHADERS_BEFORE_STARTING, libretro_option_gfx_settings_wait_for_shaders, false,
     false },
   { &GFX_MODS_ENABLE, libretro_option_gfx_settings_mods_enable, false, true },
   { &GFX_PERF_QUERIES_ENABLE, libretro_option_gfx_gamespecific_gfx_perf_queries_enable, false,
     true },
   { &GFX_HIRES_TEXTURES, libretro_option_gfx_enhancements_load_custom_textures, false, true },
   { &GFX_CACHE_HIRES_TEXTURES, libretro_option_gfx_enhancements_cache_custom_textures, false,
     true },
   { &GFX_ENHANCE_FORCE_TRUE_COLOR, libretro_option_gfx_enhancements_force_true_color, true,
     true },
   { &GFX_ENHANCE_DISABLE_COPY_FILTER,
     libretro_option_gfx_enhancements_gfx_enhance_disable_copy_filter, true, true },
   { &GFX_ENHANCE_HDR_OUTPUT, libretro_option_gfx_enhancements_gfx_enhance_hdr_output, false,
     true },
   { &GFX_ENHANCE_ARBITRARY_MIPMAP_DETECTION,
     libretro_option_gfx_enhancements_gfx_arbitrary_mipmap_detection, false, true },
   { &GFX_HACK_EFB_ACCESS_ENABLE, libretro_option_gfx_hacks_efb_access_enable, false, true },
   { &GFX_HACK_EFB_DEFER_INVALIDATION, libretro_option_gfx_hacks_efb_access_defer_invalidation,
     false, true },
   { &GFX_HACK_BBOX_ENABLE, libretro_option_gfx_hacks_bbox_enabled, false, true },
   { &GFX_HACK_FORCE_PROGRESSIVE, libretro_option_gfx_hacks_force_progressive, true, true },
   { &GFX_HACK_SKIP_EFB_COPY_TO_RAM, libretro_option_gfx_hacks_efb_to_texture, true, true },
   { &GFX_HACK_SKIP_XFB_COPY_TO_RAM, libretro_option_gfx_hacks_xfb_to_texture_enable, true, true },
   { &GFX_HACK_DISABLE_COPY_TO_VRAM, libretro_option_gfx_hacks_efb_to_vram, false, true },
   { &GFX_HACK_DEFER_EFB_COPIES, libretro_option_gfx_hacks_defer_efb_copies, true, true },
   { &GFX_HACK_IMMEDIATE_XFB, libretro_option_gfx_hacks_immediate_xfb, false, true },
   { &GFX_HACK_SKIP_DUPLICATE_XFBS, libretro_option_gfx_hacks_skip_dupe_frames, true, true },
   { &GFX_HACK_EARLY_XFB_OUTPUT, libretro_option_gfx_hacks_early_xfb_output, true, true },
   { &GFX_HACK_COPY_EFB_SCALED, libretro_option_gfx_hacks_efb_scaled_copy, true, true },
   { &GFX_HACK_EFB_EMULATE_FORMAT_CHANGES, libretro_option_gfx_hacks_efb_emulate_format_changes,
     false, true },
   { &GFX_HACK_VERTEX_ROUNDING, libretro_option_gfx_hacks_vertex_rounding, false, true },
   { &GFX_HACK_FAST_TEXTURE_SAMPLING, libretro_option_gfx_hacks_fast_texture_sampling, true,
     true },
#ifdef __APPLE__
   { &GFX_HACK_NO_MIPMAPPING, libretro_option_gfx_hacks_no_mipmapping, false, true },
#endif
};

static const int_option_t s_int_options[] = {
   { &MAIN_CPU_CORE, libretro_option_core_cpu_core, CPU_CORE_PLATFORM_DEFAULT, false },
   { &GFX_EFB_SCALE, libretro_option_gfx_settings_efb_scale, 1, false },
   { &GFX_SHADER_COMPILATION_MODE, libretro_option_gfx_settings_shader_compilation_mode,
     SHADER_COMPILATION_ASYNCHRONOUS_UBERSHADERS, true },
   { &GFX_SAFE_TEXTURE_CACHE_COLOR_SAMPLES, libretro_option_gfx_settings_texture_cache_accuracy,
     128, true },
   { &GFX_ENHANCE_FORCE_TEXTURE_FILTERING,
     libretro_option_gfx_enhancements_force_texture_filtering_mode, TEXTURE_FILTERING_DEFAULT,
     true },
   { &GFX_ENHANCE_MAX_ANISOTROPY, libretro_option_gfx_enhancements_max_anisotropy,
     ANISOTROPIC_FILTERING_1X, true },
   { &GFX_HACK_EFB_ACCESS_TILE_SIZE, libretro_option_gfx_hacks_efb_access_tile_size, 64, true },
};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

static void load_options(void)
{
   size_t i;
   for (i = 0; i < COUNT(s_bool_options); i++)
   {
      const bool_option_t *const option = &s_bool_options[i];
      config_set_bool(CONFIG_LAYER_BASE, option->setting,
            libretro_options_get_bool(option->key, option->def));
   }
   for (i = 0; i < COUNT(s_int_options); i++)
   {
      const int_option_t *const option = &s_int_options[i];
      config_set_int(CONFIG_LAYER_BASE, option->setting,
            libretro_options_get_int(option->key, option->def));
   }
}

/* ---- The ones that are more than that */

/* 1 to 3: 2x, 4x and 8x MSAA, 4 to 6: the same with SSAA; anything else is none */
static void load_anti_aliasing(void)
{
   static const unsigned samples[] = { 1, 2, 4, 8, 2, 4, 8 };
   const int mode                  =
         libretro_options_get_int(libretro_option_gfx_settings_anti_aliasing, 0);
   const bool is_known             = mode > 0 && mode < (int)COUNT(samples);
   config_set_uint(CONFIG_LAYER_BASE, &GFX_MSAA, is_known ? samples[mode] : 1);
   config_set_bool(CONFIG_LAYER_BASE, &GFX_SSAA, is_known && mode > 3);
}

static void load_language(void)
{
   const int language =
         libretro_options_get_int(libretro_option_core_language, DISC_LANGUAGE_ENGLISH);
   config_set_uint(CONFIG_LAYER_BASE, &SYSCONF_LANGUAGE, (uint32_t)language);
   config_set_int(CONFIG_LAYER_BASE, &MAIN_GC_LANGUAGE,
         disc_language_to_gamecube((disc_language_t)language));
}

/* The device under the console; a value that is not a number is none, as the option's default */
static void load_serial_port(void)
{
   const char *const value =
         libretro_options_get_string(libretro_option_sysconf_gc_sp1_device, "");
   char *end;
   long device = strtol(value, &end, 10);
   if (end == value || *end)
      device = EXI_DEVICE_NONE;
   config_set_int(CONFIG_LAYER_BASE, &MAIN_EXI_DEVICE[EXI_SLOT_SP1], (int32_t)device);
}

static void set_clock(int layer)
{
   const double clock = patch_manager_cpu_clock(
         libretro_options_get_double(libretro_option_core_cpu_clock_rate, 0.0));
   config_set_float(layer, &MAIN_OVERCLOCK, (float)clock);
   config_set_bool(layer, &MAIN_OVERCLOCK_ENABLE, clock != 1.0);
}

#if defined(IPHONEOS) || defined(__SWITCH__)
static bool can_run_jit(void)
{
#ifdef IPHONEOS
   struct retro_exec_mem_alloc probe;
   bool is_capable = false;
   memset(&probe, 0, sizeof(probe));
   probe.version = 1;
   if (libretro_environ_cb(RETRO_ENVIRONMENT_EXEC_MEM_ALLOC, &probe))
      return probe.mode != RETRO_EXEC_MEM_MODE_UNAVAILABLE;
   return libretro_environ_cb(RETRO_ENVIRONMENT_GET_JIT_CAPABLE, &is_capable) && is_capable;
#else
   return common_executable_memory_available();
#endif
}

static void go_without_jit(void)
{
   const int core = config_get_int(&MAIN_CPU_CORE);
   if (core == CPU_CORE_JIT64 || core == CPU_CORE_JITARM64)
      config_set_int(CONFIG_LAYER_BASE, &MAIN_CPU_CORE, CPU_CORE_CACHED_INTERPRETER);
   config_set_int(CONFIG_LAYER_BASE, &GFX_VERTEX_LOADER_TYPE, VERTEX_LOADER_SOFTWARE);
   core_display_message("CPU: Just in time compiler disabled as unavailable on your system");
}
#endif

/* Slot A holds the game's own card. Set for this run alone: the shared card is back once the option
 * is. */
static void insert_game_card(const char *path)
{
   config_set_string(CONFIG_LAYER_CURRENT_RUN, &MAIN_MEMCARD_PATH[EXI_SLOT_A], path);
   config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_EXI_DEVICE[EXI_SLOT_A],
         EXI_DEVICE_MEMORY_CARD);
}

void libretro_settings_load(const char *game_card)
{
   /* What follows the settings is told of them once, when all are there */
   common_config_guard_begin();

   load_options();
   load_language();
   load_serial_port();
   load_anti_aliasing();
   set_clock(CONFIG_LAYER_BASE);
   gecko_set_code_handler_enabled(
         libretro_options_get_bool(libretro_option_core_gecko_code_handler, true));
   gba_screens_set_shown(
         libretro_options_get_bool(libretro_option_sysconf_gc_gba_screens, true));
#if defined(_DEBUG) || defined(__SWITCH__)
   config_set_bool(CONFIG_LAYER_BASE, &MAIN_FASTMEM, false);
   config_set_bool(CONFIG_LAYER_BASE, &MAIN_FASTMEM_ARENA, false);
#endif
   config_set_bool(CONFIG_LAYER_BASE, &MAIN_WIIMOTE_CONTINUOUS_SCANNING,
         libretro_options_get_bool(libretro_option_sysconf_wiimote_continuous_scanning, false)
         || !strcmp(libretro_options_get_string(libretro_option_wiimote_default_device, ""),
               "real"));
   config_set_uint(CONFIG_LAYER_BASE, &SYSCONF_SENSOR_BAR_POSITION,
         (uint32_t)libretro_options_get_int(libretro_option_sysconf_sensor_bar_position, 0));
   if (game_card)
      insert_game_card(game_card);

   /* The picture is stretched over the frame; the Aspect Ratio option sets the aspect ratio the
    * frontend shows it at (Main.c, frame_aspect) */
   config_set_int(CONFIG_LAYER_BASE, &GFX_ASPECT_RATIO, ASPECT_MODE_STRETCH);
   config_set_bool(CONFIG_LAYER_BASE, &GFX_BACKEND_MULTITHREADING, false);
   /* as many compiler threads as the machine has to spare, for building pipelines both before the
    * game starts and while it runs */
   config_set_int(CONFIG_LAYER_BASE, &GFX_SHADER_COMPILER_THREADS, -1);
   config_set_int(CONFIG_LAYER_BASE, &GFX_SHADER_PRECOMPILER_THREADS, -1);
   config_set_bool(CONFIG_LAYER_BASE, &GFX_SHADER_CACHE,
         libretro_options_get_bool(libretro_option_gfx_settings_shader_cache, false)
         && !common_is_uwp());

   if (libretro_vr_enabled())
      libretro_vr_apply_config();
   g_core_config.boot_to_pause = true;
#if defined(IPHONEOS) || defined(__SWITCH__)
   if (!can_run_jit())
      go_without_jit();
#endif

   common_config_guard_end();
}

/* GPU texture decoding, auto: with Vulkan, which decodes ahead of the frame's draws */
static void load_texture_decoding(void)
{
   const char *const decoding =
         libretro_options_get_string(libretro_option_gfx_settings_gpu_texture_decoding, "auto");
   config_set_bool(CONFIG_LAYER_BASE, &GFX_ENABLE_GPU_TEXTURE_DECODING,
         strcmp(decoding, "auto")
               ? libretro_options_get_bool(libretro_option_gfx_settings_gpu_texture_decoding, false)
               : libretro_hw_render.context_type == RETRO_HW_CONTEXT_VULKAN);
}

void libretro_settings_load_for_context(void)
{
   load_texture_decoding();
   /* Lines and points expanded to triangles in the vertex shader with Vulkan: their pipelines have
    * no geometry shader stage, and the ubershader ones are the triangles' (a third as many). */
   config_set_bool(CONFIG_LAYER_BASE, &GFX_PREFER_VS_FOR_LINE_POINT_EXPANSION,
         libretro_hw_render.context_type == RETRO_HW_CONTEXT_VULKAN);
}

void libretro_settings_load_microphones(void)
{
   if (!libretro_has_microphone_support)
      return;
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_EMULATE_WII_SPEAK,
         libretro_options_get_bool(libretro_option_sysconf_wii_speak_enable, false));
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WII_SPEAK_MUTED,
         libretro_options_get_bool(libretro_option_sysconf_wii_speak_muted, false));
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_EMULATE_LOGITECH_MIC[0],
         libretro_options_get_bool(libretro_option_sysconf_wii_logi_microphone_enable, false));
}

void libretro_settings_apply_clocks(void)
{
   const double rate = patch_manager_field_rate();
   set_clock(CONFIG_LAYER_CURRENT_RUN);
   config_set_float(CONFIG_LAYER_CURRENT_RUN, &MAIN_VI_OVERCLOCK, (float)rate);
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_VI_OVERCLOCK_ENABLE, rate != 1.0);
   config_set_float(CONFIG_LAYER_CURRENT_RUN, &MAIN_SYNC_GPU_OVERCLOCK,
         (float)patch_manager_gpu_clock());
}

/* ---- In a netplay session */

/* A setting the game can tell apart: only one of the first three is there. label is the option's
 * of one that is read once, as the game starts, NULL for the others. */
typedef struct shared_setting
{
   config_bool_t *is_on;
   config_int_t *number;
   config_float_t *factor;
   const char *label;
} shared_setting_t;

static const shared_setting_t s_shared_settings[] = {
   { NULL, &MAIN_CPU_CORE, NULL, "CPU Core" },
   { &MAIN_CPU_THREAD, NULL, NULL, "Dual Core Mode" },
   { &MAIN_ACCURATE_CPU_CACHE, NULL, NULL, "Accurate CPU cache" },
   { &MAIN_MMU, NULL, NULL, "Enable MMU" },
   { &MAIN_DSP_HLE, NULL, NULL, "DSP HLE" },
   { &MAIN_BLUETOOTH_PASSTHROUGH_ENABLED, NULL, NULL, "Bluetooth passthrough mode" },
   { &MAIN_EMULATE_WII_SPEAK, NULL, NULL, "Wii Speak" },
   { &MAIN_EMULATE_LOGITECH_MIC[0], NULL, NULL, "Logitech USB Microphone" },
   { &MAIN_OVERCLOCK_ENABLE, NULL, NULL, NULL },
   { NULL, NULL, &MAIN_OVERCLOCK, NULL },
   { &MAIN_VI_OVERCLOCK_ENABLE, NULL, NULL, NULL },
   { NULL, NULL, &MAIN_VI_OVERCLOCK, NULL },
   { NULL, NULL, &MAIN_SYNC_GPU_OVERCLOCK, NULL },
   { &MAIN_ENABLE_CHEATS, NULL, NULL, NULL },
   { &MAIN_FAST_DISC_SPEED, NULL, NULL, NULL },
   /* what the CPU reads of the picture */
   { &GFX_HACK_EFB_ACCESS_ENABLE, NULL, NULL, NULL },
   { &GFX_HACK_EFB_DEFER_INVALIDATION, NULL, NULL, NULL },
   { NULL, &GFX_HACK_EFB_ACCESS_TILE_SIZE, NULL, NULL },
   { &GFX_HACK_EFB_EMULATE_FORMAT_CHANGES, NULL, NULL, NULL },
   { &GFX_HACK_BBOX_ENABLE, NULL, NULL, NULL },
   { &GFX_PERF_QUERIES_ENABLE, NULL, NULL, NULL },
   { &GFX_HACK_SKIP_EFB_COPY_TO_RAM, NULL, NULL, NULL },
   { &GFX_HACK_SKIP_XFB_COPY_TO_RAM, NULL, NULL, NULL },
   { &GFX_HACK_DISABLE_COPY_TO_VRAM, NULL, NULL, NULL },
   { &GFX_HACK_DEFER_EFB_COPIES, NULL, NULL, NULL },
   { &GFX_HACK_FORCE_PROGRESSIVE, NULL, NULL, NULL },
   /* whether his CPU rounds once where the console's does */
   { &SESSION_USE_FMA, NULL, NULL, NULL },
   /* how wide a patch makes it, which is for the eye only */
   { NULL, &GFX_SUGGESTED_ASPECT_RATIO, NULL, NULL }
};

static bool is_shared(const void *setting)
{
   size_t i;
   for (i = 0; i < COUNT(s_shared_settings); i++)
      if (       (const void*)s_shared_settings[i].is_on == setting
            || (const void*)s_shared_settings[i].number == setting
            || (const void*)s_shared_settings[i].factor == setting)
         return true;
   return false;
}

/* What else the picture goes by, which is each player's own: where the game reads the picture, it
 * can read something else for one with others. label is the option's. */
typedef struct picture_setting
{
   config_bool_t *is_on;
   config_int_t *number;
   const char *label;
} picture_setting_t;

static const picture_setting_t s_picture_settings[] = {
   { NULL, &GFX_EFB_SCALE, "Internal Resolution" },
   { &GFX_WIDESCREEN_HACK, NULL, "Widescreen Hack" },
   { &GFX_ENABLE_PIXEL_LIGHTING, NULL, "Pixel Lighting" },
   { &GFX_FAST_DEPTH_CALC, NULL, "Fast Depth Calculation" },
   { &GFX_MODS_ENABLE, NULL, "Enable Mods" },
   { NULL, &GFX_ENHANCE_FORCE_TEXTURE_FILTERING, "Texture Filtering" },
   { NULL, &GFX_ENHANCE_MAX_ANISOTROPY, "Anisotropic Filtering" },
   { &GFX_HIRES_TEXTURES, NULL, "Load Custom Textures" },
   { &GFX_ENHANCE_FORCE_TRUE_COLOR, NULL, "Force True Color" },
   { &GFX_ENHANCE_DISABLE_COPY_FILTER, NULL, "Disable Copy Filter" },
   { &GFX_HACK_VERTEX_ROUNDING, NULL, "Vertex Rounding" }
};

/* What is told of them, once the game reads the picture */
static char s_picture_differs[512];

static void add_to_list(char *list, size_t size, const char *label)
{
   if (*list)
      strlcat(list, ", ", size);
   strlcat(list, label, size);
}

static void do_shared_picture(pointer_wrap_t *p)
{
   char differ[sizeof(s_picture_differs)];
   const int32_t own_backend = (int32_t)g_video_backend_kind;
   const int32_t own_aa      = (int32_t)(config_get_uint(&GFX_MSAA) * 2
         + config_get_bool(&GFX_SSAA));
   int32_t backend           = own_backend;
   int32_t aa                = own_aa;
   size_t i;

   differ[0] = '\0';
   POINTER_WRAP_DO(p, backend);
   POINTER_WRAP_DO(p, aa);
   if (backend != own_backend)
      add_to_list(differ, sizeof(differ), "Graphics Backend");
   if (aa != own_aa)
      add_to_list(differ, sizeof(differ), "Anti-Aliasing");
   for (i = 0; i < COUNT(s_picture_settings); i++)
   {
      const picture_setting_t *const setting = &s_picture_settings[i];
      const int32_t own = setting->is_on ? config_get_bool(setting->is_on)
         : config_get_int(setting->number);
      int32_t value     = own;
      POINTER_WRAP_DO(p, value);
      if (value != own)
         add_to_list(differ, sizeof(differ), setting->label);
   }
   if (!pointer_wrap_is_read(p))
      return;
   strlcpy(s_picture_differs, differ, sizeof(s_picture_differs));
   /* The software renderer has all copies in RAM, and the others a pattern in place of most */
   retro_atomic_store_release_int(&libretro_picture, !*differ ? LIBRETRO_PICTURE_SAME
         : backend != own_backend && (backend == VIDEO_BACKEND_SOFTWARE
               || own_backend == VIDEO_BACKEND_SOFTWARE)
         ? LIBRETRO_PICTURE_DIFFERS_AND_READ : LIBRETRO_PICTURE_DIFFERS);
}

static void tell_of_picture(void)
{
   char text[sizeof(s_picture_differs) + 256];
   if (retro_atomic_load_acquire_int(&libretro_picture) != LIBRETRO_PICTURE_DIFFERS_AND_READ)
      return;
   retro_atomic_store_release_int(&libretro_picture, LIBRETRO_PICTURE_SAME);
   if (!libretro_is_in_session())
      return;
   snprintf(text, sizeof(text), "Netplay: this game reads its own picture, and yours is drawn "
         "otherwise than the host's. If you do not stay in step, set these core options as he has "
         "them: %s", s_picture_differs);
   libretro_log_frontend(RETRO_LOG_WARN, text, 12000);
}

/* The JIT of one kind of CPU is that of the other */
static int32_t shared_cpu_core(int32_t core)
{
   return core == CPU_CORE_JITARM64 ? CPU_CORE_JIT64 : core;
}

static const char *shared_value_name(const shared_setting_t *shared, int32_t value)
{
   if (shared->is_on)
      return value ? "enabled" : "disabled";
   switch (value)
   {
      case CPU_CORE_INTERPRETER:
         return "the interpreter";
      case CPU_CORE_CACHED_INTERPRETER:
         return "the cached interpreter";
      default:
         return "the JIT";
   }
}

/* The Wii's MAC address, which is made up for each player */
static void do_shared_mac_address(pointer_wrap_t *p)
{
   common_mac_address_t own, mac;
   if (!core_system_is_wii())
      return;
   own = ios_mac_address();
   mac = own;
   POINTER_WRAP_DO(p, mac.bytes);
   if (pointer_wrap_is_read(p) && memcmp(mac.bytes, own.bytes, sizeof(mac.bytes)))
   {
      const common_mac_address_text_t text = common_mac_address_to_string(&mac);
      config_set_string(CONFIG_LAYER_CURRENT_RUN, &MAIN_WIRELESS_MAC, text.str);
   }
}

void libretro_settings_do_shared(pointer_wrap_t *p)
{
   char differ[512];
   size_t i;
   differ[0] = '\0';
   common_config_guard_begin();
   for (i = 0; i < COUNT(s_shared_settings); i++)
   {
      const shared_setting_t *const shared = &s_shared_settings[i];
      if (shared->factor)
      {
         const float own = config_get_float(shared->factor);
         float factor    = own;
         POINTER_WRAP_DO(p, factor);
         if (pointer_wrap_is_read(p) && factor != own)
            config_set_float(CONFIG_LAYER_CURRENT_RUN, shared->factor, factor);
      }
      else
      {
         const int32_t own = shared->is_on ? config_get_bool(shared->is_on)
            : shared->label ? shared_cpu_core(config_get_int(shared->number))
            : config_get_int(shared->number);
         int32_t value     = own;
         POINTER_WRAP_DO(p, value);
         if (!pointer_wrap_is_read(p) || value == own)
            continue;
         if (!shared->label && shared->is_on)
            config_set_bool(CONFIG_LAYER_CURRENT_RUN, shared->is_on, value != 0);
         else if (!shared->label)
            config_set_int(CONFIG_LAYER_CURRENT_RUN, shared->number, value);
         else
         {
            char one[80];
            snprintf(one, sizeof(one), "%s%s (%s)", differ[0] ? ", " : "", shared->label,
                  shared_value_name(shared, value));
            strlcat(differ, one, sizeof(differ));
         }
      }
   }
   do_shared_mac_address(p);
   do_shared_picture(p);
   common_config_guard_end();
   if (differ[0])
   {
      char text[700];
      snprintf(text, sizeof(text), "Netplay: you will not stay in step with the host. Set these "
            "core options as he has them, and start the game again: %s", differ);
      libretro_log_frontend(RETRO_LOG_WARN, text, 12000);
   }
}

/* ---- While the game runs */

static void update_wiimotes(void)
{
   const bool has_new_device =
         libretro_options_is_updated(libretro_option_wiimote_default_device);
   const bool has_new_scanning =
         libretro_options_is_updated(libretro_option_sysconf_wiimote_continuous_scanning);
   if (!has_new_device && !has_new_scanning)
      return;
   config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WIIMOTE_CONTINUOUS_SCANNING,
         libretro_options_get_cached_bool(libretro_option_sysconf_wiimote_continuous_scanning,
               false)
         || !strcmp(libretro_options_get_cached_string(libretro_option_wiimote_default_device, ""),
               "real"));
   wiimote_real_init();
   /* in a session they stay as they are, and are set up again after it */
   if (has_new_device && !libretro_is_in_session())
      libretro_input_reset_ports();
}

void libretro_settings_update(void)
{
   /* What the game can tell apart stays for a session, and changes after it */
   const bool stays = libretro_is_in_session();
   size_t i;
   for (i = 0; i < COUNT(s_bool_options); i++)
   {
      const bool_option_t *const option = &s_bool_options[i];
      if (       option->is_live && !(stays && is_shared(option->setting))
            && libretro_options_is_updated(option->key))
         config_set_bool(CONFIG_LAYER_BASE, option->setting,
               libretro_options_get_cached_bool(option->key, option->def));
   }
   for (i = 0; i < COUNT(s_int_options); i++)
   {
      const int_option_t *const option = &s_int_options[i];
      if (       option->is_live && !(stays && is_shared(option->setting))
            && libretro_options_is_updated(option->key))
         config_set_int(CONFIG_LAYER_BASE, option->setting,
               libretro_options_get_cached_int(option->key, option->def));
   }
   if (libretro_options_is_updated(libretro_option_gfx_settings_anti_aliasing))
      load_anti_aliasing();
   if (libretro_options_is_updated(libretro_option_gfx_settings_gpu_texture_decoding))
      load_texture_decoding();
   if (       !stays && !libretro_is_guest()
         && libretro_options_is_updated(libretro_option_core_cpu_clock_rate))
      set_clock(CONFIG_LAYER_CURRENT_RUN);
   if (libretro_options_is_updated(libretro_option_sysconf_gc_gba_screens))
      gba_screens_set_shown(
            libretro_options_get_cached_bool(libretro_option_sysconf_gc_gba_screens, true));
   if (libretro_options_is_updated(libretro_option_sysconf_wii_speak_muted))
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_WII_SPEAK_MUTED,
            libretro_options_get_cached_bool(libretro_option_sysconf_wii_speak_muted, false));
   update_wiimotes();
   tell_of_picture();
}
