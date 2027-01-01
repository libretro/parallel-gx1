/* Copyright 2027 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Bluetooth module with an adapter of the host in its place (Core/IOS/USB/Bluetooth), on a
 * libusb of its own. The adapter numbers the packets it has for the title, and answers each command
 * with the number that is in it. Whatever is run ahead and taken back, the title is to get each
 * once and in order, and so is the adapter to get each command and packet.
 *
 *    btpass [seed]    exits 1 with a FAIL line for each that does not hold */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libusb.h>
#include <retro_timers.h>
#include <rthreads/rthreads.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Bluetooth/BluetoothAdapter.h"
#include "Core/IOS/USB/Bluetooth/BluetoothReal.h"
#include "Core/IOS/USB/Bluetooth/RealtekFirmware.h"
#include "Core/IOS/USB/Bluetooth/hci.h"
#include "Core/IOS/USB/UsbLibrary.h"
#include "Core/IOS/USB/UsbTransfer.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define RAM_SIZE 0x8000u
#define STATE_SIZE 0x1000u
#define REQUEST_SIZE 0x100u
#define COMMAND_OPCODE 0x1234
#define PATCH_OPCODE 0xfc4c /* which the adapter does not have */

static uint8_t s_ram[RAM_SIZE];
static struct memory_manager s_memory;
static struct system_timers s_timers;
static core_timing_t s_timing;
static ios_kernel_t s_kernel;
static uint32_t s_seed;
static int s_failures;

static uint32_t any(void)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return s_seed >> 3;
}

static void expect(const char *what, uint32_t is, uint32_t expected)
{
   if (is != expected && s_failures++ < 20)
      printf("FAIL: %s: %u, not %u\n", what, (unsigned)is, (unsigned)expected);
}

/* ---- libusb, with one adapter */

struct libusb_device_handle
{
   int unused;
};

typedef struct pending
{
   struct libusb_transfer *transfer;
   struct pending *next;
   bool is_cancelled;
} pending_t;

static slock_t *s_lock; /* what follows */
static pending_t *s_pending;
static uint32_t s_answers[64]; /* commands that are to be answered */
static uint32_t s_num_answers;
static uint32_t s_next_command;  /* that is to come */
static uint32_t s_next_sent;     /* packet that is to come */
static uint32_t s_next_packet;   /* for the title */
static uint32_t s_packets_taken; /* by the title, which the adapter is not far ahead of */
static uint32_t s_num_open;      /* how often it was opened */
static bool s_is_open;
static bool s_has_packets;
static bool s_is_running;
static sthread_t *s_thread;
static struct libusb_device_handle s_handle;
static int s_device;

int LIBUSB_CALL libusb_open(libusb_device *device, libusb_device_handle **handle)
{
   (void)device;
   slock_lock(s_lock);
   s_is_open     = true;
   s_num_answers = 0;
   s_num_open++;
   slock_unlock(s_lock);
   *handle = &s_handle;
   return 0;
}

void LIBUSB_CALL libusb_close(libusb_device_handle *handle)
{
   (void)handle;
   s_is_open = false;
}

ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context *context, libusb_device ***list)
{
   (void)context;
   *list      = (libusb_device**)calloc(2, sizeof(**list));
   (*list)[0] = (libusb_device*)&s_device;
   return 1;
}

void LIBUSB_CALL libusb_free_device_list(libusb_device **list, int unref)
{
   (void)unref;
   free(list);
}

int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *device,
      struct libusb_device_descriptor *descriptor)
{
   (void)device;
   memset(descriptor, 0, sizeof(*descriptor));
   descriptor->bDeviceClass    = LIBUSB_CLASS_WIRELESS;
   descriptor->bDeviceSubClass = 1;
   descriptor->bDeviceProtocol = 1;
   descriptor->idVendor        = 0x1234;
   return 0;
}

int LIBUSB_CALL libusb_set_auto_detach_kernel_driver(libusb_device_handle *handle, int enable)
{
   (void)handle;
   (void)enable;
   return 0;
}

int LIBUSB_CALL libusb_detach_kernel_driver(libusb_device_handle *handle, int number)
{
   (void)handle;
   (void)number;
   return 0;
}

int LIBUSB_CALL libusb_claim_interface(libusb_device_handle *handle, int number)
{
   (void)handle;
   (void)number;
   return 0;
}

int LIBUSB_CALL libusb_release_interface(libusb_device_handle *handle, int number)
{
   (void)handle;
   (void)number;
   return 0;
}

struct libusb_transfer *LIBUSB_CALL libusb_alloc_transfer(int num_packets)
{
   (void)num_packets;
   return (struct libusb_transfer*)calloc(1, sizeof(struct libusb_transfer));
}

void LIBUSB_CALL libusb_free_transfer(struct libusb_transfer *transfer)
{
   free(transfer);
}

int LIBUSB_CALL libusb_submit_transfer(struct libusb_transfer *transfer)
{
   pending_t *const item = (pending_t*)calloc(1, sizeof(*item));
   pending_t **last      = &s_pending;
   item->transfer        = transfer;
   slock_lock(s_lock);
   while (*last)
      last = &(*last)->next;
   *last = item;
   slock_unlock(s_lock);
   return 0;
}

int LIBUSB_CALL libusb_cancel_transfer(struct libusb_transfer *transfer)
{
   int error = LIBUSB_ERROR_NOT_FOUND;
   pending_t *item;
   slock_lock(s_lock);
   for (item = s_pending; item; item = item->next)
   {
      if (item->transfer != transfer)
         continue;
      item->is_cancelled = true;
      error              = 0;
   }
   slock_unlock(s_lock);
   return error;
}

const char *usb_library_error_name(int error)
{
   (void)error;
   return "";
}

const char *usb_library_error_text(int error)
{
   (void)error;
   return "";
}

bool usb_library_open(usb_library_t *library)
{
   (void)library;
   return true;
}

void usb_library_close(usb_library_t *library)
{
   (void)library;
}

bool usb_library_get_string(struct libusb_device_handle *handle, uint8_t index, char *out,
      size_t size)
{
   (void)handle;
   (void)index;
   (void)out;
   (void)size;
   return false;
}

bool realtek_is_known_adapter(uint16_t vid, uint16_t pid)
{
   (void)vid;
   (void)pid;
   return false;
}

bool realtek_is_adapter(uint16_t vid, uint16_t pid)
{
   (void)vid;
   (void)pid;
   return false;
}

bool realtek_load_firmware(struct bluetooth_adapter *adapter)
{
   (void)adapter;
   return true;
}

/* A command or a packet came */
static void take_output(struct libusb_transfer *transfer)
{
   uint16_t opcode;
   if (transfer->endpoint)
   {
      expect("the packet the adapter is sent", common_read_be32(transfer->buffer), s_next_sent);
      s_next_sent = common_read_be32(transfer->buffer) + 1;
      return;
   }
   memcpy(&opcode, transfer->buffer + LIBUSB_CONTROL_SETUP_SIZE, sizeof(opcode));
   if (opcode == COMMAND_OPCODE)
   {
      const uint32_t number = common_read_be32(transfer->buffer + LIBUSB_CONTROL_SETUP_SIZE + 3);
      expect("the command the adapter is sent", number, s_next_command);
      s_next_command              = number + 1;
      s_answers[s_num_answers++ % 64] = number;
   }
}

/* Has something for the title; false when there is nothing */
static bool give_input(struct libusb_transfer *transfer, uint32_t turn)
{
   uint8_t *const out = transfer->buffer;
   if (transfer->endpoint == BLUETOOTH_PACKETS_IN)
   {
      if (!s_has_packets || turn % 4 || (int32_t)(s_next_packet - s_packets_taken) > 100)
         return false;
      transfer->actual_length = 8 + (int)(turn / 4 % 200);
      memset(out, 0x77, (size_t)transfer->actual_length);
      common_write_be32(out, s_next_packet++);
      return true;
   }
   if (!s_num_answers)
      return false;
   out[0] = HCI_EVENT_COMMAND_COMPL;
   out[1] = 7;
   out[2] = 1;
   out[3] = COMMAND_OPCODE & 0xff;
   out[4] = COMMAND_OPCODE >> 8;
   common_write_be32(out + 5, s_answers[0]);
   memmove(s_answers, s_answers + 1, sizeof(s_answers) - sizeof(s_answers[0]));
   s_num_answers--;
   transfer->actual_length = 9;
   return true;
}

static void run_device(void *user)
{
   uint32_t turn = 1;
   (void)user;
   for (;;)
   {
      struct libusb_transfer *transfer = NULL;
      pending_t **item;
      turn = turn * 1103515245u + 12345u;
      slock_lock(s_lock);
      if (!s_is_running)
      {
         slock_unlock(s_lock);
         return;
      }
      for (item = &s_pending; *item; item = &(*item)->next)
      {
         struct libusb_transfer *const next = (*item)->transfer;
         const bool is_input                = (next->endpoint & LIBUSB_ENDPOINT_IN) != 0;
         if (!(*item)->is_cancelled && is_input && !give_input(next, turn >> 16))
            continue;
         if (!(*item)->is_cancelled && !is_input)
            take_output(next);
         next->status = (*item)->is_cancelled ? LIBUSB_TRANSFER_CANCELLED
                                              : LIBUSB_TRANSFER_COMPLETED;
         transfer     = next;
         break;
      }
      if (transfer)
      {
         pending_t *const done = *item;
         *item                 = done->next;
         free(done);
      }
      slock_unlock(s_lock);
      if (transfer)
         transfer->callback(transfer);
      else
         retro_sleep(0);
   }
}

/* ---- The core around it */

retro_atomic_int_t libretro_field_is_taken_back;
retro_atomic_64_t common_config_version = { 1 };
config_int_t MAIN_BLUETOOTH_PASSTHROUGH_VID;
config_int_t MAIN_BLUETOOTH_PASSTHROUGH_PID;
config_string_t MAIN_BLUETOOTH_PASSTHROUGH_LINK_KEYS;

int32_t config_reread_int(config_int_t *setting)
{
   (void)setting;
   return -1;
}

char *config_get_string(const config_string_t *setting)
{
   (void)setting;
   return NULL;
}

void config_set_string(int layer, const config_string_t *setting,
      const char *value)
{
   (void)layer;
   (void)setting;
   (void)value;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)type;
   (void)file;
   if (level == COMMON_LOG_LWARNING && strstr(format, "Unexpected opcode"))
   {
      expect("the line of an answer that is not expected", (uint32_t)line, 0);
   }
}

void common_random_generate(void *buffer, size_t size)
{
   memset(buffer, 0, size);
}

bool common_log_is_enabled(int type, int level)
{
   (void)type;
   (void)level;
   return false;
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

void libretro_request_shutdown(void)
{
}

struct system_timers *core_system_timers(core_system_t *system)
{
   (void)system;
   return &s_timers;
}

struct core_timing *core_system_timing(core_system_t *system)
{
   (void)system;
   return &s_timing;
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
   return s_ram[address % RAM_SIZE];
}

uint16_t mem_read_u16(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return is_ram(address, 2) ? common_read_be16(s_ram + address) : 0;
}

uint32_t mem_read_u32(const memory_manager_t *mem, uint32_t address)
{
   (void)mem;
   return is_ram(address, 4) ? common_read_be32(s_ram + address) : 0;
}

void mem_write_u16(memory_manager_t *mem, uint16_t var, uint32_t address)
{
   (void)mem;
   if (is_ram(address, 2))
      common_write_be16(s_ram + address, var);
}

/* ---- The title: a read of events and one of packets are under way all the time, and it sends
 * commands and packets */

enum
{
   EVENTS,
   PACKETS,
   COMMAND,
   PACKET_OUT
};

typedef struct title
{
   uint32_t next_answer;
   uint32_t next_packet;
   uint32_t next_command;
   uint32_t next_sent;
   uint32_t num_patches; /* that are to be answered */
   uint32_t num_events;  /* of the red button */
   int32_t sizes[2];     /* of the replies there are, 0 for none */
} title_t;

static title_t s_title;
static ios_device_t *s_usb;

void ios_kernel_reply_in(ios_kernel_t *ios, const ios_request_t *request, int32_t value,
      int64_t cycles, ct_from_t from)
{
   const uint32_t which = request->address / REQUEST_SIZE - 1;
   (void)ios;
   (void)cycles;
   (void)from;
   expect("a reply", which >= 2, 0);
   expect("a second reply", s_title.sizes[which & 1] != 0, 0);
   s_title.sizes[which & 1] = value;
}

void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value)
{
   ios_kernel_reply_in(ios, request, value, 0, CT_FROM_CPU);
}

void ios_device_init(ios_device_t *device, const ios_device_ops_t *ops, ios_kernel_t *kernel,
      const char *name, uint32_t type)
{
   (void)name;
   (void)type;
   device->ops    = ops;
   device->kernel = kernel;
}

ios_reply_t ios_device_open(ios_device_t *device)
{
   device->is_active = true;
   return ios_reply(IPC_SUCCESS);
}

ios_reply_t ios_device_close(ios_device_t *device)
{
   device->is_active = false;
   return ios_reply(IPC_SUCCESS);
}

void ios_device_do_state(ios_device_t *device, struct pointer_wrap *p)
{
   pointer_wrap_do_bool(p, &device->is_active);
}

ios_device_t *ios_kernel_find_device(const ios_kernel_t *ios, const char *name)
{
   (void)ios;
   (void)name;
   return s_usb;
}

static uint32_t data_of(uint32_t which)
{
   return 0x4000u + which * 0x800u;
}

/* The request as it is in memory, from where states have it read again */
static void request(uint32_t which, uint32_t size)
{
   const uint32_t address = (which + 1) * REQUEST_SIZE;
   const uint32_t values  = address + 0x80;
   const uint32_t vectors = address + 0x20;
   ios_ioctlv_request_t read;
   uint32_t num_in = 2;
   uint32_t i;

   memset(s_ram + address, 0, REQUEST_SIZE);
   common_write_be32(s_ram + address, IPC_CMD_IOCTLV);
   common_write_be32(s_ram + address + 0x0c, which == COMMAND ? USB_V0_CONTROL
         : which == EVENTS ? USB_V0_INTERRUPT : USB_V0_BULK);
   if (which == COMMAND)
   {
      num_in            = 6;
      s_ram[values]     = 0x20;
      s_ram[values + 8] = 0;
      s_ram[values + 32]     = (uint8_t)size;
      s_ram[values + 32 + 1] = (uint8_t)(size >> 8);
   }
   else
   {
      s_ram[values] = which == EVENTS ? BLUETOOTH_EVENTS_IN
            : which == PACKETS ? BLUETOOTH_PACKETS_IN : 0x02;
      common_write_be16(s_ram + values + 8, (uint16_t)size);
   }
   common_write_be32(s_ram + address + 0x10, num_in);
   common_write_be32(s_ram + address + 0x14, 1);
   common_write_be32(s_ram + address + 0x18, vectors);
   for (i = 0; i < num_in; i++)
   {
      common_write_be32(s_ram + vectors + i * 8, values + i * 8);
      common_write_be32(s_ram + vectors + i * 8 + 4, 8);
   }
   common_write_be32(s_ram + vectors + num_in * 8, data_of(which));
   common_write_be32(s_ram + vectors + num_in * 8 + 4, size);
   ios_read_ioctlv_request(&read, s_kernel.memory, address);
   s_usb->ops->ioctlv(s_usb, &read);
}

static void send_command(uint16_t opcode, uint32_t number)
{
   uint8_t *const data = s_ram + data_of(COMMAND);
   memcpy(data, &opcode, sizeof(opcode));
   data[2] = 4;
   common_write_be32(data + 3, number);
   request(COMMAND, 7);
}

static void take_event(const uint8_t *data)
{
   if (data[0] == HCI_EVENT_VENDOR)
   {
      s_title.num_events++;
      return;
   }
   expect("the event", data[0], HCI_EVENT_COMMAND_COMPL);
   if (data[3] == (PATCH_OPCODE & 0xff))
   {
      expect("an answer to no command of the vendor's", s_title.num_patches == 0, 0);
      s_title.num_patches--;
      return;
   }
   expect("the answer", common_read_be32(data + 5), s_title.next_answer);
   s_title.next_answer = common_read_be32(data + 5) + 1;
}

static void run_title(void)
{
   uint32_t turns = 1 + any() % 8;
   while (turns--)
   {
      s_timing.globals.global_timer += 100000;
      s_usb->ops->update(s_usb);
      if (s_title.sizes[EVENTS])
      {
         s_title.sizes[EVENTS] = 0;
         take_event(s_ram + data_of(EVENTS));
         request(EVENTS, 0x200);
      }
      if (s_title.sizes[PACKETS])
      {
         const uint32_t number  = common_read_be32(s_ram + data_of(PACKETS));
         s_title.sizes[PACKETS] = 0;
         expect("the packet", number, s_title.next_packet);
         s_title.next_packet = number + 1;
         slock_lock(s_lock);
         s_packets_taken = number + 1;
         slock_unlock(s_lock);
         request(PACKETS, 0x200);
      }
      if (s_title.next_command - s_title.next_answer < 3 && any() % 4 == 0)
         send_command(COMMAND_OPCODE, s_title.next_command++);
      if (any() % 16 == 0)
      {
         send_command(PATCH_OPCODE, 0);
         s_title.num_patches++;
      }
      if (any() % 4 == 0)
      {
         common_write_be32(s_ram + data_of(PACKET_OUT), s_title.next_sent++);
         request(PACKET_OUT, 16);
      }
      if (any() % 8 == 0)
         retro_sleep(0);
   }
}

/* ---- Sessions and states */

typedef struct saved
{
   uint8_t bytes[STATE_SIZE];
   uint8_t ram[RAM_SIZE];
   title_t title;
   int64_t ticks;
} saved_t;

static void do_state(saved_t *state, enum pointer_wrap_mode mode, bool is_rewound, bool is_old)
{
   uint8_t *at = state->bytes;
   pointer_wrap_t p;
   if (mode == POINTER_WRAP_WRITE)
      memset(state->bytes, 0, sizeof(state->bytes));
   pointer_wrap_init(&p, &at, STATE_SIZE, mode);
   s_usb->ops->do_state(s_usb, &p);
   if (is_old)
      memset(at, 0, (size_t)(state->bytes + STATE_SIZE - at));
   bluetooth_real_do_registers(&s_kernel, &p, is_rewound);
   expect("the state's mode", p.mode, mode);
}

static void save(saved_t *state, bool is_rewound)
{
   memcpy(state->ram, s_ram, RAM_SIZE);
   state->title = s_title;
   state->ticks = s_timing.globals.global_timer;
   do_state(state, POINTER_WRAP_WRITE, is_rewound, false);
}

static void load(saved_t *state, bool is_rewound, bool is_old)
{
   memcpy(s_ram, state->ram, RAM_SIZE);
   s_title                       = state->title;
   s_timing.globals.global_timer = state->ticks;
   do_state(state, POINTER_WRAP_READ, is_rewound, is_old);
}

static void open_usb(void)
{
   ios_open_request_t request;
   memset(&request, 0, sizeof(request));
   s_usb->ops->open(s_usb, &request);
}

static void session_start(void)
{
   memset(s_ram, 0, sizeof(s_ram));
   memset(&s_title, 0, sizeof(s_title));
   s_num_answers   = 0;
   s_next_command  = 0;
   s_next_sent     = 0;
   s_next_packet   = 0;
   s_num_open      = 0;
   s_has_packets   = true;
   s_is_running    = true;
   s_packets_taken = 0;
   s_usb           = ios_bluetooth_real_device_new(&s_kernel);
   s_thread        = sthread_create(run_device, NULL);
}

static void session_end(void)
{
   s_usb->ops->destroy(s_usb);
   slock_lock(s_lock);
   s_is_running = false;
   slock_unlock(s_lock);
   sthread_join(s_thread);
}

static void run_ahead(saved_t *state, int num_ahead)
{
   int i;
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
   for (i = 0; i < num_ahead; i++)
      run_title();
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
   load(state, true, false);
}

static void check_ahead(int num_ahead)
{
   static saved_t state;
   uint32_t num_presses = 0;
   int frame;
   session_start();
   open_usb();
   request(EVENTS, 0x200);
   request(PACKETS, 0x200);
   for (frame = 0; frame < 1000; frame++)
   {
      run_title();
      if (frame % 100 == 0)
      {
         bluetooth_real_press_sync(&s_kernel, false);
         num_presses++;
      }
      if (!num_ahead)
         continue;
      save(&state, true);
      run_ahead(&state, num_ahead);
      if (any() % 8 == 0)
         run_ahead(&state, 1);
   }
   /* until all is answered */
   for (frame = 0; frame < 20; frame++)
   {
      retro_sleep(1);
      run_title();
   }
   expect("how often the red button was pressed", s_title.num_events, num_presses);
   expect("too few packets", s_title.next_packet < 100, 0);
   expect("too few answers", s_title.next_answer < 100, 0);
   expect("how often the adapter was opened", s_num_open, 1);
   session_end();
}

/* It is opened and closed in a field that is taken back, and by states */
static void check_open(void)
{
   static saved_t closed, opened;
   session_start();
   save(&closed, true);
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
   open_usb();
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
   load(&closed, true, false);
   expect("the adapter was opened in a field that is taken back", s_num_open, 0);
   open_usb();
   request(EVENTS, 0x200);
   request(PACKETS, 0x200);
   run_title();
   save(&opened, true);
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
   s_usb->ops->close(s_usb, 0);
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
   expect("the adapter is closed in a field that is taken back", s_is_open, 1);
   load(&opened, true, false);
   run_title();
   expect("the adapter was opened again", s_num_open, 1);
   load(&closed, false, false);
   expect("the adapter is open after a state of when it was not", s_is_open, 0);
   load(&opened, false, true);
   expect("the adapter is not open after a state of when it was", s_is_open, 1);
   session_end();
}

/* What was sent late in one is not given up at once where a state goes back to long before, and the
 * commands of the vendor's are answered after it */
static void check_back(void)
{
   static saved_t state;
   uint32_t i;
   session_start();
   s_has_packets = false;
   open_usb();
   request(EVENTS, 0x200);
   request(PACKETS, 0x200);
   send_command(PATCH_OPCODE, 0);
   send_command(PATCH_OPCODE, 0);
   s_title.num_patches           = 2;
   s_timing.globals.global_timer = 0;
   save(&state, false);
   s_usb->ops->close(s_usb, 0);
   session_end();

   session_start();
   s_has_packets = false;
   load(&state, false, false);
   for (i = 0; i < 40; i++)
   {
      s_usb->ops->update(s_usb);
      if (!s_title.sizes[EVENTS])
         continue;
      s_title.sizes[EVENTS] = 0;
      take_event(s_ram + data_of(EVENTS));
      request(EVENTS, 0x200);
   }
   expect("commands of the vendor's without an answer in another session", s_title.num_patches, 0);
   session_end();
}

int main(int argc, char **argv)
{
   int num_ahead;
   s_seed                  = (argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 1) * 7919u + 1u;
   s_kernel.memory         = &s_memory;
   s_kernel.timing         = &s_timing;
   s_timers.cpu_core_clock = 729000000u;
   s_timing.is_global_timer_sane = true;
   s_lock                  = slock_new();
   for (num_ahead = 0; num_ahead < 4; num_ahead++)
      check_ahead(num_ahead);
   check_open();
   check_back();
   slock_free(s_lock);
   return s_failures != 0;
}
