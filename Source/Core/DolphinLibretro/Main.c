/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <libretro.h>

#include "Common/CommonPaths.h"
#include "Common/CPUDetect.h"
#include "Common/FPURoundMode.h"
#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/HttpService.h"
#include "Common/LastingFiles.h"
#include "Common/Logging/LogC.h"
#include "Common/Logging/LogManager.h"
#include "Common/MemoryUtil.h"
#include "Common/ParallelFor.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/scmrev.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Core.h"
#include "Core/HeldLog.h"
#include "Core/HW/CPU.h"
#include "Core/HW/EXI/EXI.h"
#ifdef HAS_LIBMGBA
#include "Core/HW/GBACore.h"
#endif
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/VideoInterface.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/USB/Bluetooth/BluetoothReal.h"
#include "Core/PatchEngine.h"
#include "Core/IOS/USB/UsbScan.h"
#include "Core/State.h"
#include "Core/SystemC.h"
#include "DiscIO/Enums.h"
#include "DolphinLibretro/Audio.h"
#include "DolphinLibretro/Cheats.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/Common/PatchManager.h"
#include "DolphinLibretro/Disks.h"
#include "DolphinLibretro/GBPlayerHLE.h"
#include "DolphinLibretro/GpuThread.h"
#include "DolphinLibretro/Input.h"
#include "DolphinLibretro/Log.h"
#include "DolphinLibretro/Settings.h"
#include "DolphinLibretro/VR.h"
#include "DolphinLibretro/Video.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/HeldStates.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/TextureCache.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/Widescreen.h"
#ifdef HAS_OPENGL
#include "VideoBackends/OGL/OGLGfx.h"
#endif

/* ---- make PERF_TEST=1: counters the frontend shows (RetroArch: Settings > Logging > Performance
 * Counters, then the quick menu) */

#ifdef PERF_TEST
static struct retro_perf_callback s_perf_cb;
/* The field: starting it and waiting for the emulation threads to finish it */
static struct retro_perf_counter s_perf_field = { "dolphin_main_func", 0, 0, 0, false };
/* Handing the frame over */
static struct retro_perf_counter s_perf_end_frame = { "dolphin_end_frame", 0, 0, 0, false };

static void perf_start(struct retro_perf_counter *counter)
{
   if (!counter->registered && s_perf_cb.perf_register)
      s_perf_cb.perf_register(counter);
   if (s_perf_cb.perf_start)
      s_perf_cb.perf_start(counter);
}

static void perf_stop(struct retro_perf_counter *counter)
{
   if (s_perf_cb.perf_stop)
      s_perf_cb.perf_stop(counter);
}
#define PERF_START(counter) perf_start(&(counter))
#define PERF_STOP(counter) perf_stop(&(counter))
#else
#define PERF_START(counter) ((void)0)
#define PERF_STOP(counter) ((void)0)
#endif

/* ---- What the frontend was told of the game */

static struct
{
   bool is_widescreen;
   /* The aspect ratio last reported */
   float aspect;
   /* Whether the geometry last reported was sized for VR */
   bool is_vr;
   /* The EFB scale the frame size was last reported for */
   int scale;
   /* The core's rate, and the one the frontend paces by: what it was last given with the AV
    * info */
   double core_rate;
   double frontend_rate;
   /* The first settling of the rate after boot must not reinitialize the frontend's video, only a
    * real 50<->60 switch in the game should. */
   bool is_rate_settled;
} s_told;

/* The size of a state the frontend was told, 0 before that */
static size_t s_state_size;
/* and of one whose pictures stay on the GPU */
static size_t s_held_state_size;
/* The last state had to do without some of the EFB copies */
static bool s_is_state_tight;

/* What is in front of a state of a frontend that runs ahead in this instance, but does not say when
 * it is done with one. What is outside the last of them, as the memory cards, goes back too, as the
 * changes to that are kept until it is loaded or the game goes on. */
struct unheld_header
{
   uint32_t magic;
   uint32_t number;
   const void *instance;
};
#define UNHELD_MAGIC 0x444c4855u

static uint32_t s_num_unheld_states;
static uint32_t s_unheld_state; /* the number of that one, or 0 */

/* A frame was run that is not taken back. An instance without is the second one of a frontend that
 * runs ahead on it, and the files are the other's. */
static bool s_has_run;

/* In front of a state for who joins a netplay session, which has what is outside one as well, as
 * the memory cards: the game goes on with the host's there. What it writes then is the host's too,
 * and the player's own files stay as they are until the game is closed. */
#define SHARED_MAGIC 0x32414853u
static bool s_is_guest;
static char s_own_triforce_folder[PATH_MAX_LENGTH];

static bool is_netplay_client(void)
{
   unsigned index = 0;
   return libretro_environ_cb(RETRO_ENVIRONMENT_GET_NETPLAY_CLIENT_INDEX, &index) && index;
}

/* For what there is of the host's that cannot do without files */
static void guest_folder(char *path, size_t size, const char *name)
{
   snprintf(path, size, "%sNetplay%s", common_file_user_path(D_USER_IDX), name);
}

bool libretro_is_guest(void)
{
   return s_is_guest;
}

/* What the picture's settings are goes for the game from here on, with the host and who joins */
static void take_video_settings(void)
{
   cpu_config_check_for_changes();
   video_config_take_changes();
}

/* Who plays along has the same settings, patches and cheats, which are in front as much of the
 * state goes by them. The size is for the host, who keeps his. */
static void do_shared_settings(core_system_t *system, pointer_wrap_t *p)
{
   uint8_t *const size_at = pointer_wrap_skip(p, sizeof(uint32_t));
   uint32_t size          = 0;
   if (size_at && pointer_wrap_is_read(p))
   {
      memcpy(&size, size_at, sizeof(size));
      if (p->is_outdated)
      {
         pointer_wrap_skip(p, size);
         return;
      }
   }
   if (!pointer_wrap_is_read(p))
      take_video_settings();
   libretro_settings_do_shared(p);
   patch_engine_do_shared(system, p);
   libretro_input_do_shared(p);
   if (pointer_wrap_is_read(p))
      take_video_settings();
   if (size_at && p->mode == POINTER_WRAP_WRITE)
   {
      size = (uint32_t)(*p->ptr_current - size_at - sizeof(size));
      memcpy(size_at, &size, sizeof(size));
   }
}

static void become_guest(core_system_t *system)
{
   char path[PATH_MAX_LENGTH];
   if (s_is_guest)
      return;
   s_is_guest = true;
   exi_finish_writes(core_system_exi(system));
#ifdef HAS_LIBMGBA
   gba_cores_finish_writes();
#endif
   guest_folder(path, sizeof(path), DIR_SEP "Wii");
   nand_fs_set_guest_path(path);
   guest_folder(path, sizeof(path), DIR_SEP);
   rfile_set_writable_folder(path);
   strlcpy(s_own_triforce_folder, common_file_user_path(D_TRIUSER_IDX),
         sizeof(s_own_triforce_folder));
   guest_folder(path, sizeof(path), DIR_SEP TRI_USER_DIR DIR_SEP);
   common_file_create_full_path(path);
   common_file_set_user_path(D_TRIUSER_IDX, path);
   rfile_set_read_only(true);
   libretro_log_frontend(RETRO_LOG_INFO, "Netplay: playing with the host's saves. Yours stay as "
         "they are, and nothing is saved until the game is closed.", 6000);
}

void libretro_leave_session(void)
{
   char path[PATH_MAX_LENGTH];
   if (!s_is_guest)
      return;
   s_is_guest = false;
   nand_fs_set_guest_path(NULL);
   common_file_set_user_path(D_TRIUSER_IDX, s_own_triforce_folder);
   rfile_set_writable_folder("");
   rfile_set_read_only(false);
   guest_folder(path, sizeof(path), "");
   if (common_file_is_directory(path))
      common_file_delete_dir_recursively(path);
}

static void forget_unheld_state(void)
{
   if (!s_unheld_state)
      return;
   s_unheld_state = 0;
   held_logs_forget_unheld();
}

void libretro_reset_run(void)
{
   s_state_size      = 0;
   s_held_state_size = 0;
   s_is_state_tight  = false;
   s_unheld_state    = 0;
   s_has_run         = false;
   libretro_leave_session();
   rfile_set_read_only(false);
   memset(&s_told, 0, sizeof(s_told));
   libretro_video_reset_run();
}

/* The aspect ratio the game is drawn for */
static float eye_aspect(void)
{
   return s_told.is_widescreen ? 16.0f / 9.0f : 4.0f / 3.0f;
}

/* The picture is stretched over the frame and the frontend gets the Aspect Ratio mode's ratio, so
 * the picture is not scaled twice; Stretch and VR give 4:3 or 16:9 by whether the game runs
 * widescreen. */
static float frame_aspect(void)
{
   const aspect_mode_t mode = (aspect_mode_t)libretro_options_get_cached_int(
         libretro_option_gfx_settings_aspect_ratio, ASPECT_MODE_STRETCH);
   if (mode != ASPECT_MODE_STRETCH && !libretro_vr_enabled() && presenter_active()
         && widescreen_active())
   {
      const float aspect = presenter_draw_aspect_ratio(mode, false);
      if (aspect > 0.0f)
         return aspect;
   }
   return eye_aspect();
}

static bool is_widescreen(void)
{
   if (widescreen_active())
      return widescreen_is_game_widescreen() || config_get_bool(&GFX_WIDESCREEN_HACK);
   if (core_system_is_wii())
      return config_get_bool(&SYSCONF_WIDESCREEN);
   return s_told.is_widescreen;
}

/* Before the game runs the console has no fields yet: a patch that changes how many it has a
 * second gives the rate it will run at. */
static double frame_rate(void)
{
   const double region_rate = retro_get_region() == RETRO_REGION_NTSC ? 60.0 / 1.001 : 50.0;
   const double rate = vi_target_refresh_rate(core_system_video_interface(core_system_instance()));
   if (!libretro_emuthread_launched)
   {
      const double patched = patch_manager_field_rate();
      if (patched != 1.0)
         return region_rate * patched;
   }
   return rate > 0.0 ? rate : region_rate;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   unsigned width, height, max_height;
   int scale;

   if (gbp_hle_active())
   {
      gbp_hle_get_av_info(info);
      return;
   }

   scale  = libretro_video_efb_scale();
   width  = (unsigned)libretro_video_base_width();
   height = (unsigned)libretro_video_base_height();
   /* a fixed maximum, at least any height at runtime, so the base can grow with the geometry
    * alone */
   max_height = height > 576 ? height : 576;

   s_told.scale         = scale;
   s_told.is_widescreen = is_widescreen();
   s_told.aspect        = frame_aspect();
   s_told.is_vr         = libretro_vr_enabled();

   info->geometry.base_width   = width * (unsigned)scale;
   info->geometry.base_height  = height * (unsigned)scale;
   info->geometry.max_width    = width * (unsigned)scale;
   info->geometry.max_height   = max_height * (unsigned)scale;
   /* in VR the frame holds both eyes side by side */
   info->geometry.aspect_ratio = s_told.is_vr ? s_told.aspect * 2.0f : s_told.aspect;

   info->timing.fps         = frame_rate();
   info->timing.sample_rate = libretro_audio_sample_rate();
   if (!libretro_emuthread_launched)
      s_told.frontend_rate = info->timing.fps;
}

/* RETRO_ENVIRONMENT_SET_GEOMETRY, or _SET_SYSTEM_AV_INFO, which alone carries the rate and the
 * largest size, and has the frontend make its video anew */
static void tell_av_info(unsigned command)
{
   struct retro_system_av_info info;
   uint32_t width, height;
   retro_get_system_av_info(&info);
   /* before the frontend is told: it may start the context anew at once */
   libretro_video_output_size(&width, &height);
   libretro_environ_cb(command, &info);
}

/* ---- The core, without a game */

void retro_set_environment(retro_environment_t cb)
{
   static const struct retro_subsystem_memory_info gba_memory[] = {
      { "srm", RETRO_MEMORY_SAVE_RAM }
   };
   static const struct retro_subsystem_rom_info roms[] = {
      { "GBA ROM", "gba|gbc|gb|zip|7z", true, true, false, gba_memory, 1 },
      { "GameCube Disc", "rvz|gcm|iso|ciso|wbfs|gcz|tgc|m3u", true, false, true, NULL, 0 }
   };
   static const struct retro_subsystem_info subsystems[] = {
      { "Game Boy Player", "GBP", roms, 2, LIBRETRO_GBPLAYER_SUBSYSTEM },
      { NULL, NULL, NULL, 0, 0 }
   };

   libretro_environ_cb = cb;
   gbp_hle_set_environment(cb);
#ifdef IPHONEOS
   common_memory_set_environment(cb);
#endif
#ifdef PERF_TEST
   cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &s_perf_cb);
#endif
   cb(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO, (void*)subsystems);
   /* before any game loads, so a frontend can list the options without one */
   libretro_options_set_variables();
}

/* The video thread, before it runs what the CPU thread asked: what was drawn goes first */
static void flush_before_requests(void)
{
   vertex_manager_flush();
}

/* The CPU thread, after it asked something of the video thread */
static void wake_for_request(void)
{
   fifo_wake_for_request(core_system_fifo(core_system_instance()));
}

/* What a state starts with whose pictures stay on the GPU (HeldStates.h), before what any other
 * has */
struct held_header
{
   uint32_t magic;
   uint32_t index;
};
#define HELD_MAGIC 0x444c4548u
#define HELD_HEADER_SIZE 16

/* Any thread */
static void RETRO_CALLCONV release_state(const void *data, size_t size)
{
   struct held_header header;
   if (!data || size < HELD_HEADER_SIZE || gbp_hle_active())
      return;
   memcpy(&header, data, sizeof(header));
   if (header.magic == HELD_MAGIC)
      held_state_release(header.index);
}

void retro_init(void)
{
   uint64_t quirks                = RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE;
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
   struct retro_savestate_lifetime lifetime;

   common_cpu_detect();
   /* the frontend thread's SIMD state is the default the GPU decodes with */
   common_fpu_init();
   core_system_create();
   async_requests_init();
   async_requests_set_hooks(flush_before_requests, wake_for_request);

   libretro_environ_cb(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &quirks);
   /* what every frontend that has it takes: 16 states at a time, which is HELD_STATES */
   lifetime.version    = 1;
   lifetime.release    = release_state;
   lifetime.max_states = 0;
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME, &lifetime);
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format);
   libretro_environ_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION,
         &libretro_msg_interface_version);

   http_service_init();
   libretro_disks_init();
}

void retro_deinit(void)
{
   libretro_emuthread_launched = false;
   libretro_disks_deinit();
   parallel_for_deinit();
   http_service_deinit();
   libretro_options_free_patch_options();
   async_requests_free();
   core_system_destroy();
   /* after a load that failed */
   lasting_files_stop();
#ifdef __SWITCH__
   common_executable_memory_release();
#endif
#ifdef PERF_TEST
   if (s_perf_cb.perf_log)
      s_perf_cb.perf_log();
#endif
}

/* A semantic version from the revision's description ("2512-226" is "2512.0.226"), with the short
 * hash as build metadata ("+13192dec3d") */
static const char *library_version(void)
{
   static char version[128];
   const char *const desc = SCM_DESC_STR;
   const char *const dash = strchr(desc, '-');
   if (version[0])
      return version;
   if (dash)
      snprintf(version, sizeof(version), "%.*s.0.%.*s+%.10s", (int)(dash - desc), desc,
            (int)strcspn(dash + 1, "-"), dash + 1, SCM_REV_STR);
   else
      snprintf(version, sizeof(version), "%s.0.0+%.10s", desc, SCM_REV_STR);
   return version;
}

void retro_get_system_info(struct retro_system_info *info)
{
   info->library_name     = "ParaLLEl GX1";
   info->library_version  = library_version();
   info->valid_extensions = "elf|dol|gcm|iso|tgc|wbfs|ciso|gcz|wad|wia|rvz|m3u|gba|gbc|gb";
   info->need_fullpath    = true;
   info->block_extract    = true;
}

unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

unsigned retro_get_region(void)
{
   if (gbp_hle_active() || disc_region_is_ntsc(g_core_config.region)
         || (core_system_is_wii() && config_get_bool(&SYSCONF_PAL60)) || core_system_is_triforce())
      return RETRO_REGION_NTSC;
   return RETRO_REGION_PAL;
}

void retro_reset(void)
{
   if (gbp_hle_active())
      gbp_hle_reset();
   else
      pi_reset_button_tap(core_system_processor_interface(core_system_instance()));
}

/* ---- The field in flight */

void libretro_finish_field(void)
{
   core_system_t *const system = core_system_instance();

   /* without the video backend, after the context is gone, there is no GPU to run */
   if (!core_system_is_dual_core(system) || !core_is_running(system) || !g_vertex_manager.created)
      return;
   if (libretro_gpu_thread_running())
   {
      /* the GPU thread finishes the field; parked then, until libretro_resume_after_field, so this
       * thread has the video state */
      while (core_is_field_in_flight() && core_get_state(system) == CORE_STATE_RUNNING)
         libretro_gpu_thread_wait_field(LIBRETRO_FIELD_WEDGE_US, NULL);
      libretro_gpu_thread_park();
   }
   else
   {
      /* stepping is what the end of a field leaves; a field's end already asked for stops the loop
       * at once, so it is run until the CPU thread has really stopped */
      while (core_is_field_in_flight() && core_get_state(system) == CORE_STATE_RUNNING)
         fifo_run_gpu_loop(core_system_fifo(system), 0);
   }
   /* The CPU thread's part of a field ends before the GPU's. Where no run waited for that, the rest
    * is done here: what was asked last, the field's picture say, is in no state and is not to come
    * after one that is loaded, and what is drawn last would come after its picture. */
   libretro_video_lock();
   fifo_finish_field(core_system_fifo(system));
   libretro_video_unlock();
}

void libretro_resume_after_field(void)
{
   libretro_gpu_thread_unpark();
}

/* ---- retro_run */

/* The console's memories, for the frontend's achievements and cheats */
static void tell_memory_map(core_system_t *system)
{
   memory_manager_t *const memory = core_system_memory(system);
   struct retro_memory_descriptor banks[2];
   struct retro_memory_map map;

   memset(banks, 0, sizeof(banks));
   banks[0].flags     = RETRO_MEMDESC_BIGENDIAN | RETRO_MEMORY_SYSTEM_RAM;
   banks[0].ptr       = memory->ram;
   banks[0].start     = 0x80000000;
   banks[0].len       = memory->ram_size_real;
   banks[0].addrspace = "MEM1";
   banks[1].flags     = RETRO_MEMDESC_BIGENDIAN | RETRO_MEMORY_SYSTEM_RAM;
   banks[1].ptr       = memory->exram;
   banks[1].start     = 0x90000000;
   banks[1].len       = memory->exram_size_real;
   banks[1].addrspace = "MEM2";

   map.descriptors     = banks;
   map.num_descriptors = core_system_is_wii() ? 2 : 1;
   libretro_environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
}

static bool refuse_to_run(const char *why)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "%s", why);
   libretro_log_frontend(RETRO_LOG_ERROR, why, 5000);
   libretro_environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   return false;
}

/* The first run with a context: the console starts. False where it cannot, the log saying why. */
static bool launch(core_system_t *system)
{
   /* Booting would draw through the video backend at once */
   if (!g_vertex_manager.created)
      return refuse_to_run("The video driver failed to initialize; see the log.");
   core_start(system);
   if (core_system_is_dual_core(system))
   {
      /* Until the CPU thread has reached its run loop, this thread runs the GPU: what the CPU
       * thread does first may wait on it, as the FIFO player clearing the EFB does. The CPU thread
       * interrupts the loop as it gets there. */
      libretro_video_lock();
      while (!cpu_run_state_reached(core_system_cpu(system))
            && core_get_state(system) != CORE_STATE_UNINITIALIZED)
         fifo_run_gpu_loop(core_system_fifo(system), LIBRETRO_FIELD_WEDGE_US);
      libretro_video_unlock();
   }
   /* The DSP or the disc did not come up: the emulation thread has shut the hardware down again, so
    * there is no CPU to run. */
   if (core_get_state(system) == CORE_STATE_UNINITIALIZED)
      return refuse_to_run("The boot failed; see the log.");

   libretro_emuthread_launched = true;
   s_told.core_rate            = vi_target_refresh_rate(core_system_video_interface(system));
   s_told.is_rate_settled      = false;
   tell_memory_map(system);
   return true;
}

/* The frontend's temporal upscaler: while it asks, frames are drawn at the size it wants, jittered,
 * with motion vectors and without MSAA of their own. The frame size follows
 * (libretro_video_efb_scale), so the pictures go to the frontend as drawn. */
static void update_upscaler(void)
{
   const unsigned height = (unsigned)libretro_video_base_height();
   const bool can_upscale = g_video_backend_kind == VIDEO_BACKEND_VULKAN
         || g_video_backend_kind == VIDEO_BACKEND_D3D12
         || g_video_backend_kind == VIDEO_BACKEND_METAL;
   int scale = 0;
   upscaler_poll(can_upscale && !libretro_vr_enabled(), EFB_WIDTH, height);
   if (upscaler_requested())
      scale = upscaler_efb_scale(EFB_WIDTH, height);
   libretro_video_set_upscaler_scale(scale);
}

/* The size the frames are made at: the option's, the upscaler's, and VR's two eyes */
static void update_frame_size(void)
{
   bool is_resized = false;
   if (libretro_options_is_updated(libretro_option_gfx_settings_vr_mode))
   {
      const bool is_vr = libretro_vr_enabled();
      if (is_vr || s_told.is_vr)
         libretro_vr_apply_config();
      is_resized = is_vr != s_told.is_vr;
   }
   update_upscaler();
   if (libretro_options_is_updated(libretro_option_gfx_settings_efb_scale))
   {
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_EFB_SCALE,
            libretro_options_get_cached_int(libretro_option_gfx_settings_efb_scale, 1));
      is_resized = true;
   }
   if (libretro_video_efb_scale() != s_told.scale || is_resized)
   {
      const enum retro_hw_context_type type = libretro_hw_render.context_type;
      tell_av_info(type == RETRO_HW_CONTEXT_D3D11 || type == RETRO_HW_CONTEXT_D3D12
                  ? RETRO_ENVIRONMENT_SET_GEOMETRY
                  : RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO);
   }
}

/* The rate changed, as when the user chose 60 Hz in a PAL game */
static void update_rate(core_system_t *system)
{
   const double rate = vi_target_refresh_rate(core_system_video_interface(system));
   /* A rate other than the one the frontend paces by, a 50<->60 switch or a savestate of another
    * rate, needs the whole AV info: only that carries the rate, which switchres uses too; then the
    * geometry rebuilds the surface its reinit drops. The first settling after boot keeps the
    * initial mode, so it is the geometry alone. */
   const bool is_new_mode = s_told.is_rate_settled && fabs(rate - s_told.frontend_rate) > 1.0;
   if (fabs(s_told.core_rate - rate) < 1e-6)
      return;
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Target refresh rate changed: %.4f Hz -> %.4f Hz", s_told.core_rate, rate);
   s_told.core_rate       = rate;
   s_told.is_rate_settled = true;
   if (is_new_mode)
   {
      s_told.frontend_rate = rate;
      tell_av_info(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO);
   }
   tell_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
}

static void update_geometry(core_system_t *system)
{
   update_frame_size();
   /* the geometry alone for the crop: a reinit would drop KMS to 240p */
   if (libretro_options_is_updated(libretro_option_gfx_settings_crop_overscan)
         || s_told.is_widescreen != is_widescreen()
         || fabs(frame_aspect() - s_told.aspect) > 0.001)
      tell_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
   update_rate(system);
   if (libretro_options_is_updated(libretro_option_gfx_settings_aspect_ratio))
   {
      /* VR sets the aspect ratio together with its stereoscopy settings */
      if (libretro_vr_enabled())
         libretro_vr_apply_config();
      else
         config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_ASPECT_RATIO, ASPECT_MODE_STRETCH);
      tell_av_info(RETRO_ENVIRONMENT_SET_GEOMETRY);
   }
}

/* What does not wait for the game to run */
static void update_before_launch(void)
{
   libretro_options_check_for_updated_variables();
   if (libretro_options_is_updated(libretro_option_main_interface_log_level))
   {
#ifdef _DEBUG
      common_log_set_config_level(COMMON_LOG_LDEBUG);
#else
      common_log_set_config_level(libretro_options_get_cached_int(
            libretro_option_main_interface_log_level, COMMON_LOG_LINFO));
#endif
   }
   if (libretro_options_is_updated(libretro_option_gfx_settings_widescreen_hack))
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &GFX_WIDESCREEN_HACK,
            libretro_options_get_cached_bool(libretro_option_gfx_settings_widescreen_hack, false));
   /* Cropped to 4:3 where the geometry told is 480 lines (NTSC / PAL60), tracked per frame */
   if (config_get_bool(&GFX_CROP_TO_ASPECT_RATIO) != (libretro_video_base_height() == 480))
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &GFX_CROP_TO_ASPECT_RATIO,
            libretro_video_base_height() == 480);
}

/* What the frontend does with a frame */
struct frame_use
{
   bool is_shown;
   bool is_heard;      /* and the rest of what it does outside the console */
   bool is_taken_back; /* a state from before it is loaded after */
   bool is_kept;       /* none is */
};

/* One field of the console. The field is waited for as long as it takes: the frontend owns the
 * pace, and nothing here decides it by the clock. Only a wedged thread, nothing for
 * LIBRETRO_FIELD_WEDGE_US, leaves this run a repeat and the field to a later one. A picture nobody
 * sees is drawn as far as the game may use it, and not presented. */
static void run_field(core_system_t *system, const struct frame_use *use)
{
   fifo_manager_t *const fifo = core_system_fifo(system);
   const bool is_dual_core    = core_system_is_dual_core(system);

   if (is_dual_core)
   {
      libretro_gpu_thread_ensure();
      if (libretro_gpu_thread_running())
      {
         /* the GPU thread runs the field, and libretro_video_end_frame hands it over */
         presenter_take_frames(use->is_shown);
         fifo_arm_gpu_loop(fifo);
         core_run_field(system);
         libretro_gpu_thread_wait_field(LIBRETRO_FIELD_WEDGE_US,
               use->is_heard ? libretro_audio_push_fields_early : NULL);
         return;
      }
   }

   libretro_video_lock();
   presenter_take_frames(use->is_shown);
   if (is_dual_core)
   {
      fifo_arm_gpu_loop(fifo);
      core_run_field(system);
      while (fifo_run_gpu_loop(fifo, LIBRETRO_FIELD_WEDGE_US) == FIFO_GPU_LOOP_INTERRUPTED)
         ;
   }
   else
      cpu_run_single_frame(core_system_cpu(system));
   presenter_take_frames(false);
   libretro_video_unlock();
}

/* Only a frame that is kept, the first time it is run, does something for the frontend besides its
 * picture, and has the frontend's settings: one that is taken back does it all again, and one that
 * is run again did it. */
static struct frame_use get_frame_use(void)
{
   enum retro_execution_phase phase = RETRO_EXECUTION_PHASE_RETAINED;
   int enabled                      = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
   const bool is_told = libretro_environ_cb(RETRO_ENVIRONMENT_GET_EXECUTION_PHASE, &phase);
   struct frame_use use;
   if (!is_told)
      phase = RETRO_EXECUTION_PHASE_RETAINED;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &enabled))
      enabled = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;
   use.is_shown      = (enabled & RETRO_AV_ENABLE_VIDEO) != 0;
   use.is_heard      = phase == RETRO_EXECUTION_PHASE_RETAINED;
   use.is_taken_back = phase == RETRO_EXECUTION_PHASE_SPECULATIVE;
   use.is_kept       = is_told && !use.is_taken_back;
   return use;
}

void retro_run(void)
{
   core_system_t *const system = core_system_instance();
   const struct frame_use use  = get_frame_use();
   bool is_shutdown_kept       = false;
   double hz;

   if (gbp_hle_active())
   {
      if (use.is_heard)
         frame_clock_advance(16743); /* 280896 cycles at 16.78 MHz */
      gbp_hle_run(!use.is_heard);
      return;
   }

   if (use.is_heard)
   {
      /* One of these is one frame of the core's timebase, as long as the frontend was told */
      hz = s_told.core_rate > 1.0 ? s_told.core_rate : 60.0;
      frame_clock_advance((unsigned)(1e6 / hz + 0.5));
      upscaler_frame_shown(hz);
      if (libretro_take_shutdown_request())
         libretro_environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      libretro_input_init_sensors();
      update_before_launch();
   }
   libretro_input_update();

   if (!libretro_emuthread_launched
         && (core_get_state(system) != CORE_STATE_STARTING || !launch(system)))
      return;

   /* No video backend came up on the context there is: the game goes on from here once the frontend
    * gives one that it does on */
   if (!g_vertex_manager.created)
   {
      libretro_video_repeat_frame();
      return;
   }

#ifdef HAS_OPENGL
   if (g_gfx && g_video_backend_kind == VIDEO_BACKEND_OGL)
      ogl_set_system_framebuffer((GLuint)libretro_hw_render.get_current_framebuffer());
#endif

   if (use.is_heard)
   {
      update_geometry(system);
      libretro_input_apply_options();
      libretro_settings_update();
      if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
         libretro_input_poll_sync_button();
   }
   libretro_vr_update(eye_aspect());
   if (use.is_taken_back)
   {
      is_shutdown_kept = libretro_take_shutdown_request();
      libretro_input_keep_rumble();
   }

   if (use.is_kept)
      forget_unheld_state();
   if (!s_has_run)
   {
      s_has_run = !use.is_taken_back;
      rfile_set_read_only(use.is_taken_back || s_is_guest);
   }
   retro_atomic_store_release_int(&libretro_field_is_taken_back, use.is_taken_back);
   PERF_START(s_perf_field);
   run_field(system, &use);
   PERF_STOP(s_perf_field);
   libretro_vr_finish_field();

   /* The field's audio before its picture: handing the picture over can take the frontend a while,
    * and the sound is already late by then. */
   if (use.is_heard)
      libretro_audio_push_fields_early();
   else
      libretro_audio_drop_fields();

   PERF_START(s_perf_end_frame);
   libretro_video_end_frame();
   PERF_STOP(s_perf_end_frame);

   if (!use.is_heard)
   {
      if (use.is_taken_back)
      {
         /* what it asked for goes with it, not what was asked for before */
         libretro_take_shutdown_request();
         if (is_shutdown_kept)
            libretro_request_shutdown();
         libretro_input_restore_rumble();
      }
      return;
   }

   if (libretro_has_microphone_support)
   {
      /* as the field was run, which can have changed the rate */
      hz = vi_target_refresh_rate(core_system_video_interface(system));
      libretro_input_poll_microphones(hz > 1.0 ? hz : 60.0);
   }

   /* What the frame produced for the frontend, handed over from its own thread: the rumble asked
    * for and the field's audio */
   libretro_input_flush_devices();
   libretro_audio_push_fields();
}

/* ---- Savestates */

static int savestate_context(void)
{
   int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context))
      return RETRO_SAVESTATE_CONTEXT_NORMAL;
   return context;
}

#define SOUND_MAGIC 0x444e4f53u
#define QUERY_MAGIC 0x59524551u

/* Behind the rest, for states of this very core that are gone back to in play: the sound and the
 * GPU's counters. Others have the same as ever, and both go on from where the game is. */
static void do_state_in_play(core_system_t *system, pointer_wrap_t *p, int context)
{
   uint32_t magic = SOUND_MAGIC;
   if (context == RETRO_SAVESTATE_CONTEXT_NORMAL
         || context == RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY)
   {
      if (pointer_wrap_is_read(p))
         core_restart_field_audio(system);
      return;
   }
   POINTER_WRAP_DO(p, magic);
   if (magic == SOUND_MAGIC)
      core_field_audio_do_state(p);
   else
      core_restart_field_audio(system);
   magic = QUERY_MAGIC;
   POINTER_WRAP_DO(p, magic);
   if (magic == QUERY_MAGIC)
      video_do_query_state(p);
}

/* What rumbled before a state was loaded does not go on. A Wii Remote is told by the game's next
 * report. Where a frame is taken back the rumble is too, around it. */
static void resume_rumble(core_system_t *system)
{
   unsigned port;
   for (port = 0; port < LIBRETRO_INPUT_PORTS; port++)
      libretro_input_stop_rumble(port);
   si_resume_motors(core_system_serial_interface(system));
}

/* The whole state goes through data in mode, on this thread, which is the CPU thread meanwhile and
 * the video thread too: it is written and read in place. False when it did not fit, or something in
 * it refused. With is_held its pictures stay on the GPU: *held is what has them, for one that is
 * written taken here. */
static bool do_state(uint8_t **data, size_t size, enum pointer_wrap_mode mode, bool is_held,
      uint32_t *held)
{
   const int context           = savestate_context();
   core_system_t *const system = core_system_instance();
   const bool is_dual_core     = core_system_is_dual_core(system);
   const bool was_cpu          = core_is_cpu_thread();
   bool is_rewound             = is_held
         || context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
   bool is_shared              = context == RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
   uint32_t shared_magic       = SHARED_MAGIC;
   struct unheld_header unheld;
   pointer_wrap_t p;

   /* what is on the GPU is part of it */
   if (!core_is_running(system) || !g_vertex_manager.created)
      return false;
   if (!is_held && mode == POINTER_WRAP_READ)
   {
      is_rewound = size >= sizeof(unheld);
      if (is_rewound)
         memcpy(&unheld, *data, sizeof(unheld));
      is_rewound = is_rewound && unheld.magic == UNHELD_MAGIC;
      if (is_rewound && unheld.instance != &s_unheld_state)
         return false; /* another instance's */
      /* one from before, or of a file, is not for all it is loaded in netplay */
      is_shared = size >= sizeof(shared_magic) && !memcmp(*data, &shared_magic,
            sizeof(shared_magic));
   }

   libretro_finish_field();
   if (is_dual_core)
      async_requests_set_passthrough(true);
   if (!was_cpu)
      core_declare_cpu_thread(true);

   libretro_video_lock();
   if (mode != POINTER_WRAP_MEASURE)
      usb_scan_hold(core_system_usb_scan(system));
   /* Both sides of a netplay session run the same from its state on */
   if (is_shared)
      fifo_make_deterministic(core_system_fifo(system));
   if (is_shared && mode == POINTER_WRAP_READ && is_netplay_client())
      become_guest(system);
   pointer_wrap_init(&p, data, size, mode);
   if (is_shared)
   {
      p.is_shared   = true;
      p.is_outdated = mode == POINTER_WRAP_READ && !s_is_guest;
      POINTER_WRAP_DO(&p, shared_magic);
      do_shared_settings(system, &p);
   }
   p.is_held    = is_held;
   p.is_rewound = is_rewound;
   /* as do_state_in_play has it: what is kept of a file's has none of it */
   p.is_in_play = is_shared || (context != RETRO_SAVESTATE_CONTEXT_NORMAL
         && context != RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY);
   if (is_rewound && !is_held)
   {
      if (mode != POINTER_WRAP_READ)
      {
         memset(&unheld, 0, sizeof(unheld));
         unheld.magic    = UNHELD_MAGIC;
         unheld.number   = s_num_unheld_states + 1;
         unheld.instance = &s_unheld_state;
      }
      else
      {
         p.is_outdated  = unheld.number != s_unheld_state;
         s_unheld_state = 0;
      }
      POINTER_WRAP_DO(&p, unheld);
   }
   if (is_held && mode == POINTER_WRAP_WRITE)
      *held = held_state_take();
   /* to measure, any will do */
   held_state_select(!is_held ? HELD_STATE_NONE : mode == POINTER_WRAP_MEASURE ? 0 : *held);
   if (is_shared && mode != POINTER_WRAP_READ && core_system_ios(system))
      ios_network_cut_off(core_system_ios(system));
   if (is_held && !held_state_current())
      p.mode = POINTER_WRAP_VERIFY; /* there is none */
   else
      core_do_state(system, &p);
   if (p.mode == mode)
      exi_do_registers(core_system_exi(system), &p, is_rewound);
   if (p.mode == mode && core_system_ios(system))
   {
      usb_scan_do_registers(core_system_usb_scan(system), &p, core_system_ios(system), is_rewound);
      if (p.mode == mode)
         bluetooth_real_do_registers(core_system_ios(system), &p, is_rewound);
      if (p.mode == mode)
         ios_network_do_state(core_system_ios(system), &p, is_rewound);
   }
   if (p.mode == mode)
      exi_do_network(core_system_exi(system), &p, is_rewound);
   if (p.mode == mode)
      si_do_links(core_system_serial_interface(system), &p, is_rewound);
   if (p.mode == mode && p.is_in_play)
   {
      st_do_rtc(core_system_timers(system), &p);
      libretro_input_do_state(&p);
   }
   if (p.mode == mode)
      do_state_in_play(system, &p, context);
   if (p.mode == POINTER_WRAP_READ && context == RETRO_SAVESTATE_CONTEXT_NORMAL)
      resume_rumble(system);
   if (mode == POINTER_WRAP_WRITE && is_rewound && !is_held)
   {
      s_unheld_state = ++s_num_unheld_states;
      if (p.mode != mode)
         forget_unheld_state();
   }
   held_state_select(HELD_STATE_NONE);
   usb_scan_release(core_system_usb_scan(system), mode == POINTER_WRAP_READ && p.mode != mode);
   if (mode == POINTER_WRAP_READ)
   {
      if (p.mode == mode)
         texture_cache_load_binds();
      /* run-ahead and netplay load what they ran before, a frame at a time: what is shown goes
       * on */
      if (context == RETRO_SAVESTATE_CONTEXT_NORMAL)
         upscaler_reset();
      else
         upscaler_rewound();
   }
   libretro_video_unlock();

   if (!was_cpu)
      core_declare_cpu_thread(false);
   if (is_dual_core)
      async_requests_set_passthrough(false);
   libretro_resume_after_field();
   return p.mode == mode;
}

/* What a state has room for besides the EFB copies: events and disc reads that wait, and a GBA that
 * is plugged in */
#define STATE_RESERVE 0x400000u
#define STATE_SIZE_STEP 0x100000u

/* 0 where there is no game */
static size_t measure_state(bool is_held)
{
   uint8_t *end = NULL; /* counted up from 0 */
   do_state(&end, 0, POINTER_WRAP_MEASURE, is_held, NULL);
   return (size_t)(uintptr_t)end;
}

/* A frontend that saves many states has the memory for them from the first time on, so the size has
 * to stay as it is while the state grows with the game. */
size_t retro_serialize_size(void)
{
   size_t size;
   if (gbp_hle_active())
      return gbp_hle_serialize_size();
   if (savestate_context() == RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED)
   {
      size = measure_state(true);
      if (size && size + HELD_HEADER_SIZE > s_held_state_size)
         s_held_state_size = size + HELD_HEADER_SIZE + STATE_RESERVE;
      return size ? s_held_state_size : 0;
   }
   size = measure_state(false);
   if (!size)
      return 0;
   if (size > s_state_size)
   {
      const size_t copies = texture_cache_state_bytes();
      const size_t room   = texture_cache_state_room();
      size               += STATE_RESERVE + (copies < room ? room - copies : 0);
      /* and the same for two that run the same game, not to the byte at the same point */
      s_state_size        = (size + STATE_SIZE_STEP - 1) / STATE_SIZE_STEP * STATE_SIZE_STEP;
   }
   return s_state_size;
}

/* Has the next state leave out as many EFB copies as it takes to fit; false where it would not */
static bool shrink_state(size_t size)
{
   const size_t needed = measure_state(false);
   const size_t copies = texture_cache_state_bytes();
   s_is_state_tight    = needed > size;
   if (!needed || needed > size + copies)
      return false;
   if (s_is_state_tight)
      texture_cache_limit_state(true, copies - (needed - size));
   return true;
}

/* Whether what is behind the state in its memory matters: running ahead, it only goes back here */
static bool is_state_whole(int context)
{
   return context != RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
      && context != RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY;
}

static bool save_held_state(uint8_t *data, size_t size)
{
   uint8_t *at = data + HELD_HEADER_SIZE;
   struct held_header header;
   header.magic = HELD_MAGIC;
   header.index = HELD_STATE_NONE;
   if (size < HELD_HEADER_SIZE)
      return false;
   if (!do_state(&at, size - HELD_HEADER_SIZE, POINTER_WRAP_WRITE, true, &header.index))
   {
      held_state_release(header.index);
      return false;
   }
   memcpy(data, &header, sizeof(header));
   return true;
}

/* One that is not there any more is refused before anything of it is loaded */
static bool load_held_state(const uint8_t *data, size_t size)
{
   uint8_t *at = (uint8_t*)data + HELD_HEADER_SIZE;
   struct held_header header;
   if (size < HELD_HEADER_SIZE)
      return false;
   memcpy(&header, data, sizeof(header));
   return header.magic == HELD_MAGIC && held_state_is_there(header.index)
      && do_state(&at, size - HELD_HEADER_SIZE, POINTER_WRAP_READ, true, &header.index);
}

bool retro_serialize(void *data, size_t size)
{
   uint8_t *at = (uint8_t*)data;
   bool is_saved;
   int context;

   if (gbp_hle_active())
      return gbp_hle_serialize(data, size) != 0;
   context = savestate_context();
   if (context == RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED)
      return save_held_state((uint8_t*)data, size);

   /* measured before only where the last one did not fit, as the next will not either */
   is_saved = (!s_is_state_tight || shrink_state(size))
      && do_state(&at, size, POINTER_WRAP_WRITE, false, NULL);
   texture_cache_limit_state(false, 0);
   if (!is_saved && !s_is_state_tight && shrink_state(size))
   {
      at       = (uint8_t*)data;
      is_saved = do_state(&at, size, POINTER_WRAP_WRITE, false, NULL);
      texture_cache_limit_state(false, 0);
   }

   /* The same state is the same memory, as netplay compares it and rewinding keeps what differs */
   if (is_saved && is_state_whole(context))
      memset(at, 0, size - (size_t)(at - (uint8_t*)data));
   return is_saved;
}

bool retro_unserialize(const void *data, size_t size)
{
   uint8_t *at = (uint8_t*)data;
   if (gbp_hle_active())
      return gbp_hle_unserialize(data, size) != 0;
   if (savestate_context() == RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED)
      return load_held_state((const uint8_t*)data, size);
   if (!s_has_run && savestate_context() == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY)
      rfile_set_read_only(true);
   return do_state(&at, size, POINTER_WRAP_READ, false, NULL);
}

/* ---- Memory */

size_t retro_get_memory_size(unsigned id)
{
   if (gbp_hle_active())
      return gbp_hle_memory_size(id);
   if (id != RETRO_MEMORY_SYSTEM_RAM)
      return 0;
   return core_system_memory(core_system_instance())->ram_size_real;
}

void *retro_get_memory_data(unsigned id)
{
   if (gbp_hle_active())
      return gbp_hle_memory_data(id);
   if (id != RETRO_MEMORY_SYSTEM_RAM)
      return NULL;
   return core_system_memory(core_system_instance())->ram;
}

/* ---- Cheats */

static bool are_cheats_imported(void)
{
   return libretro_options_get_bool(libretro_option_retroarch_core_cheats_import, true);
}

/* Who plays together has the same, those of the state he joined with */
static bool do_cheats_stay(void)
{
   unsigned index;
   return s_is_guest
      || libretro_environ_cb(RETRO_ENVIRONMENT_GET_NETPLAY_CLIENT_INDEX, &index);
}

void retro_cheat_reset(void)
{
   if (gbp_hle_active())
   {
      gbp_hle_cheat_reset();
      return;
   }
   if (!config_get_bool(&MAIN_ENABLE_CHEATS) || !are_cheats_imported() || do_cheats_stay())
      return;
   libretro_finish_field();
   libretro_cheats_reset();
   libretro_resume_after_field();
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   if (gbp_hle_active())
   {
      gbp_hle_cheat_set(index, enabled, code);
      return;
   }
   if (!config_get_bool(&MAIN_ENABLE_CHEATS))
   {
      core_display_message("You cannot apply any cheats until you have enabled the following "
                           "option:\nCore > Internal Cheats - set this to ON");
      return;
   }
   if (!are_cheats_imported())
   {
      core_display_message("You cannot apply any cheats until you enabled the following option:\n"
                           "Core > Automatically Import Cheats into RetroArch - set this to ON");
      return;
   }
   if (do_cheats_stay())
   {
      core_display_message("Cheats stay as they are in a netplay session");
      return;
   }
   libretro_finish_field();
   /* by code, as the index is unreliable */
   libretro_cheats_set(code, enabled);
   libretro_resume_after_field();
}
