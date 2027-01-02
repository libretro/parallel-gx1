/* Copyright 2027 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The links the core has with others over this machine's network besides the Wii's and the
 * adapters: the GBA emulator at a controller port (Core/HW/SI/SI_DeviceGBA.c) and the Triforce
 * board's sockets (Core/HW/DVD/AMMediaboard.c), with a game and what is at their other end.
 * Whatever is run ahead and taken back, the emulator is to get each command once and each of its
 * clock's words, and both ends of a connection all of the other's stream once. Loading a savestate
 * is to leave the emulator's clock going on.
 *
 *    linkdev [seed]    exits 1 with a FAIL line for each that does not hold */

#include "Core/IOS/Network/HostSockets.h" /* first, for Winsock's sake */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <net/net_compat.h>
#include <retro_timers.h>

#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/NetSocket.h"
#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/EXI/EXI_DeviceBaseboard.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/SI/SI_DeviceGBA.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HeldFile.h"
#include "DiscIO/Blob.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define RAM_SIZE 0x10000u
#define STATE_SIZE 0x900000u
#define CPU_CLOCK 486000000u
#define NUM_FIELDS 400
#define MAX_RUN 90u /* of a stream at once; 0x80 is a configuration's size */

static uint8_t s_ram[RAM_SIZE];
static core_timing_t s_timing;
static system_timers_t s_timers;
static uint32_t s_seed;
static int s_failures;

static uint32_t step(uint32_t *seed)
{
   *seed ^= *seed << 13;
   *seed ^= *seed >> 17;
   *seed ^= *seed << 5;
   return *seed >> 3;
}

static uint32_t any(void)
{
   return step(&s_seed);
}

static void expect(const char *what, uint32_t is, uint32_t expected)
{
   if (is != expected && s_failures++ < 20)
      printf("FAIL: %s: %d, not %d\n", what, (int)is, (int)expected);
}

/* ---- What the two need */

retro_atomic_int_t libretro_field_is_taken_back;
retro_atomic_int_t libretro_session_is_on;
config_string_t MAIN_TRIFORCE_IP_REDIRECTIONS;

struct core_timing *core_system_timing(core_system_t *system)
{
   (void)system;
   return &s_timing;
}

struct system_timers *core_system_timers(core_system_t *system)
{
   (void)system;
   return &s_timers;
}

struct memory_manager *core_system_memory(core_system_t *system)
{
   (void)system;
   return NULL;
}

int si_gba_transfer_time(const struct system_timers *timers, u8 command)
{
   (void)timers;
   return command == SI_COMMAND_READ_GBA ? 200000 : 100000;
}

char *config_get_string(const config_string_t *setting)
{
   (void)setting;
   return (char*)calloc(1, 1);
}

void core_config_game_id(char *out, size_t size)
{
   (void)size;
   strcpy(out, "SBKP01");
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

void common_random_generate(void *buffer, size_t size)
{
   memset(buffer, 0, size);
}

const char *common_file_user_path(unsigned index)
{
   (void)index;
   return "";
}

const char *common_file_sys_directory(void)
{
   return "";
}

bool common_file_exists(const char *path)
{
   (void)path;
   return false;
}

RFILE *rfile_open(const char *path, const char *mode)
{
   (void)path;
   (void)mode;
   return NULL;
}

bool rfile_close(RFILE *file)
{
   (void)file;
   return true;
}

bool rfile_read(RFILE *file, void *data, size_t size)
{
   (void)file;
   (void)data;
   (void)size;
   return false;
}

bool rfile_write(RFILE *file, const void *data, size_t size)
{
   (void)file;
   (void)data;
   (void)size;
   return false;
}

uint64_t rfile_size(RFILE *file)
{
   (void)file;
   return 0;
}

bool rfile_seek(RFILE *file, int64_t offset, int whence)
{
   (void)file;
   (void)offset;
   (void)whence;
   return false;
}

bool rfile_flush(RFILE *file)
{
   (void)file;
   return false;
}

void held_file_init(held_file_t *held, const char *path)
{
   (void)held;
   (void)path;
}

void held_file_keep(held_file_t *held, u64 offset, u64 size)
{
   (void)held;
   (void)offset;
   (void)size;
}

void held_file_do_shared(held_file_t *held, const char *path, struct pointer_wrap *p)
{
   (void)held;
   (void)path;
   (void)p;
}

void held_file_do_state(held_file_t *held, struct pointer_wrap *p)
{
   (void)held;
   (void)p;
}

void held_file_written(held_file_t *held) { (void)held; }

void held_file_deinit(held_file_t *held)
{
   (void)held;
}

void disc_blob_close(disc_blob_t *blob)
{
   (void)blob;
}

bool disc_blob_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   (void)blob;
   (void)offset;
   (void)size;
   (void)out;
   return false;
}

void hle_patch(core_system_t *system, uint32_t address, const char *name)
{
   (void)system;
   (void)address;
   (void)name;
}

void exi_baseboard_raise_interrupt(core_system_t *system, u32 status)
{
   (void)system;
   (void)status;
}

ct_event_type_t *ct_register_event(core_timing_t *timing, const char *name,
      ct_callback_t callback)
{
   (void)name;
   (void)callback;
   return timing->event_types;
}

void ct_remove_event(core_timing_t *timing, ct_event_type_t *type)
{
   (void)timing;
   (void)type;
}

void ct_schedule_event(core_timing_t *timing, s64 cycles, ct_event_type_t *type, u64 userdata,
      ct_from_t from)
{
   (void)timing;
   (void)cycles;
   (void)type;
   (void)userdata;
   (void)from;
}

static bool is_ram(uint32_t address, size_t size)
{
   return address <= RAM_SIZE && size <= RAM_SIZE - address;
}

uint8_t *mem_get_pointer_and_size(const memory_manager_t *mem, uint32_t address, size_t *size)
{
   (void)mem;
   *size = is_ram(address, 0) ? RAM_SIZE - address : 0;
   return *size ? s_ram + address : NULL;
}

void mem_memset(memory_manager_t *mem, uint32_t address, uint8_t value, size_t size)
{
   (void)mem;
   if (is_ram(address, size))
      memset(s_ram + address, value, size);
}

uint8_t mem_read_u8(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return s_ram[address % RAM_SIZE];
}

uint32_t mem_read_u32(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return is_ram(address, 4) ? common_read_be32(s_ram + address) : 0;
}

void mem_write_u16(memory_manager_t *mem, uint16_t value, uint32_t address)
{
   (void)mem;
   if (is_ram(address, 2))
      common_write_be16(s_ram + address, value);
}

void mem_write_u32(memory_manager_t *mem, uint32_t value, uint32_t address)
{
   (void)mem;
   if (is_ram(address, 4))
      common_write_be32(s_ram + address, value);
}

void mem_write_u32_swap(memory_manager_t *mem, uint32_t value, uint32_t address)
{
   mem_write_u32(mem, common_swap32(value), address);
}

/* ---- Sockets of the other ends */

static uint8_t stream_byte(uint32_t at)
{
   return (uint8_t)(at * 7 + (at >> 8) * 3);
}

static int connect_to(uint16_t port)
{
   const int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
   struct sockaddr_in address;
   memset(&address, 0, sizeof(address));
   address.sin_family      = AF_INET;
   address.sin_port        = htons(port);
   address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0)
   {
      net_close(fd);
      return -1;
   }
   net_set_blocking(fd, false);
   return fd;
}

/* One nobody has */
static uint16_t free_port(void)
{
   const int fd        = net_tcp_listen(0);
   const uint16_t port = net_local_port(fd);
   net_close(fd);
   return port;
}

/* ---- The GBA emulator, which is sent numbers and sends the last one back */

typedef struct emulator
{
   int data;
   int clock;
   uint32_t number;
   uint32_t num_commands;
   uint32_t num_words;
   bool is_other; /* the game went back to another time */
   bool is_clock_anew;
} emulator_t;

static emulator_t s_emulator = { -1, -1, 0, 0, 0, false, false };

static void run_emulator(void)
{
   emulator_t *const gba = &s_emulator;
   uint8_t bytes[5];

   while (gba->clock >= 0 && net_tcp_recv(gba->clock, bytes, 4) == 4)
   {
      const uint32_t ticks = common_read_be32(bytes);
      /* never more than a few fields */
      expect("a word of the clock is too long", ticks > 16777216 / 10, 0);
      if (gba->is_clock_anew)
         expect("the clock's first word after a state", ticks, 16777216 / 60);
      gba->is_clock_anew = false;
      gba->num_words++;
   }
   while (gba->data >= 0 && net_tcp_recv(gba->data, bytes, 1) == 1)
   {
      int size = 3;
      gba->num_commands++;
      if (bytes[0] == SI_COMMAND_WRITE_GBA)
      {
         uint32_t number;
         size = 1;
         expect("a write's size", (uint32_t)net_tcp_recv(gba->data, bytes, 4), 4);
         number = common_read_be32(bytes);
         if (!gba->is_other)
            expect("the number the emulator gets", number, gba->number + 1);
         gba->is_other = false;
         gba->number   = number;
         bytes[0]      = 0x28;
      }
      else if (bytes[0] == SI_COMMAND_READ_GBA)
      {
         size = 5;
         common_write_be32(bytes, gba->number);
         bytes[4] = 0x28;
      }
      else
         bytes[2] = 0x28;
      net_tcp_send(gba->data, bytes, (size_t)size);
   }
}

/* ---- The game */

typedef struct game
{
   uint32_t seed;
   uint64_t ticks;
   /* the GBA's */
   uint8_t buffer[8];
   bool is_waiting;
   uint32_t command; /* which in the order of write, read and status */
   uint32_t number;
   uint32_t num_commands;
   uint32_t num_absent;
   /* the board's */
   bool is_connected;
   bool has_listener;
   bool is_other;
   uint32_t socket;
   uint32_t listener;
   uint32_t sent;
   uint32_t received;
   uint32_t num_accepted;
} game_t;

static game_t s_game;
static si_device_t *s_gba;

static uint32_t some(uint32_t below)
{
   return step(&s_game.seed) % below;
}

static void run_gba(void)
{
   static const uint8_t commands[] = { SI_COMMAND_WRITE_GBA, SI_COMMAND_READ_GBA,
      SI_COMMAND_STATUS };
   const bool is_taken_back = libretro_is_taken_back();
   int result;

   if (!s_game.is_waiting)
   {
      s_game.buffer[0] = commands[s_game.command];
      if (s_game.command == 0)
         common_write_be32(s_game.buffer + 1, s_game.number + 1);
   }
   result = si_gba_run_buffer(s_gba, s_game.buffer);
   if (!is_taken_back)
      run_emulator();
   if (!s_game.is_waiting)
   {
      if (result < 0)
      {
         s_game.num_absent++;
         return;
      }
      expect("a command's start", (uint32_t)result, 0);
      s_game.number += s_game.command == 0;
      s_game.num_commands++;
      s_game.is_waiting = true;
      return;
   }
   if (result == 0)
      return;
   s_game.is_waiting = false;
   if (!is_taken_back && !s_game.is_other)
   {
      static const int sizes[] = { 1, 5, 3 };
      expect("a response's size", (uint32_t)result, (uint32_t)sizes[s_game.command]);
      if (s_game.command == 1)
         expect("the number read back", common_read_be32(s_game.buffer), s_game.number);
   }
   s_game.is_other = s_game.is_other && (s_game.command != 0 || result < 0);
   s_game.command  = (s_game.command + 1) % 3;
}

static void drive(uint32_t command, uint32_t offset, uint32_t address, uint32_t length)
{
   u32 commands[3];
   u32 immediate = 0;
   commands[0]   = command;
   commands[1]   = offset >> 2;
   commands[2]   = 0;
   expect("a disc command", am_mediaboard_execute(commands, &immediate, address, length), true);
}

#define BOARD_DATA 0x89100000u
#define BOARD_ADDRESS 0x89040200u
#define SCRATCH 0x1000u

static void board_write(uint32_t offset, const void *data, uint32_t size)
{
   memcpy(s_ram + SCRATCH, data, size);
   drive(0xaa, offset, SCRATCH, size);
}

static void board_read(uint32_t offset, void *data, uint32_t size)
{
   drive(0xa8, offset, SCRATCH, size);
   memcpy(data, s_ram + SCRATCH, size);
}

static int32_t board_command(uint32_t command, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
      uint32_t e)
{
   uint32_t words[8];
   memset(words, 0, sizeof(words));
   words[0] = command << 16;
   words[2] = a;
   words[3] = b;
   words[4] = c;
   words[5] = d;
   words[6] = e;
   board_write(0x89000200u, words, sizeof(words));
   drive(0xa8, 0x88000000u, SCRATCH, 0x20);
   board_read(0x89000000u, words, sizeof(words));
   return (int32_t)words[1];
}

/* The program's sockaddr_in there */
static void board_address(uint16_t port)
{
   uint8_t address[16];
   memset(address, 0, sizeof(address));
   address[1] = AF_INET;
   common_write_be16(address + 2, port);
   common_write_be32(address + 4, INADDR_LOOPBACK);
   board_write(BOARD_ADDRESS, address, sizeof(address));
}

/* Whether the socket has something, without waiting for it */
static bool board_is_readable(uint32_t socket)
{
   uint8_t set[32];
   uint8_t time[16];
   int32_t result;
   memset(set, 0, sizeof(set));
   memset(time, 0, sizeof(time));
   set[socket / 8] = (uint8_t)(1u << (socket % 8));
   board_write(BOARD_ADDRESS + 0x20, set, sizeof(set));
   board_write(BOARD_ADDRESS + 0x40, time, sizeof(time));
   result = board_command(0x40c, 64, BOARD_ADDRESS + 0x20, 0, 0, BOARD_ADDRESS + 0x40);
   board_read(BOARD_ADDRESS + 0x20, set, sizeof(set));
   expect("a select's set", (set[socket / 8] >> (socket % 8)) & 1, result > 0);
   return result > 0;
}

/* The game's side of a stream to a server, and a server of its own */
static uint16_t s_server_port;
static uint16_t s_game_port;

static void run_board_stream(void)
{
   uint8_t data[MAX_RUN];
   uint32_t size;
   uint32_t reads;
   uint32_t i;
   int32_t result;

   if (!s_game.is_connected)
   {
      result = board_command(0x40b, AF_INET, SOCK_STREAM, 0, 0, 0);
      expect("a socket", result < 1, 0);
      s_game.socket = (uint32_t)result;
      board_address(s_server_port);
      if (board_command(0x404, s_game.socket, BOARD_ADDRESS, 16, 0, 0) == 0)
      {
         s_game.is_connected = true;
         s_game.sent         = 0;
         s_game.received     = 0;
      }
      else
      {
         expect("a connect", libretro_is_taken_back(), 1);
         board_command(0x403, s_game.socket, 0, 0, 0, 0);
      }
      return;
   }

   size = 1 + some(MAX_RUN);
   for (i = 0; i < size; i++)
      data[i] = stream_byte(s_game.sent + i);
   board_write(BOARD_DATA, data, size);
   result = board_command(0x40a, s_game.socket, BOARD_DATA, size, 0, 0);
   expect("what is sent", (uint32_t)result, size);
   s_game.sent += size;

   for (reads = 0; reads < 100 && board_is_readable(s_game.socket); reads++)
   {
      size   = 1 + some(MAX_RUN);
      result = board_command(0x409, s_game.socket, BOARD_DATA + 0x1000, size, 0, 0);
      expect("what is received", result < 1, 0);
      if (result < 1)
         break;
      board_read(BOARD_DATA + 0x1000, data, (uint32_t)result);
      for (i = 0; i < (uint32_t)result; i++)
         if (data[i] != stream_byte(s_game.received + i))
            expect("a byte the game got", data[i], stream_byte(s_game.received + i));
      s_game.received += (uint32_t)result;
   }
   if (some(80) == 0)
   {
      expect("a close", (uint32_t)board_command(0x403, s_game.socket, 0, 0, 0, 0), 0);
      s_game.is_connected = false;
   }
}

static void run_board_server(void)
{
   int32_t result;
   if (!s_game.has_listener)
   {
      s_game.listener = (uint32_t)board_command(0x40b, AF_INET, SOCK_STREAM, 0, 0, 0);
      board_address(s_game_port);
      expect("a bind",
            (uint32_t)board_command(0x402, s_game.listener, BOARD_ADDRESS, 16, 0, 0), 0);
      expect("a listen", (uint32_t)board_command(0x408, s_game.listener, 8, 0, 0, 0), 0);
      s_game.has_listener = true;
      return;
   }
   if (!board_is_readable(s_game.listener))
      return;
   result = board_command(0x401, s_game.listener, 0, 0, 0, 0);
   if (result < 0)
   {
      expect("an accept", libretro_is_taken_back(), 1);
      return;
   }
   s_game.num_accepted++;
   expect("an accepted socket's close",
         (uint32_t)board_command(0x403, (uint32_t)result, 0, 0, 0, 0), 0);
}

static void run_game(void)
{
   uint32_t turns = 1 + some(6);
   while (turns--)
   {
      s_game.ticks                 += 30000 + some(200000);
      s_timing.globals.global_timer = (s64)s_game.ticks;
      run_gba();
      if (some(4) == 0)
         run_board_stream();
      if (some(8) == 0)
         run_board_server();
   }
   s_game.ticks += CPU_CLOCK / 60;
}

/* ---- The server of the board's stream */

static int s_listener;
static int s_client = -1;
static uint32_t s_client_sent;
static uint32_t s_client_received;
static uint32_t s_num_clients;
static uint32_t s_num_connects; /* to the game's server */

static void run_server(void)
{
   uint8_t data[1024];
   uint32_t i;
   int size;

   if (s_client < 0)
   {
      s_client = net_tcp_accept(s_listener);
      if (s_client < 0)
         return;
      net_set_blocking(s_client, false);
      s_client_sent     = 0;
      s_client_received = 0;
      s_num_clients++;
   }
   while ((size = net_tcp_recv(s_client, data, sizeof(data))) > 0)
   {
      for (i = 0; i < (uint32_t)size; i++)
         if (data[i] != stream_byte(s_client_received + i))
            expect("a byte the server got", data[i], stream_byte(s_client_received + i));
      s_client_received += (uint32_t)size;
   }
   if (size < 0)
   {
      net_close(s_client);
      s_client = -1;
      return;
   }
   if (s_game.is_connected)
      expect("whether the server got more than was sent", s_client_received > s_game.sent, 0);
   if (any() % 2)
   {
      const uint32_t run = 1 + any() % (2 * MAX_RUN);
      for (i = 0; i < run; i++)
         data[i] = stream_byte(s_client_sent + i);
      s_client_sent += (uint32_t)net_tcp_send(s_client, data, run);
   }
}

/* ---- States */

typedef struct saved
{
   uint8_t bytes[STATE_SIZE];
   uint8_t gba[0x100];
   uint8_t ram[RAM_SIZE];
   game_t game;
} saved_t;

static void do_gba(saved_t *state, enum pointer_wrap_mode mode, bool is_rewound)
{
   uint8_t *at = state->gba;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, sizeof(state->gba), mode);
   si_gba_do_link(s_gba, &p);
   if (mode == POINTER_WRAP_READ)
      si_gba_loaded(s_gba, is_rewound, true);
}

static void do_state(saved_t *state, enum pointer_wrap_mode mode)
{
   uint8_t *at = state->bytes;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, STATE_SIZE, mode);
   p.is_rewound = true;
   am_mediaboard_do_state(&p);
   expect("the state's mode", p.mode, mode);
   do_gba(state, mode, true);
}

static void run_ahead(saved_t *state)
{
   uint32_t fields = 1 + any() % 3;
   memcpy(state->ram, s_ram, RAM_SIZE);
   state->game = s_game;
   do_state(state, POINTER_WRAP_WRITE);
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
   if (any() % 2)
      s_game.seed ^= 0x5a5a5a5a;
   while (fields--)
      run_game();
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
   memcpy(s_ram, state->ram, RAM_SIZE);
   s_game = state->game;
   do_state(state, POINTER_WRAP_READ);
}

/* The GBA's game alone is at another time. The emulator gets what it has sent already once more. */
static void go_back(saved_t *state)
{
   game_t now = s_game;
   run_emulator();
   do_gba(state, POINTER_WRAP_READ, false);
   s_game.ticks             = state->game.ticks;
   s_game.is_waiting        = state->game.is_waiting;
   s_game.command           = state->game.command;
   s_game.number            = state->game.number;
   s_game.num_commands      = now.num_commands;
   s_game.is_other          = true;
   memcpy(s_game.buffer, state->game.buffer, sizeof(s_game.buffer));
   s_emulator.is_other      = true;
   s_emulator.is_clock_anew = s_emulator.clock >= 0;
}

int main(int argc, char **argv)
{
   static saved_t ahead;
   static saved_t kept;
   const uint32_t seed  = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
   const bool goes_back = seed % 2 == 0;
   uint32_t i;
   si_device_t base;

   network_init();
   s_seed                         = seed * 0x9e3779b9u | 1;
   s_timing.is_global_timer_sane  = true;
   s_timers.cpu_core_clock        = CPU_CLOCK;
   s_listener                     = net_tcp_listen(0);
   s_server_port                  = net_local_port(s_listener);
   s_game_port                    = free_port();
   s_game.seed                    = s_seed ^ 0x12345678u;
   s_game.ticks                   = 1000;
   memset(&base, 0, sizeof(base));
   base.device_class = SI_CLASS_GBA;
   s_gba             = si_gba_new(&base);
   am_mediaboard_init(NULL);
   do_gba(&kept, POINTER_WRAP_WRITE, false);
   kept.game = s_game;

   for (i = 0; i < NUM_FIELDS && s_failures < 20; i++)
   {
      frame_clock_advance(16667);
      if (goes_back && any() % 30 == 0)
      {
         do_gba(&kept, POINTER_WRAP_WRITE, false);
         kept.game = s_game;
      }
      if (goes_back && any() % 20 == 0)
         go_back(&kept);
      run_game();
      if (any() % 4)
         run_ahead(&ahead);
      run_server();
      run_emulator();
      if (s_emulator.data < 0)
      {
         /* the thread listens once there was a command */
         if (s_emulator.clock < 0)
            s_emulator.clock = connect_to(0xc10c);
         if (s_emulator.clock >= 0)
            s_emulator.data = connect_to(0xd6ba);
      }
      if (s_game.has_listener && any() % 10 == 0)
      {
         const int fd = connect_to(s_game_port);
         expect("the game's server", fd < 0, 0);
         s_num_connects++;
         net_close(fd);
      }
      if (s_emulator.num_commands == 0)
         retro_sleep(1);
   }
   for (i = 0; i < 200 && s_failures < 20; i++)
      run_board_server();

   expect("the emulator's commands", s_emulator.num_commands, s_game.num_commands);
   expect("whether it got any", s_emulator.num_commands > 50, 1);
   /* the clock's connection can be there a little later */
   expect("the clock's words", s_emulator.num_words + 5 >= s_emulator.num_commands
         && s_emulator.num_words <= s_emulator.num_commands + 5, 1);
   expect("the connections the game accepted", s_game.num_accepted, s_num_connects);
   expect("whether the game connected", s_num_clients > 0, 1);
   if (getenv("VERBOSE"))
      printf("%u commands, %u words, %u connections, %u accepted\n",
            (unsigned)s_emulator.num_commands, (unsigned)s_emulator.num_words,
            (unsigned)s_num_clients, (unsigned)s_num_connects);
   si_gba_deinit(s_gba);
   free(s_gba);
   si_gba_shutdown_connections();
   am_mediaboard_shutdown();
   net_close(s_emulator.data);
   net_close(s_emulator.clock);
   if (s_client >= 0)
      net_close(s_client);
   net_close(s_listener);
   return s_failures ? 1 : 0;
}
