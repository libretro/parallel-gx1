/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The emulated USB devices (Core/IOS/USB/Emulated) on their own, sent transfers as titles do: that
 * they go on from a savestate as they did after it was made, in the same session and in another,
 * and that running ahead loses nothing of what the microphones record.
 *
 *    usbdev [seed]    exits 1 with a FAIL line for each that does not hold */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/CallGate.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Emulated/InfinityBase.h"
#include "Core/IOS/USB/Emulated/Skylanders/SkylanderPortal.h"
#include "Core/IOS/USB/Emulated/UsbMicrophone.h"
#include "Core/IOS/USB/UsbScan.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define RAM_SIZE 0x10000u
#define AT_DATA 0x1000u
#define AT_SIZES 0x2000u
#define AT_WAITING 0x8000u /* where reads that wait for a reply have it, 32 bytes each */
#define STATE_SIZE 0x8000u
#define FIELD_RATE 60.0

static uint8_t s_ram[RAM_SIZE];
static struct memory_manager s_memory;
static ios_kernel_t s_kernel;
static usb_scan_t s_scan;
static sky_portal_t s_portal;
static infinity_base_t s_base;

static uint32_t s_seed;
static uint32_t s_hash; /* of the replies, and of what is in the memory then */
static uint32_t s_sound_hash;
static uint32_t s_num_heard; /* samples */
static uint32_t s_next_read;
static int s_num_waiting;  /* reads that do, less the replies that do */
static bool s_keeps_rates; /* of the microphones, whose samples go with another one */
static int s_failures;

static void note(uint32_t v)
{
   s_hash  = (s_hash ^ v) * 0x01000193u;
   s_hash ^= s_hash >> 15;
}

static uint32_t any(void)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return s_seed >> 3;
}

/* ---- The core around them */

retro_atomic_64_t common_config_version = { 1 };
config_bool_t MAIN_EMULATE_SKYLANDER_PORTAL;
config_bool_t MAIN_EMULATE_INFINITY_BASE;
config_bool_t MAIN_EMULATE_WII_SPEAK;
config_bool_t MAIN_EMULATE_LOGITECH_MIC[EMULATED_LOGITECH_MIC_COUNT];
config_bool_t MAIN_WII_SPEAK_MUTED;
config_int_t MAIN_WII_SPEAK_VOLUME_MODIFIER;
config_bool_t MAIN_LOGITECH_MIC_MUTED[EMULATED_LOGITECH_MIC_COUNT];
config_int_t MAIN_LOGITECH_MIC_VOLUME_MODIFIER[EMULATED_LOGITECH_MIC_COUNT];

bool config_reread_bool(config_bool_t *setting)
{
   return setting == &MAIN_EMULATE_SKYLANDER_PORTAL || setting == &MAIN_EMULATE_INFINITY_BASE
      || setting == &MAIN_EMULATE_WII_SPEAK || setting == &MAIN_EMULATE_LOGITECH_MIC[0];
}

int32_t config_reread_int(config_int_t *setting)
{
   (void)setting;
   return 0;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   (void)format;
   return true;
}

sky_portal_t *core_system_skylander_portal(core_system_t *system)
{
   (void)system;
   return &s_portal;
}

infinity_base_t *core_system_infinity_base(core_system_t *system)
{
   (void)system;
   return &s_base;
}

static struct system_timers s_timers;

struct system_timers *core_system_timers(core_system_t *system)
{
   (void)system;
   return &s_timers;
}

void field_audio_mix_mono_le(enum field_audio_mix mix, const uint8_t *bytes, size_t count)
{
   (void)mix;
   (void)bytes;
   note((uint32_t)count);
}

static bool is_ram(uint32_t address, size_t size)
{
   return address <= RAM_SIZE && size <= RAM_SIZE - address;
}

uint8_t *mem_get_pointer_for_range(const memory_manager_t *mem, uint32_t address, size_t size)
{
   (void)mem;
   return is_ram(address, size) ? s_ram + address : NULL;
}

void mem_copy_to_emu(memory_manager_t *mem, uint32_t address, const void *data, size_t size)
{
   (void)mem;
   if (is_ram(address, size))
      memcpy(s_ram + address, data, size);
}

uint8_t mem_read_u8(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return s_ram[address];
}

uint16_t mem_read_u16(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return common_read_be16(s_ram + address);
}

uint32_t mem_read_u32(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return common_read_be32(s_ram + address);
}

void mem_write_u8(memory_manager_t *mem, uint8_t var, uint32_t address)
{
   (void)mem;
   s_ram[address] = var;
}

void mem_write_u16(memory_manager_t *mem, uint16_t var, uint32_t address)
{
   (void)mem;
   common_write_be16(s_ram + address, var);
}

void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value)
{
   if (ios != &s_kernel)
      s_failures++;
   note(request->address);
   note((uint32_t)value);
}

void ios_kernel_reply_in(ios_kernel_t *ios, const ios_request_t *request, int32_t value,
      int64_t cycles, ct_from_t from)
{
   (void)from;
   ios_kernel_reply(ios, request, value);
   note((uint32_t)cycles);
}

/* ---- The frontend's microphones: each sample's number, as long as it is on */

struct retro_microphone
{
   uint32_t rate;
   uint32_t next;
   bool is_on;
};

struct retro_microphone_interface libretro_microphone_interface;
bool libretro_has_microphone_support = true;
retro_atomic_int_t libretro_session_is_on;
retro_atomic_ptr_t libretro_active_microphones[LIBRETRO_MAX_ACTIVE_MICROPHONES];
call_gate_t libretro_microphone_poll_gate;

static retro_microphone_t *RETRO_CALLCONV open_mic(const retro_microphone_params_t *params)
{
   retro_microphone_t *const mic = (retro_microphone_t*)calloc(1, sizeof(*mic));
   mic->rate                     = params->rate;
   return mic;
}

static void RETRO_CALLCONV close_mic(retro_microphone_t *mic)
{
   free(mic);
}

static bool RETRO_CALLCONV set_mic_state(retro_microphone_t *mic, bool is_on)
{
   mic->is_on = is_on;
   return true;
}

static int RETRO_CALLCONV read_mic(retro_microphone_t *mic, int16_t *samples, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      samples[i] = (int16_t)(mic->next++ % 30000u + 1u);
   return (int)count;
}

static void poll_microphones(void)
{
   int i;
   for (i = 0; i < LIBRETRO_MAX_ACTIVE_MICROPHONES; i++)
   {
      usb_microphone_t *const mic =
         (usb_microphone_t*)retro_atomic_load_acquire_ptr(&libretro_active_microphones[i]);
      if (mic)
         usb_microphone_poll(mic, FIELD_RATE);
   }
}

/* What they record at, and which */
static uint32_t recording(void)
{
   uint32_t rates = 0;
   int i;
   poll_microphones();
   for (i = 0; i < LIBRETRO_MAX_ACTIVE_MICROPHONES; i++)
   {
      usb_microphone_t *const mic =
         (usb_microphone_t*)retro_atomic_load_acquire_ptr(&libretro_active_microphones[i]);
      if (mic && mic->source)
         rates += mic->source->rate * (mic->source->is_on ? 3u : 1u);
   }
   return rates;
}

/* ---- The title */

static usb_device_t *device_of(uint16_t vid)
{
   const usb_device_list_t *const list = usb_scan_lend(&s_scan);
   usb_device_t *found                 = NULL;
   uint32_t i;
   for (i = 0; list && i < list->count; i++)
   {
      if (list->devices[i]->descriptor.vid == vid)
         found = list->devices[i];
   }
   usb_scan_return(&s_scan);
   if (!found)
   {
      printf("FAIL: no device %04x\n", (unsigned)vid);
      exit(1);
   }
   return found;
}

static void submit(usb_device_t *device, usb_transfer_t *transfer)
{
   uint32_t i;
   transfer->kernel          = &s_kernel;
   transfer->request.address = any();
   usb_device_attach(device);
   note((uint32_t)usb_device_submit(device, transfer));
   if (transfer->kind != USB_ISOCHRONOUS_TRANSFER)
   {
      for (i = 0; i < 0x40; i++)
         note(s_ram[AT_DATA + i]);
   }
}

static void control(usb_device_t *device, uint8_t type, uint8_t code, uint16_t value,
      uint16_t index, uint32_t length)
{
   usb_transfer_t transfer;
   memset(&transfer, 0, sizeof(transfer));
   transfer.kind         = USB_CONTROL_TRANSFER;
   transfer.address      = AT_DATA;
   transfer.length       = length;
   transfer.request_type = type;
   transfer.request_code = code;
   transfer.value        = value;
   transfer.index        = index;
   submit(device, &transfer);
}

static void interrupt(usb_device_t *device, uint8_t endpoint, uint32_t address)
{
   usb_transfer_t transfer;
   memset(&transfer, 0, sizeof(transfer));
   transfer.kind     = USB_INTERRUPT_TRANSFER;
   transfer.address  = address;
   transfer.length   = 32;
   transfer.endpoint = endpoint;
   submit(device, &transfer);
}

static void hear(usb_device_t *device, uint8_t endpoint)
{
   usb_transfer_t transfer;
   uint32_t size = 0;
   uint32_t i;
   memset(&transfer, 0, sizeof(transfer));
   transfer.kind         = USB_ISOCHRONOUS_TRANSFER;
   transfer.address      = AT_DATA;
   transfer.length       = 0x100;
   transfer.endpoint     = endpoint;
   transfer.num_packets  = 8;
   transfer.packet_sizes = AT_SIZES;
   for (i = 0; i < 8; i++)
      common_write_be16(s_ram + AT_SIZES + i * 2, 0x20);
   submit(device, &transfer);
   for (i = 0; i < 8; i++)
      size += common_read_be16(s_ram + AT_SIZES + i * 2);
   for (i = 0; i < size; i++)
      s_sound_hash = (s_sound_hash ^ s_ram[AT_DATA + i]) * 0x01000193u;
   s_num_heard += size / 2;
}

static void wii_speak(void)
{
   static const uint8_t registers[] = { 0x00, 0x00, 0x02, 0x04, 0x0c, 0x14 };
   usb_device_t *const device       = device_of(0x057e);
   const uint8_t number             = registers[any() % sizeof(registers)];
   const uint16_t value             = (uint16_t)(number == 0x02 ? any() % 4 : any() % 2);
   const uint32_t what              = any() % 8;

   memset(s_ram + AT_DATA, 0, 0x40);
   s_ram[AT_DATA + 1] = number;
   if (what == 0 && !(s_keeps_rates && number == 0x02))
   {
      common_write_be16(s_ram + AT_DATA + 2, value);
      control(device, 0x41, 1, 0, 0, 6);
   }
   else if (what == 1)
      control(device, 0xc1, 6, 0, 0, 1);
   else
      control(device, 0xc1, 2, 0, 0, 6);
}

static void logitech(void)
{
   static const uint32_t rates[] = { 8000, 11025, 22050, 44100, 48000 };
   usb_device_t *const device    = device_of(0x046d);
   const uint32_t rate           = rates[any() % 5];
   const uint32_t what           = s_keeps_rates ? any() % 7 + 1 : any() % 8;

   memset(s_ram + AT_DATA, 0, 0x40);
   switch (what)
   {
      case 0:
         s_ram[AT_DATA]     = (uint8_t)rate;
         s_ram[AT_DATA + 1] = (uint8_t)(rate >> 8);
         s_ram[AT_DATA + 2] = (uint8_t)(rate >> 16);
         control(device, 0x22, 1, 0x0100, 0x84, 3);
         break;
      case 1:
         s_ram[AT_DATA] = (uint8_t)(any() & 1);
         control(device, 0x21, 1, 0x0100, 0x0200, 1);
         break;
      case 2:
         common_write_be16(s_ram + AT_DATA, (uint16_t)any());
         control(device, 0x21, 1, 0x0200, 0x0200, 2);
         break;
      case 3:
         control(device, 0xa1, 0x81, 0x0100, 0x0200, 1);
         break;
      case 4:
         control(device, 0xa1, 0x81, 0x0200, 0x0200, 2);
         break;
      default:
         control(device, 0xa2, 0x81, 0x0100, 0x84, 3);
         break;
   }
}

static void skylander(void)
{
   usb_device_t *const device = device_of(0x1430);
   uint8_t *const command     = s_ram + AT_DATA;

   memset(command, 0, 0x40);
   switch (any() % 5)
   {
      case 0:
         command[0] = 'R';
         control(device, 0x21, 9, 0, 0, 2);
         break;
      case 1:
         command[0] = 'M';
         command[1] = (uint8_t)any();
         control(device, 0x21, 9, 0, 0, 2);
         break;
      default:
         interrupt(device, 0x81, AT_DATA);
         break;
   }
}

static void infinity(void)
{
   usb_device_t *const device = device_of(0x0e6f);
   uint8_t *const command     = s_ram + AT_DATA;
   uint32_t i;

   memset(command, 0, 0x40);
   /* A title has few of either */
   if (any() % 2 ? s_num_waiting < 8 : s_num_waiting < -8)
   {
      const uint32_t address = AT_WAITING + s_next_read++ % 16 * 32;
      memset(s_ram + address, 0, 32);
      s_ram[address] = 0xaa;
      s_num_waiting++;
      interrupt(device, 0x81, address);
      return;
   }
   s_num_waiting--;
   command[0] = 0xff;
   command[3] = (uint8_t)any();
   switch (any() % 4)
   {
      case 0:
         command[2] = 0x81;
         for (i = 4; i < 12; i++)
            command[i] = (uint8_t)any();
         break;
      case 1:
         command[2] = 0xa1;
         break;
      default:
         command[2] = 0x83;
         break;
   }
   interrupt(device, 0x01, AT_DATA);
}

/* A field's worth */
static void run_title(bool listens)
{
   uint32_t i;
   for (i = 0; i < 6; i++)
   {
      wii_speak();
      logitech();
      skylander();
      infinity();
      if (!listens)
         continue;
      hear(device_of(0x057e), 0x81);
      hear(device_of(0x046d), 0x84);
   }
   for (i = 0; i < 16 * 32; i++)
      note(s_ram[AT_WAITING + i]);
}

/* ---- Sessions and states */

static void session_start(void)
{
   memset(&s_scan, 0, sizeof(s_scan));
   sky_portal_init(&s_portal);
   infinity_base_init(&s_base);
   usb_scan_init(&s_scan);
   usb_scan_add_host(&s_scan);
}

static void session_end(void)
{
   usb_scan_remove_host(&s_scan);
   usb_scan_deinit(&s_scan);
   infinity_base_deinit(&s_base);
   sky_portal_deinit(&s_portal);
}

typedef struct saved
{
   uint8_t bytes[STATE_SIZE];
   size_t size;
   /* the title's */
   uint8_t ram[RAM_SIZE];
   uint32_t seed;
   uint32_t hash;
   uint32_t sound_hash;
   uint32_t num_heard;
   uint32_t next_read;
   int num_waiting;
} saved_t;

static size_t do_registers(uint8_t *bytes, enum pointer_wrap_mode mode, bool is_rewound)
{
   uint8_t *at = bytes;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, mode == POINTER_WRAP_MEASURE ? 0 : STATE_SIZE, mode);
   usb_scan_do_registers(&s_scan, &p, &s_kernel, is_rewound);
   return (size_t)(at - bytes);
}

static void save(saved_t *state)
{
   memset(state, 0, sizeof(*state));
   state->size = do_registers(state->bytes, POINTER_WRAP_WRITE, false);
   if (do_registers(state->bytes, POINTER_WRAP_MEASURE, false) != state->size)
   {
      printf("FAIL: the size is not what it was said to be\n");
      s_failures++;
   }
   memcpy(state->ram, s_ram, RAM_SIZE);
   state->seed        = s_seed;
   state->hash        = s_hash;
   state->sound_hash  = s_sound_hash;
   state->num_heard   = s_num_heard;
   state->next_read   = s_next_read;
   state->num_waiting = s_num_waiting;
}

static void load(saved_t *state, bool is_rewound)
{
   memcpy(s_ram, state->ram, RAM_SIZE);
   s_seed        = state->seed;
   s_hash        = state->hash;
   s_sound_hash  = state->sound_hash;
   s_num_heard   = state->num_heard;
   s_next_read   = state->next_read;
   s_num_waiting = state->num_waiting;
   do_registers(state->bytes, POINTER_WRAP_READ, is_rewound);
}

static void expect(uint32_t a, uint32_t b, const char *what, uint32_t seed)
{
   if (a == b)
      return;
   if (s_failures++ < 20)
      printf("FAIL: %s, seed %u: %08x, not %08x\n", what, (unsigned)seed, (unsigned)b,
            (unsigned)a);
}

static void start(uint32_t seed)
{
   s_seed        = seed * 7919u + 1u;
   s_hash        = 0;
   s_sound_hash  = 0;
   s_num_heard   = 0;
   s_next_read   = 0;
   s_num_waiting = 0;
   memset(s_ram, 0, sizeof(s_ram));
}

static void check_sessions(uint32_t seed)
{
   static saved_t state;
   uint32_t hash, rates, rates_later;
   int i;

   start(seed);
   session_start();
   for (i = 0; i < 20; i++)
      run_title(false);
   save(&state);
   rates = recording();
   for (i = 0; i < 20; i++)
      run_title(false);
   hash        = s_hash;
   rates_later = recording();

   load(&state, false);
   expect(rates, recording(), "a state in the same session records another way", seed);
   for (i = 0; i < 20; i++)
      run_title(false);
   expect(hash, s_hash, "a state in the same session", seed);
   session_end();

   session_start();
   load(&state, false);
   expect(rates, recording(), "a state in another session records another way", seed);
   for (i = 0; i < 20; i++)
      run_title(false);
   expect(hash, s_hash, "a state in another session", seed);
   expect(rates_later, recording(), "a state in another session records another way later", seed);

   /* one from before they were in it: nothing waits for what came before */
   memset(state.bytes, 0, sizeof(state.bytes));
   load(&state, false);
   memset(s_ram + AT_WAITING, 0x55, 16 * 32);
   memset(s_ram + AT_DATA, 0, 32);
   s_ram[AT_DATA]     = 0xff;
   s_ram[AT_DATA + 2] = 0xa1;
   interrupt(device_of(0x0e6f), 0x01, AT_DATA);
   for (i = 0; i < 16 * 32; i++)
   {
      if (s_ram[AT_WAITING + i] != 0x55)
         break;
   }
   expect(16 * 32, (uint32_t)i, "a reply to what waited before an earlier state", seed);
   session_end();
}

/* Each field once, or with more run ahead of it each time and taken back */
static void run_fields(uint32_t seed, int num_ahead, uint32_t *hash, uint32_t *sound_hash,
      uint32_t *num_heard)
{
   static saved_t state;
   int frame, i;

   start(seed);
   session_start();
   for (frame = 0; frame < 120; frame++)
   {
      poll_microphones();
      run_title(true);
      if (!num_ahead)
         continue;
      save(&state);
      for (i = 0; i < num_ahead; i++)
         run_title(true);
      load(&state, true);
   }
   *hash       = s_hash;
   *sound_hash = s_sound_hash;
   *num_heard  = s_num_heard;
   session_end();
}

/* The others do not hear what is said here */
static void check_netplay(uint32_t seed)
{
   uint32_t hash, sound_hash, num_heard;
   retro_atomic_store_release_int(&libretro_session_is_on, 1);
   run_fields(seed, 0, &hash, &sound_hash, &num_heard);
   retro_atomic_store_release_int(&libretro_session_is_on, 0);
   expect(0, num_heard, "the samples that are heard in a netplay session", seed);
}

static void check_ahead(uint32_t seed)
{
   uint32_t hash, sound_hash, num_heard;
   int num_ahead;
   s_keeps_rates = true;
   run_fields(seed, 0, &hash, &sound_hash, &num_heard);
   if (num_heard < 1000)
   {
      printf("FAIL: seed %u has only %u samples\n", (unsigned)seed, (unsigned)num_heard);
      s_failures++;
   }
   for (num_ahead = 1; num_ahead < 4; num_ahead++)
   {
      uint32_t ahead_hash, ahead_sound_hash, ahead_num_heard;
      run_fields(seed, num_ahead, &ahead_hash, &ahead_sound_hash, &ahead_num_heard);
      expect(hash, ahead_hash, "running ahead", seed);
      expect(num_heard, ahead_num_heard, "the samples that are heard running ahead", seed);
      expect(sound_hash, ahead_sound_hash, "what is heard running ahead", seed);
   }
   s_keeps_rates = false;
}

/* Only that it comes through */
static void check_damaged(uint32_t seed)
{
   static saved_t state;
   int i, j;
   start(seed);
   session_start();
   for (i = 0; i < 10; i++)
      run_title(true);
   save(&state);
   for (i = 0; i < 20; i++)
   {
      static saved_t damaged;
      const uint32_t num = 1 + any() % 40;
      damaged            = state;
      for (j = 0; j < (int)num; j++)
         damaged.bytes[4 + any() % (state.size - 4)] = (uint8_t)any();
      damaged.seed = any() | 1u;
      load(&damaged, (i & 1) != 0);
      poll_microphones();
      run_title(true);
   }
   session_end();
}

int main(int argc, char **argv)
{
   const uint32_t seed = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 1;

   s_kernel.memory         = &s_memory;
   s_timers.cpu_core_clock = 729000000u;
   libretro_microphone_interface.open_mic      = open_mic;
   libretro_microphone_interface.close_mic     = close_mic;
   libretro_microphone_interface.set_mic_state = set_mic_state;
   libretro_microphone_interface.read_mic      = read_mic;

   check_sessions(seed);
   check_ahead(seed);
   check_netplay(seed);
   check_damaged(seed);
   return s_failures != 0;
}
