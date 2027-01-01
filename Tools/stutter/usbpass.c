/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A USB device that is passed through (Core/IOS/USB/LibusbDevice.c), on a libusb of its own whose
 * device numbers what is read from it: a title that reads on is to get each number once and in
 * order, whatever is run ahead and taken back, and goes on from a savestate in another session.
 *
 *    usbpass [seed]    exits 1 with a FAIL line for each that does not hold */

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
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/LibusbDevice.h"
#include "Core/IOS/USB/UsbLibrary.h"
#include "Core/IOS/USB/UsbTransfer.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define RAM_SIZE 0x4000u
#define AT_SIZES 0x3000u
#define STATE_SIZE 0x4000u
#define NUM_READS 3 /* under way at a time, on each endpoint */
#define INTERRUPT_IN 0x81
#define ISOCHRONOUS_IN 0x82
#define MAX_REPLIES 1024

static uint8_t s_ram[RAM_SIZE];
static struct memory_manager s_memory;
static struct system_timers s_timers;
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

static void fail(const char *what, uint32_t is, uint32_t expected)
{
   if (s_failures++ < 20)
      printf("FAIL: %s: %u, not %u\n", what, (unsigned)is, (unsigned)expected);
}

/* ---- libusb, with one device. Its thread ends transfers in the order they were submitted in. */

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

static slock_t *s_lock; /* what follows, and the replies */
static pending_t *s_pending;
static uint32_t s_next_number[256]; /* by endpoint */
static uint32_t s_num_written;      /* by titles */
static int s_num_instrument;        /* how often an instrument was told to send its input */
static uint8_t s_alt[2];
static int s_config;
static bool s_is_open;
static bool s_is_running;
static int s_num_transfers; /* there are */
static sthread_t *s_thread;
static struct libusb_device_handle s_handle;
static int s_device; /* its address is what there is of it */

static const struct libusb_endpoint_descriptor s_endpoints[2] = {
   { 7, 5, INTERRUPT_IN, 3, 32, 1, 0, 0, NULL, 0 },
   { 7, 5, ISOCHRONOUS_IN, 1, 32, 1, 0, 0, NULL, 0 }
};
static const struct libusb_interface_descriptor s_settings[2] = {
   { 9, 4, 0, 0, 2, 3, 0, 0, 0, s_endpoints, NULL, 0 },
   { 9, 4, 0, 1, 2, 3, 0, 0, 0, s_endpoints, NULL, 0 }
};
static const struct libusb_interface s_interfaces[2] = { { s_settings, 2 }, { s_settings, 2 } };

int LIBUSB_CALL libusb_open(libusb_device *device, libusb_device_handle **handle)
{
   (void)device;
   s_is_open = true;
   *handle   = &s_handle;
   return 0;
}

void LIBUSB_CALL libusb_close(libusb_device_handle *handle)
{
   (void)handle;
   slock_lock(s_lock);
   s_is_open = false;
   while (s_pending)
   {
      pending_t *const first = s_pending;
      s_pending              = first->next;
      free(first);
   }
   slock_unlock(s_lock);
}

libusb_device *LIBUSB_CALL libusb_ref_device(libusb_device *device)
{
   return device;
}

void LIBUSB_CALL libusb_unref_device(libusb_device *device)
{
   (void)device;
}

int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *device,
      struct libusb_device_descriptor *descriptor)
{
   (void)device;
   memset(descriptor, 0, sizeof(*descriptor));
   descriptor->idVendor           = 0x12ba;
   descriptor->idProduct          = 0x2330;
   descriptor->bNumConfigurations = 1;
   return 0;
}

int LIBUSB_CALL libusb_get_config_descriptor(libusb_device *device, uint8_t index,
      struct libusb_config_descriptor **config)
{
   struct libusb_config_descriptor *const made =
      (struct libusb_config_descriptor*)calloc(1, sizeof(*made));
   (void)device;
   (void)index;
   made->bNumInterfaces      = 2;
   made->bConfigurationValue = 1;
   made->interface           = s_interfaces;
   *config                   = made;
   return 0;
}

void LIBUSB_CALL libusb_free_config_descriptor(struct libusb_config_descriptor *config)
{
   free(config);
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

int LIBUSB_CALL libusb_get_configuration(libusb_device_handle *handle, int *config)
{
   (void)handle;
   *config = s_config;
   return 0;
}

int LIBUSB_CALL libusb_set_configuration(libusb_device_handle *handle, int config)
{
   (void)handle;
   s_config = config;
   return 0;
}

int LIBUSB_CALL libusb_set_interface_alt_setting(libusb_device_handle *handle, int number,
      int alt_setting)
{
   (void)handle;
   if (number >= 2 || alt_setting >= 2)
      return LIBUSB_ERROR_NOT_FOUND;
   s_alt[number] = (uint8_t)alt_setting;
   return 0;
}

const char *LIBUSB_CALL libusb_error_name(int error)
{
   (void)error;
   return "";
}

const char *LIBUSB_CALL libusb_strerror(int error)
{
   (void)error;
   return "";
}

const char *usb_library_error_name(int error)
{
   return libusb_error_name(error);
}

const char *usb_library_error_text(int error)
{
   return libusb_strerror(error);
}

struct libusb_transfer *LIBUSB_CALL libusb_alloc_transfer(int num_packets)
{
   slock_lock(s_lock);
   s_num_transfers++;
   slock_unlock(s_lock);
   return (struct libusb_transfer*)calloc(1, sizeof(struct libusb_transfer)
         + (size_t)num_packets * sizeof(struct libusb_iso_packet_descriptor));
}

void LIBUSB_CALL libusb_free_transfer(struct libusb_transfer *transfer)
{
   if (!transfer)
      return;
   slock_lock(s_lock);
   s_num_transfers--;
   slock_unlock(s_lock);
   if (transfer->flags & LIBUSB_TRANSFER_FREE_BUFFER)
      free(transfer->buffer);
   free(transfer);
}

int LIBUSB_CALL libusb_submit_transfer(struct libusb_transfer *transfer)
{
   pending_t *const item = (pending_t*)calloc(1, sizeof(*item));
   pending_t **last      = &s_pending;
   item->transfer        = transfer;
   slock_lock(s_lock);
   if (!s_is_open)
      fail("a transfer to a closed device", 1, 0);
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

/* What the device does for one */
static void do_transfer(struct libusb_transfer *transfer)
{
   int i;
   transfer->actual_length = transfer->length;
   if (transfer->type == LIBUSB_TRANSFER_TYPE_CONTROL)
   {
      s_num_written    += transfer->length == LIBUSB_CONTROL_SETUP_SIZE + 8;
      s_num_instrument += transfer->length == LIBUSB_CONTROL_SETUP_SIZE + 40;
      return;
   }
   if (transfer->type == LIBUSB_TRANSFER_TYPE_INTERRUPT)
   {
      common_write_be32(transfer->buffer, s_next_number[transfer->endpoint]++);
      return;
   }
   for (i = 0; i < transfer->num_iso_packets; i++)
   {
      transfer->iso_packet_desc[i].actual_length = 4;
      common_write_be32(transfer->buffer + i * 32, s_next_number[transfer->endpoint]++);
   }
}

static void run_device(void *user)
{
   uint32_t turn = 1;
   (void)user;
   for (;;)
   {
      pending_t *item;
      turn = turn * 1103515245u + 12345u;
      if (turn >> 16 & 1)
         retro_sleep(0);
      slock_lock(s_lock);
      if (!s_is_running)
      {
         slock_unlock(s_lock);
         return;
      }
      item = s_pending;
      if (item)
      {
         struct libusb_transfer *const transfer = item->transfer;
         const int frees                        = transfer->flags & LIBUSB_TRANSFER_FREE_TRANSFER;
         s_pending                              = item->next;
         transfer->status = item->is_cancelled ? LIBUSB_TRANSFER_CANCELLED
                                               : LIBUSB_TRANSFER_COMPLETED;
         if (!item->is_cancelled)
            do_transfer(transfer);
         slock_unlock(s_lock);
         free(item);
         if (transfer->callback)
            transfer->callback(transfer);
         if (frees)
            libusb_free_transfer(transfer);
         continue;
      }
      slock_unlock(s_lock);
      retro_sleep(0);
   }
}

/* ---- The core around it */

retro_atomic_int_t libretro_field_is_taken_back;
retro_atomic_64_t common_config_version = { 1 };
config_bool_t MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII;

bool config_reread_bool(config_bool_t *setting)
{
   (void)setting;
   return true;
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

struct system_timers *core_system_timers(core_system_t *system)
{
   (void)system;
   return &s_timers;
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

void mem_copy_from_emu(const memory_manager_t *mem, void *data, uint32_t address, size_t size)
{
   (void)mem;
   if (is_ram(address, size))
      memcpy(data, s_ram + address, size);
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

/* The events there are, which states have */
typedef struct answer
{
   uint32_t address; /* of the request, here its number */
   int32_t value;
} answer_t;

static answer_t s_answers[MAX_REPLIES];
static uint32_t s_num_answers;

void ios_kernel_reply_in(ios_kernel_t *ios, const ios_request_t *request, int32_t value,
      int64_t cycles, ct_from_t from)
{
   (void)cycles;
   (void)from;
   slock_lock(s_lock);
   if (ios != &s_kernel)
      fail("a reply to another kernel", 1, 0);
   if (s_num_answers < MAX_REPLIES)
   {
      s_answers[s_num_answers].address = request->address;
      s_answers[s_num_answers].value   = value;
      s_num_answers++;
   }
   slock_unlock(s_lock);
}

void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value)
{
   ios_kernel_reply_in(ios, request, value, 0, CT_FROM_CPU);
}

/* ---- The title: reads on from both endpoints, and writes now and then. Request 0 to NUM_READS - 1
 * are for interrupts, those after them isochronous, and one more writes. */

#define WRITE_REQUEST (2 * NUM_READS)

typedef struct title
{
   uint32_t expected[2]; /* the next numbers */
   uint32_t num_gaps[2];  /* how often they can go on from elsewhere */
   bool is_under_way[WRITE_REQUEST + 1];
   uint32_t num_read;
   uint32_t num_written;
} title_t;

static title_t s_title;
static usb_device_t *s_usb;

static void start_request(uint32_t number)
{
   usb_transfer_t transfer;
   uint32_t i;
   memset(&transfer, 0, sizeof(transfer));
   transfer.kernel          = &s_kernel;
   transfer.request.address = number;
   transfer.address         = number * 0x100;
   transfer.length          = 32;
   if (number == WRITE_REQUEST)
   {
      transfer.kind         = USB_CONTROL_TRANSFER;
      transfer.request_type = 0x21;
      transfer.request_code = 0x09;
      transfer.length       = 8;
      s_title.num_written++;
   }
   else if (number < NUM_READS)
   {
      transfer.kind     = USB_INTERRUPT_TRANSFER;
      transfer.endpoint = INTERRUPT_IN;
   }
   else
   {
      transfer.kind         = USB_ISOCHRONOUS_TRANSFER;
      transfer.endpoint     = ISOCHRONOUS_IN;
      transfer.num_packets  = 4;
      transfer.length       = 4 * 32;
      transfer.packet_sizes = AT_SIZES + number * 16;
      for (i = 0; i < 4; i++)
         common_write_be16(s_ram + transfer.packet_sizes + i * 2, 32);
   }
   memset(s_ram + transfer.address, 0xee, number == WRITE_REQUEST ? 8 : 128);
   s_title.is_under_way[number] = true;
   if (usb_device_submit(s_usb, &transfer) != 0)
      fail("a transfer was refused, request", number, 99);
}

static void expect_number(uint32_t which, uint32_t address)
{
   const uint32_t number = common_read_be32(s_ram + address);
   if (number != s_title.expected[which] && s_title.num_gaps[which])
      s_title.num_gaps[which]--;
   else if (number != s_title.expected[which])
      fail(which ? "isochronous data" : "interrupt data", number, s_title.expected[which]);
   s_title.expected[which] = number + 1;
   s_title.num_read++;
}

static void run_title(void)
{
   uint32_t turns = any() % 4;
   do
   {
      answer_t answer;
      bool has_answer;
      uint32_t i;
      slock_lock(s_lock);
      has_answer = s_num_answers != 0;
      if (has_answer)
      {
         answer = s_answers[0];
         s_num_answers--;
         memmove(s_answers, s_answers + 1, s_num_answers * sizeof(answer));
      }
      slock_unlock(s_lock);
      if (!has_answer)
      {
         if (any() % 4 == 0)
            retro_sleep(1);
         continue;
      }
      turns++;
      if (!s_title.is_under_way[answer.address])
         fail("a second reply to request", answer.address, 99);
      s_title.is_under_way[answer.address] = false;
      if (answer.address < NUM_READS)
      {
         if (answer.value != 32)
            fail("the size of an interrupt", (uint32_t)answer.value, 32);
         expect_number(0, answer.address * 0x100);
      }
      else if (answer.address < WRITE_REQUEST)
      {
         for (i = 0; i < 4; i++)
         {
            if (common_read_be16(s_ram + AT_SIZES + answer.address * 16 + i * 2) != 4)
               fail("the size of a packet", 0, 4);
            expect_number(1, answer.address * 0x100 + i * 32);
         }
      }
      if (answer.address != WRITE_REQUEST)
         start_request(answer.address);
   } while (turns-- && any() % 16);
   if (!s_title.is_under_way[WRITE_REQUEST] && any() % 8 == 0)
      start_request(WRITE_REQUEST);
}

/* ---- Sessions and states */

typedef struct saved
{
   uint8_t bytes[STATE_SIZE];
   uint8_t ram[RAM_SIZE];
   answer_t answers[MAX_REPLIES];
   uint32_t num_answers;
   title_t title;
} saved_t;

static void do_registers(uint8_t *bytes, enum pointer_wrap_mode mode, bool is_rewound)
{
   uint8_t *at = bytes;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, STATE_SIZE, mode);
   s_usb->ops->do_registers(s_usb, &p, &s_kernel, is_rewound);
}

static void save(saved_t *state, bool is_rewound)
{
   s_usb->ops->hold(s_usb);
   memcpy(state->ram, s_ram, RAM_SIZE);
   memcpy(state->answers, s_answers, sizeof(s_answers));
   state->num_answers = s_num_answers;
   state->title       = s_title;
   do_registers(state->bytes, POINTER_WRAP_WRITE, is_rewound);
   s_usb->ops->release(s_usb);
}

static void load(saved_t *state, bool is_rewound)
{
   s_usb->ops->hold(s_usb);
   memcpy(s_ram, state->ram, RAM_SIZE);
   memcpy(s_answers, state->answers, sizeof(s_answers));
   s_num_answers = state->num_answers;
   s_title       = state->title;
   do_registers(state->bytes, POINTER_WRAP_READ, is_rewound);
   s_usb->ops->release(s_usb);
}

static void session_start(void)
{
   memset(s_ram, 0, sizeof(s_ram));
   memset(s_next_number, 0, sizeof(s_next_number));
   memset(s_alt, 0, sizeof(s_alt));
   memset(&s_title, 0, sizeof(s_title));
   s_num_transfers  = 0; /* those a closed device had are not ended */
   s_num_answers    = 0;
   s_num_instrument = 0;
   s_num_written    = 0;
   s_config         = 1;
   s_is_running     = true;
   s_usb            = passthrough_device_new((libusb_device*)&s_device, 1);
   s_thread         = sthread_create(run_device, NULL);
}

static void session_end(void)
{
   usb_device_release(s_usb);
   slock_lock(s_lock);
   s_is_running = false;
   slock_unlock(s_lock);
   sthread_join(s_thread);
}

static void start_reading(void)
{
   uint32_t i;
   if (!usb_device_attach(s_usb))
      fail("not attached", 0, 1);
   for (i = 0; i < WRITE_REQUEST; i++)
      start_request(i);
}

static void check_ahead(int num_ahead)
{
   static saved_t state;
   int frame, i;
   session_start();
   start_reading();
   for (frame = 0; frame < 400; frame++)
   {
      run_title();
      if (!num_ahead)
         continue;
      save(&state, true);
      retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
      for (i = 0; i < num_ahead; i++)
         run_title();
      retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
      load(&state, true);
      /* and now and then once more from there */
      if (any() % 8 == 0)
      {
         retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
         run_title();
         retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
         load(&state, true);
      }
   }
   retro_sleep(20);
   slock_lock(s_lock);
   if (s_num_written != s_title.num_written)
      fail("what was written", s_num_written, s_title.num_written);
   slock_unlock(s_lock);
   if (s_title.num_read < 200)
      fail("too little was read", s_title.num_read, 200);
   session_end();
}

/* Reads are cancelled in a frame that is taken back: they go on. One that ended before its turn to
 * be cancelled has an earlier number than those before it, which are started anew. */
static void check_cancelled(void)
{
   static saved_t state;
   int frame, i;
   session_start();
   start_reading();
   s_title.num_gaps[0] = 0xffffffffu;
   for (frame = 0; frame < 40; frame++)
   {
      run_title();
      save(&state, true);
      usb_device_cancel(s_usb, INTERRUPT_IN);
      if (frame & 1)
         retro_sleep(1);
      load(&state, true);
   }
   for (i = 0; i < 40; i++)
   {
      run_title();
      retro_sleep(1);
   }
   for (i = 0; i < NUM_READS; i++)
   {
      if (!s_title.is_under_way[i])
         fail("a read does not go on", i, 99);
   }
   if (s_title.num_read < 100)
      fail("too little is read after reads were cancelled", s_title.num_read, 100);
   session_end();
}

static void expect(const char *what, uint32_t is, uint32_t expected)
{
   if (is != expected)
      fail(what, is, expected);
}

static void check_sessions(void)
{
   static saved_t state;
   uint32_t i, num_read;

   session_start();
   start_reading();
   usb_device_attach_interface(s_usb, 1);
   usb_device_set_alt_setting(s_usb, 1);
   s_usb->hid_alt_settings[1] = 1;
   for (i = 0; i < 100; i++)
      run_title();
   if (!s_title.is_under_way[WRITE_REQUEST])
      start_request(WRITE_REQUEST);
   for (i = 0; i < 20; i++)
      run_title();
   save(&state, false);
   for (i = 0; i < 20; i++)
      run_title();

   /* in the same one, where the device is further */
   usb_device_set_alt_setting(s_usb, 0);
   load(&state, false);
   expect("the alternate setting", s_alt[1], 1);
   num_read            = s_title.num_read;
   s_title.num_gaps[0] = 1;
   s_title.num_gaps[1] = 1;
   for (i = 0; i < 100; i++)
   {
      run_title();
      retro_sleep(1);
   }
   if (s_title.num_read == num_read)
      fail("nothing is read after a state is loaded", 0, 1);
   session_end();

   /* and in another */
   session_start();
   load(&state, false);
   expect("the alternate setting in another session", s_alt[1], 1);
   expect("the one of the other interface", s_alt[0], 0);
   expect("that of /dev/usb/hid", s_usb->hid_alt_settings[1], 1);
   expect("the active interface", s_usb->interface_number, 1);
   num_read            = s_title.num_read;
   s_title.num_gaps[0] = 1;
   s_title.num_gaps[1] = 1;
   for (i = 0; i < 100; i++)
   {
      run_title();
      retro_sleep(1);
   }
   if (s_title.num_read < num_read + 20)
      fail("too little is read in another session", s_title.num_read - num_read, 20);
   slock_lock(s_lock);
   if (!s_num_instrument)
      fail("an instrument sends no input in another session", 0, 1);
   slock_unlock(s_lock);

   /* one that has none of it: nothing is replied to */
   s_usb->ops->hold(s_usb);
   s_num_answers = 0;
   s_usb->ops->resume(s_usb);
   s_usb->ops->release(s_usb);
   retro_sleep(20);
   slock_lock(s_lock);
   expect("replies after an earlier state", s_num_answers, 0);
   expect("transfers after an earlier state", (uint32_t)s_num_transfers, 0);
   slock_unlock(s_lock);
   session_end();
}

int main(int argc, char **argv)
{
   int num_ahead;
   s_seed                  = (argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 1) * 7919u + 1u;
   s_kernel.memory         = &s_memory;
   s_timers.cpu_core_clock = 729000000u;
   s_lock                  = slock_new();
   for (num_ahead = 0; num_ahead < 4; num_ahead++)
      check_ahead(num_ahead);
   check_sessions();
   check_cancelled();
   slock_free(s_lock);
   return s_failures != 0;
}
