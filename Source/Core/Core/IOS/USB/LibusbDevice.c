/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/LibusbDevice.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <libusb.h>

#include "Common/CallGate.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/IOS/USB/UsbLibrary.h"
#include "DolphinLibretro/Common/GlobalsC.h"

/* libusb's descriptors begin as those a title has, and are lent as them */
typedef char config_descriptor_check[offsetof(struct libusb_config_descriptor, MaxPower)
      == offsetof(usb_config_descriptor_t, max_power) ? 1 : -1];
typedef char interface_descriptor_check[offsetof(struct libusb_interface_descriptor, iInterface)
      == offsetof(usb_interface_descriptor_t, name) ? 1 : -1];
typedef char endpoint_descriptor_check[offsetof(struct libusb_endpoint_descriptor, bRefresh)
      == offsetof(usb_endpoint_descriptor_t, padding) ? 1 : -1];
typedef char device_descriptor_check[sizeof(struct libusb_device_descriptor)
      == sizeof(usb_device_descriptor_t) ? 1 : -1];

/* The one that is used when nothing else is asked for */
#define DEFAULT_CONFIG 0

/* How many transfers can be under way */
#define MAX_IN_FLIGHT 256

/* How many a state has of them */
#define MAX_SAVED 64
/* How many that ended are kept where states are gone back to in play: more than there are in a few
 * fields */
#define MAX_ENDED 256

/* One of them, with its data. The emulation thread starts and cancels them, and they end on
 * libusb's thread, which takes them out of their slots, or while they are held leaves that to the
 * other. */
typedef struct in_flight
{
   struct passthrough *device;
   struct libusb_transfer *work;
   uint32_t slot;
   uint32_t serial; /* which it is, as states say */
   uint32_t order;  /* its first, which it ends and is read by */
   retro_atomic_int_t has_ended; /* and is still in its slot */
   /* The emulation thread's, for libusb's only while it is not held */
   enum
   {
      IS_WANTED,
      IS_SPARE, /* a read that was taken back with its frame, for the next one like it */
      IS_DROPPED /* there is no title for it */
   } use;
   bool is_cancelled;
   usb_transfer_t transfer;
   uint8_t data[1]; /* of the size of the transfer */
} in_flight_t;

typedef struct passthrough
{
   usb_device_t base;
   struct libusb_device *device;
   struct libusb_device_handle *handle; /* NULL until it is attached */
   /* One of each configuration, NULL where it could not be read */
   struct libusb_config_descriptor **configs;
   uint8_t num_configs;
   bool wants_instrument_input;

   retro_atomic_ptr_t in_flight[MAX_IN_FLIGHT];
   /* What ends waits until those being cancelled are */
   call_gate_t cancelling;
   uint8_t used_endpoints[256 / 8]; /* those there ever was a transfer for, a bit each */

   /* What a title made it, for states: 0 for the configuration where it was not told */
   uint8_t config;
   uint8_t alt_settings[USB_MAX_INTERFACES];
   bool has_instrument_input;

   /* States. Ends that come while it is held, and those of spare ones, stay in their slots. Others
    * are in the gate. */
   retro_atomic_int_t held; /* how many times, and by HELD_END how many ends came since */
   call_gate_t ending;
   uint32_t next_serial;
   /* The last ones that ended, each to be had again by a state from before that. libusb's thread's,
    * and the emulation thread's while it is held. */
   bool keeps_ended;
   in_flight_t *ended[MAX_ENDED];
   uint32_t num_ended;
} passthrough_t;

#define HELD_END 0x100

/* One of them in a state */
typedef struct saved_transfer
{
   uint32_t serial;
   ios_request_t request;
   uint32_t address;
   uint32_t length;
   uint32_t packet_sizes;
   uint16_t value;
   uint16_t index;
   uint8_t kind;
   uint8_t request_type;
   uint8_t request_code;
   uint8_t is_string;
   uint8_t endpoint;
   uint8_t num_packets;
   uint8_t padding[2];
} saved_transfer_t;

typedef char saved_transfer_size_check[sizeof(saved_transfer_t) == 40 ? 1 : -1];

static void log_error(const passthrough_t *device, const char *what, int error)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "[%04x:%04x] Failed to %s: %s (%s)", (unsigned)device->base.descriptor.vid,
         (unsigned)device->base.descriptor.pid, what, usb_library_error_text(error),
         usb_library_error_name(error));
}

/* Descriptors */

static const struct libusb_config_descriptor *config_at(const usb_device_t *base, uint32_t config)
{
   const passthrough_t *const device = (const passthrough_t*)base;
   return config < device->num_configs ? device->configs[config] : NULL;
}

static const usb_config_descriptor_t *passthrough_config(const usb_device_t *base,
      uint32_t index)
{
   const passthrough_t *const device = (const passthrough_t*)base;
   uint32_t i;
   for (i = 0; i < device->num_configs; i++)
   {
      if (device->configs[i] && index-- == 0)
         return (const usb_config_descriptor_t*)device->configs[i];
   }
   return NULL;
}

static const usb_interface_descriptor_t *passthrough_interface(const usb_device_t *base,
      uint32_t config, uint32_t index)
{
   const struct libusb_config_descriptor *const descriptor = config_at(base, config);
   uint32_t i;
   for (i = 0; descriptor && i < descriptor->bNumInterfaces; i++)
   {
      const struct libusb_interface *const settings = &descriptor->interface[i];
      const uint32_t count                          = (uint32_t)settings->num_altsetting;
      if (index < count)
         return (const usb_interface_descriptor_t*)&settings->altsetting[index];
      index -= count;
   }
   return NULL;
}

static const usb_endpoint_descriptor_t *passthrough_endpoint(const usb_device_t *base,
      uint32_t config, uint8_t interface_number, uint8_t alt_setting, uint32_t index)
{
   const struct libusb_config_descriptor *const descriptor = config_at(base, config);
   const struct libusb_interface *settings;

   if (!descriptor || interface_number >= descriptor->bNumInterfaces)
      return NULL;
   settings = &descriptor->interface[interface_number];
   if (alt_setting >= settings->num_altsetting
         || index >= settings->altsetting[alt_setting].bNumEndpoints)
      return NULL;
   return (const usb_endpoint_descriptor_t*)&settings->altsetting[alt_setting].endpoint[index];
}

static uint8_t passthrough_num_alt_settings(const usb_device_t *base, uint8_t interface_number)
{
   const struct libusb_config_descriptor *const descriptor = config_at(base, DEFAULT_CONFIG);
   if (!descriptor || interface_number >= descriptor->bNumInterfaces)
      return 0;
   return (uint8_t)descriptor->interface[interface_number].num_altsetting;
}

/* The device */

static int claim_interface(const passthrough_t *device, int number)
{
   /* On macOS this fails without root or an entitlement. Those who have GCAdapterDriver have
    * nothing to detach. */
#ifndef __APPLE__
   const int error = libusb_detach_kernel_driver(device->handle, number);
   if (error < LIBUSB_SUCCESS && error != LIBUSB_ERROR_NOT_FOUND
         && error != LIBUSB_ERROR_NOT_SUPPORTED)
   {
      log_error(device, "detach the kernel driver", error);
      return error;
   }
#endif
   return libusb_claim_interface(device->handle, number);
}

static int claim_all(const passthrough_t *device, uint32_t config)
{
   const struct libusb_config_descriptor *const descriptor = config_at(&device->base, config);
   int error = LIBUSB_ERROR_NOT_FOUND;
   int i;

   for (i = 0; descriptor && i < descriptor->bNumInterfaces; i++)
   {
      error = claim_interface(device, i);
      if (error < LIBUSB_SUCCESS)
         break;
   }
   if (error < LIBUSB_SUCCESS)
      log_error(device, "claim all interfaces", error);
   return error;
}

/* The index of the configuration it is in, or how many there are when that is none of them */
static uint32_t current_config(const passthrough_t *device)
{
   uint32_t i = 0;
   int value;

   if (libusb_get_configuration(device->handle, &value) < LIBUSB_SUCCESS)
      return device->num_configs;
   while (i < device->num_configs
         && (!device->configs[i] || device->configs[i]->bConfigurationValue != value))
      i++;
   return i;
}

static void release_all(const passthrough_t *device)
{
   const struct libusb_config_descriptor *const descriptor =
         config_at(&device->base, current_config(device));
   int i;

   for (i = 0; descriptor && i < descriptor->bNumInterfaces; i++)
   {
      const int error = libusb_release_interface(device->handle, i);
      if (error >= LIBUSB_SUCCESS)
         continue;
      if (error != LIBUSB_ERROR_NO_DEVICE && error != LIBUSB_ERROR_NOT_FOUND)
         log_error(device, "release all interfaces", error);
      return;
   }
}

static bool passthrough_attach(usb_device_t *base)
{
   passthrough_t *const device = (passthrough_t*)base;

   if (!device->handle)
   {
      const int error = libusb_open(device->device, &device->handle);
      if (error != LIBUSB_SUCCESS)
      {
         log_error(device, "open", error);
         device->handle = NULL;
         return false;
      }
   }
   return claim_all(device, DEFAULT_CONFIG) >= LIBUSB_SUCCESS;
}

static int set_alt_setting(passthrough_t *device, uint8_t number, uint8_t alt_setting)
{
   const int error = libusb_set_interface_alt_setting(device->handle, number, alt_setting);
   if (error == LIBUSB_SUCCESS && number < USB_MAX_INTERFACES)
      device->alt_settings[number] = alt_setting;
   return error;
}

/* Such a field reads from the device and does nothing else with it */
static bool is_taken_back(void)
{
   return retro_atomic_load_acquire_int(&libretro_field_is_taken_back) != 0;
}

static int passthrough_set_alt_setting(usb_device_t *base, uint8_t alt_setting)
{
   if (!base->is_attached)
      return LIBUSB_ERROR_NOT_FOUND;
   if (is_taken_back())
      return LIBUSB_SUCCESS;
   return set_alt_setting((passthrough_t*)base, base->interface_number, alt_setting);
}

static int set_config(passthrough_t *device, uint8_t value)
{
   int error;
   release_all(device);
   error = libusb_set_configuration(device->handle, value);
   /* Of the one before when it was refused */
   claim_all(device, current_config(device));
   if (error == LIBUSB_SUCCESS)
   {
      device->config = value;
      memset(device->alt_settings, 0, sizeof(device->alt_settings));
   }
   return error;
}

/* Transfers */

static in_flight_t *item_at(passthrough_t *device, uint32_t slot)
{
   return (in_flight_t*)retro_atomic_load_acquire_ptr(&device->in_flight[slot]);
}

/* What the device sent goes to the title: the reply */
static int32_t finish_transfer(const in_flight_t *item)
{
   const struct libusb_transfer *const work = item->work;
   const usb_transfer_t *const transfer     = &item->transfer;
   uint32_t offset                          = 0;
   uint32_t i;

   switch (transfer->kind)
   {
      case USB_CONTROL_TRANSFER:
         if (transfer->request_type & USB_ENDPOINT_IN)
            usb_transfer_fill(transfer, item->data + LIBUSB_CONTROL_SETUP_SIZE,
                  (size_t)work->actual_length);
         /* All of it, with the setup packet */
         return work->length;
      case USB_ISOCHRONOUS_TRANSFER:
         for (i = 0; i < transfer->num_packets; i++)
         {
            const struct libusb_iso_packet_descriptor *const packet = &work->iso_packet_desc[i];
            if (transfer->endpoint & USB_ENDPOINT_IN)
               mem_copy_to_emu(transfer->kernel->memory, transfer->address + offset,
                     item->data + offset, packet->actual_length);
            offset += packet->length;
            usb_transfer_set_packet_size(transfer, i, (uint16_t)packet->actual_length);
         }
         /* Never how much it was, which is taken for an error */
         return IPC_SUCCESS;
      default:
         if (transfer->endpoint & USB_ENDPOINT_IN)
            usb_transfer_fill(transfer, item->data, (size_t)work->actual_length);
         return work->actual_length;
   }
}

static void free_transfer(in_flight_t *item)
{
   libusb_free_transfer(item->work);
   free(item);
}

/* The reply */
static void reply(const in_flight_t *item)
{
   const passthrough_t *const device        = item->device;
   const struct libusb_transfer *const work = item->work;
   int32_t result;

   if (work->status == LIBUSB_TRANSFER_COMPLETED)
   {
      result = finish_transfer(item);
   }
   else if (work->status == LIBUSB_TRANSFER_NO_DEVICE)
   {
      result = IPC_ENOENT;
   }
   else
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "[%04x:%04x] Transfer (endpoint %#04x) failed with status %d",
            (unsigned)device->base.descriptor.vid, (unsigned)device->base.descriptor.pid,
            (unsigned)work->endpoint, (int)work->status);
      result = work->status == LIBUSB_TRANSFER_STALL ? -7004 : -5;
   }
   usb_transfer_complete(&item->transfer, result);
}

/* One that is out of its slot */
static void end_transfer(passthrough_t *device, in_flight_t *item)
{
   in_flight_t **const place = &device->ended[device->num_ended % MAX_ENDED];

   if (item->use == IS_WANTED)
      reply(item);
   if (item->use != IS_WANTED || !device->keeps_ended)
   {
      free_transfer(item);
      return;
   }
   if (*place)
      free_transfer(*place);
   *place = item;
   device->num_ended++;
}

/* On libusb's thread */
static void LIBUSB_CALL transfer_ended(struct libusb_transfer *work)
{
   in_flight_t *const item     = (in_flight_t*)work->user_data;
   passthrough_t *const device = item->device;
   call_gate_frame_t frame;
   bool stays;
   int held;

   call_gate_enter(&device->ending, &frame);
   do
   {
      held = retro_atomic_load_seq_cst_int(&device->held);
   } while (held && !retro_atomic_cas_int(&device->held, held, held + HELD_END));
   /* What it is for can change while it is held only */
   stays = held || item->use == IS_SPARE;
   if (stays)
   {
      retro_atomic_store_release_int(&item->has_ended, 1);
   }
   else
   {
      retro_atomic_store_release_ptr(&device->in_flight[item->slot], NULL);
      call_gate_drain(&device->cancelling);
      end_transfer(device, item);
   }
   call_gate_exit(&device->ending, &frame);
}

/* No transfer ends in between, but in its slot */
static void hold(passthrough_t *device)
{
   retro_atomic_fetch_add_seq_cst_int(&device->held, 1);
   call_gate_drain(&device->ending);
}

/* The one that was started first of those that ended in their slots and are not to stay there, as
 * spare ones that read something are */
static in_flight_t *first_ended(passthrough_t *device)
{
   in_flight_t *first = NULL;
   in_flight_t *seen;
   uint32_t i;
   /* They go on ending meanwhile, an earlier one behind the look before a later one in front of it,
    * so that it takes another look */
   do
   {
      seen = first;
      for (i = 0; i < MAX_IN_FLIGHT; i++)
      {
         in_flight_t *const item = item_at(device, i);
         if (item && retro_atomic_load_acquire_int(&item->has_ended)
               && (item->use != IS_SPARE || item->work->status != LIBUSB_TRANSFER_COMPLETED)
               && (!first || (int32_t)(item->order - first->order) < 0))
            first = item;
      }
   } while (first != seen);
   return first;
}

static void release(passthrough_t *device)
{
   int held;

   if (retro_atomic_load_acquire_int(&device->held) % HELD_END > 1)
   {
      retro_atomic_fetch_add_seq_cst_int(&device->held, -1);
      return;
   }
   /* Until none came after the last look, so that none that ends later is replied to before */
   do
   {
      in_flight_t *item;
      held = retro_atomic_load_seq_cst_int(&device->held);
      call_gate_drain(&device->ending);
      while ((item = first_ended(device)) != NULL)
      {
         retro_atomic_store_release_ptr(&device->in_flight[item->slot], NULL);
         end_transfer(device, item);
      }
   } while (!retro_atomic_cas_int(&device->held, held, 0));
}

static void drop(in_flight_t *item)
{
   if (item->use == IS_DROPPED)
      return;
   item->use = IS_DROPPED;
   libusb_cancel_transfer(item->work);
}

/* The title wants no more of an endpoint */
static void drop_spare(passthrough_t *device, uint8_t endpoint)
{
   uint32_t i;
   hold(device);
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (item && item->use == IS_SPARE && item->transfer.endpoint == endpoint)
         drop(item);
   }
   release(device);
}

static int passthrough_cancel(usb_device_t *base, uint8_t endpoint)
{
   passthrough_t *const device = (passthrough_t*)base;
   call_gate_frame_t frame;
   uint32_t i;

   if (!(device->used_endpoints[endpoint / 8] & 1 << endpoint % 8))
      return IPC_ENOENT;
   if (is_taken_back())
      return IPC_SUCCESS;
   if (device->keeps_ended)
      drop_spare(device, endpoint);
   call_gate_enter(&device->cancelling, &frame);
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (!item || item->transfer.endpoint != endpoint)
         continue;
      item->is_cancelled = true;
      libusb_cancel_transfer(item->work);
   }
   call_gate_exit(&device->cancelling, &frame);
   return IPC_SUCCESS;
}

/* In a free slot; false when there is none */
static bool enter_flight(passthrough_t *device, in_flight_t *item)
{
   uint32_t i;
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      if (retro_atomic_load_acquire_ptr(&device->in_flight[i]))
         continue;
      item->slot = i;
      retro_atomic_store_release_ptr(&device->in_flight[i], item);
      return true;
   }
   return false;
}

/* Whether the data has all that its packets are to have */
static bool has_packets(const usb_transfer_t *transfer)
{
   uint32_t size = 0;
   uint32_t i;
   for (i = 0; i < transfer->num_packets; i++)
      size += usb_transfer_packet_size(transfer, i);
   return size <= transfer->length;
}

/* While it is held, and where it is not in its slot */
static bool is_complete(const in_flight_t *item)
{
   return retro_atomic_load_acquire_int(&item->has_ended)
         && item->work->status == LIBUSB_TRANSFER_COMPLETED;
}

/* Whether what one reads is of use to the other as well */
static bool is_same_read(const in_flight_t *item, const usb_transfer_t *transfer)
{
   uint32_t i;
   if (transfer->kind != item->transfer.kind || transfer->endpoint != item->transfer.endpoint
         || transfer->length != item->transfer.length
         || transfer->num_packets != item->transfer.num_packets)
      return false;
   for (i = 0; i < transfer->num_packets; i++)
   {
      if (item->work->iso_packet_desc[i].length != usb_transfer_packet_size(transfer, i))
         return false;
   }
   return true;
}

/* The device has one that was taken back give what it read or will read to this one; false when
 * there is none */
static bool use_spare(passthrough_t *device, const usb_transfer_t *transfer)
{
   in_flight_t *first = NULL;
   uint32_t i;

   if (!device->keeps_ended || transfer->kind == USB_CONTROL_TRANSFER
         || !(transfer->endpoint & USB_ENDPOINT_IN))
      return false;
   hold(device);
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (item && item->use == IS_SPARE && is_same_read(item, transfer)
            && (!item->is_cancelled || is_complete(item))
            && (!first || (int32_t)(item->order - first->order) < 0))
         first = item;
   }
   if (first)
   {
      first->transfer = *transfer;
      first->serial   = device->next_serial++;
      first->use      = IS_WANTED;
   }
   release(device);
   return first != NULL;
}

static int start_transfer(passthrough_t *device, const usb_transfer_t *transfer)
{
   const bool is_control = transfer->kind == USB_CONTROL_TRANSFER;
   const size_t header   = is_control ? LIBUSB_CONTROL_SETUP_SIZE : 0;
   const size_t size     = header + transfer->length;
   in_flight_t *const item =
         (in_flight_t*)malloc(offsetof(in_flight_t, data) + (size ? size : 1));
   struct libusb_transfer *const work = libusb_alloc_transfer(transfer->num_packets);
   int error                          = LIBUSB_ERROR_NO_MEM;

   if (!has_packets(transfer))
   {
      error = LIBUSB_ERROR_INVALID_PARAM;
   }
   else if (item && work)
   {
      item->device     = device;
      item->work       = work;
      item->transfer   = *transfer;
      item->serial       = device->next_serial++;
      item->order        = item->serial;
      item->use          = IS_WANTED;
      item->is_cancelled = false;
      retro_atomic_int_init(&item->has_ended, 0);
      work->dev_handle = device->handle;
      work->endpoint   = transfer->endpoint;
      work->buffer     = item->data;
      work->length     = (int)size;
      work->callback   = transfer_ended;
      work->user_data  = item;
      if (is_control)
      {
         work->type = LIBUSB_TRANSFER_TYPE_CONTROL;
         libusb_fill_control_setup(item->data, transfer->request_type, transfer->request_code,
               transfer->value, transfer->index, (uint16_t)transfer->length);
      }
      else if (transfer->kind == USB_ISOCHRONOUS_TRANSFER)
      {
         uint32_t i;
         work->type            = LIBUSB_TRANSFER_TYPE_ISOCHRONOUS;
         work->num_iso_packets = transfer->num_packets;
         for (i = 0; i < transfer->num_packets; i++)
            work->iso_packet_desc[i].length = usb_transfer_packet_size(transfer, i);
      }
      else
      {
         work->type = transfer->kind == USB_BULK_TRANSFER ? LIBUSB_TRANSFER_TYPE_BULK
                                                          : LIBUSB_TRANSFER_TYPE_INTERRUPT;
      }
      if (!((is_control ? transfer->request_type : transfer->endpoint) & USB_ENDPOINT_IN))
         mem_copy_from_emu(transfer->kernel->memory, item->data + header, transfer->address,
               transfer->length);
      device->used_endpoints[transfer->endpoint / 8] |= 1 << transfer->endpoint % 8;
      if (enter_flight(device, item))
      {
         error = libusb_submit_transfer(work);
         if (error == LIBUSB_SUCCESS)
            return error;
         retro_atomic_store_release_ptr(&device->in_flight[item->slot], NULL);
      }
   }
   free(item);
   libusb_free_transfer(work);
   return error;
}

/* The PS3 versions of Rock Band 3's keyboards and pro guitars send no keys, frets or strings until
 * they are told to, which that game does for the PS3 and not for the Wii, whose always send them */
static void enable_instrument_input(passthrough_t *device)
{
   static const uint8_t data[40] = {
      0xe9, 0x00, 0x89, 0x1b, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x89, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xe9, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
   };
   uint8_t *const buffer = (uint8_t*)malloc(LIBUSB_CONTROL_SETUP_SIZE + sizeof(data));
   struct libusb_transfer *const work = libusb_alloc_transfer(0);

   device->has_instrument_input = true;
   if (buffer && work)
   {
      libusb_fill_control_setup(buffer, 0x21, 0x09, 0x0300, 0x00, sizeof(data));
      memcpy(buffer + LIBUSB_CONTROL_SETUP_SIZE, data, sizeof(data));
      libusb_fill_control_transfer(work, device->handle, buffer, NULL, NULL, 0);
      /* Its end frees both */
      work->flags = LIBUSB_TRANSFER_FREE_TRANSFER | LIBUSB_TRANSFER_FREE_BUFFER;
      if (libusb_submit_transfer(work) == LIBUSB_SUCCESS)
         return;
      work->flags = 0;
   }
   free(buffer);
   libusb_free_transfer(work);
}

static int passthrough_submit(usb_device_t *base, const usb_transfer_t *transfer)
{
   passthrough_t *const device = (passthrough_t*)base;
   int error;

   if (!base->is_attached)
      return LIBUSB_ERROR_NOT_FOUND;
   /* The reply would be too late for it */
   if (is_taken_back()
         && (transfer->kind == USB_CONTROL_TRANSFER || !(transfer->endpoint & USB_ENDPOINT_IN)))
      return LIBUSB_SUCCESS;
   if (transfer->kind == USB_CONTROL_TRANSFER)
   {
      /* libusb is to know of these, so they do not go to the device as they are */
      switch (usb_transfer_request(transfer))
      {
         case USB_REQUEST(USB_TO_DEVICE, USB_STANDARD, USB_FOR_INTERFACE, USB_SET_INTERFACE):
            base->interface_number = (uint8_t)transfer->index;
            error = passthrough_set_alt_setting(base, (uint8_t)transfer->value);
            if (error == LIBUSB_SUCCESS)
               usb_transfer_reply(transfer, (int32_t)transfer->length);
            return error;
         case USB_REQUEST(USB_TO_DEVICE, USB_STANDARD, USB_FOR_DEVICE, USB_SET_CONFIGURATION):
            error = set_config(device, (uint8_t)transfer->value);
            if (error == LIBUSB_SUCCESS)
               usb_transfer_reply(transfer, (int32_t)transfer->length);
            return error;
         default:
            break;
      }
   }
   if (use_spare(device, transfer))
      return LIBUSB_SUCCESS;
   error = start_transfer(device, transfer);
   /* Along with the one that sets the player's LEDs */
   if (device->wants_instrument_input && transfer->kind == USB_CONTROL_TRANSFER
         && transfer->request_type == 0x21 && transfer->request_code == 0x09
         && transfer->length == 8)
      enable_instrument_input(device);
   return error;
}

/* Savestates. It is held for all but the release. */

/* To or from a state; from it, the kernel is left */
static void copy_transfer(saved_transfer_t *saved, usb_transfer_t *transfer, bool is_read)
{
#define COPY(type, member) \
   if (is_read) \
      transfer->member = (type)saved->member; \
   else \
      saved->member = (uint8_t)transfer->member
#define COPY_SAME(member) \
   if (is_read) \
      transfer->member = saved->member; \
   else \
      saved->member = transfer->member
   COPY_SAME(request);
   COPY_SAME(address);
   COPY_SAME(length);
   COPY_SAME(packet_sizes);
   COPY_SAME(value);
   COPY_SAME(index);
   COPY(usb_transfer_kind_t, kind);
   COPY_SAME(request_type);
   COPY_SAME(request_code);
   COPY(bool, is_string);
   COPY_SAME(endpoint);
   COPY_SAME(num_packets);
#undef COPY
#undef COPY_SAME
}

/* Those in flight, from the one that was started first on */
static uint32_t list_transfers(passthrough_t *device, saved_transfer_t *saved)
{
   uint32_t count = 0;
   uint32_t i, j;

   for (i = 0; i < MAX_IN_FLIGHT && count < MAX_SAVED; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (!item || item->use != IS_WANTED)
         continue;
      for (j = count; j > 0 && (int32_t)(saved[j - 1].serial - item->serial) > 0; j--)
         saved[j] = saved[j - 1];
      memset(&saved[j], 0, sizeof(saved[j]));
      copy_transfer(&saved[j], &item->transfer, false);
      saved[j].serial = item->serial;
      count++;
   }
   return count;
}

static void drop_all(passthrough_t *device)
{
   uint32_t i;
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (item)
         drop(item);
   }
}

static bool is_read(const in_flight_t *item)
{
   return item->transfer.kind != USB_CONTROL_TRANSFER
         && (item->transfer.endpoint & USB_ENDPOINT_IN);
}

/* Takes back those that are not in the state, which is from before they were started. What was read
 * since is read again. */
static void take_back(passthrough_t *device, const saved_transfer_t *saved, uint32_t count,
      uint32_t next_serial)
{
   uint32_t i, j;

   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (!item || item->use != IS_WANTED)
         continue;
      /* One that was cancelled since is started anew */
      for (j = 0; j < count && saved[j].serial != item->serial; j++)
         ;
      if (j < count && (!item->is_cancelled || is_complete(item)))
         continue;
      if (is_read(item))
         item->use = IS_SPARE;
      else
         drop(item);
   }
   for (i = 0; i < MAX_ENDED; i++)
   {
      in_flight_t *const item = device->ended[i];
      if (!item || (int32_t)(item->serial - next_serial) < 0)
         continue;
      device->ended[i] = NULL;
      item->use        = IS_SPARE;
      retro_atomic_store_release_int(&item->has_ended, 1);
      if (!is_read(item) || item->work->status != LIBUSB_TRANSFER_COMPLETED
            || !enter_flight(device, item))
         free_transfer(item);
   }
}

/* One of a state: it is in flight still, or had ended and does again, or is started anew */
static void resume_transfer(passthrough_t *device, const saved_transfer_t *saved,
      ios_kernel_t *kernel, bool is_rewound)
{
   saved_transfer_t copy = *saved;
   usb_transfer_t transfer;
   uint32_t i;

   if (is_rewound)
   {
      for (i = 0; i < MAX_IN_FLIGHT; i++)
      {
         in_flight_t *const item = item_at(device, i);
         if (!item || item->serial != saved->serial || item->use != IS_WANTED)
            continue;
         item->transfer.kernel = kernel;
         return;
      }
      for (i = 0; i < MAX_ENDED; i++)
      {
         in_flight_t *const item = device->ended[i];
         if (!item || item->serial != saved->serial
               || item->work->status == LIBUSB_TRANSFER_CANCELLED)
            continue;
         item->transfer.kernel = kernel;
         reply(item);
         return;
      }
   }
   memset(&transfer, 0, sizeof(transfer));
   copy_transfer(&copy, &transfer, true);
   transfer.kernel = kernel;
   if (!device->base.is_attached || (!use_spare(device, &transfer)
            && start_transfer(device, &transfer) != LIBUSB_SUCCESS))
      usb_transfer_complete(&transfer, IPC_ENOENT);
}

/* The configuration and the alternate settings of a state */
static void resume_settings(passthrough_t *device, uint8_t config, const uint8_t *alt_settings)
{
   const struct libusb_config_descriptor *const standard = config_at(&device->base, DEFAULT_CONFIG);
   uint8_t i;

   if (!config && device->config && standard)
      config = standard->bConfigurationValue;
   if (config != device->config)
      set_config(device, config);
   for (i = 0; i < USB_MAX_INTERFACES; i++)
   {
      if (device->alt_settings[i] != alt_settings[i])
         set_alt_setting(device, i, alt_settings[i]);
   }
}

static void passthrough_do_registers(usb_device_t *base, pointer_wrap_t *p, ios_kernel_t *kernel,
      bool is_rewound)
{
   passthrough_t *const device = (passthrough_t*)base;
   bool is_attached            = base->is_attached;
   bool has_instrument_input   = device->has_instrument_input;
   uint8_t config              = device->config;
   uint32_t next_serial        = device->next_serial;
   uint32_t count              = 0;
   uint8_t alt_settings[USB_MAX_INTERFACES];
   saved_transfer_t saved[MAX_SAVED];
   uint32_t i;

   memcpy(alt_settings, device->alt_settings, sizeof(alt_settings));
   memset(saved, 0, sizeof(saved));
   if (p->mode == POINTER_WRAP_WRITE)
      count = list_transfers(device, saved);
   if (p->mode != POINTER_WRAP_MEASURE && is_rewound)
      device->keeps_ended = true;

   pointer_wrap_do_bool(p, &is_attached);
   POINTER_WRAP_DO(p, base->interface_number);
   POINTER_WRAP_DO(p, base->hid_alt_settings);
   POINTER_WRAP_DO(p, config);
   POINTER_WRAP_DO(p, alt_settings);
   pointer_wrap_do_bool(p, &has_instrument_input);
   POINTER_WRAP_DO(p, next_serial);
   POINTER_WRAP_DO(p, count);
   pointer_wrap_do(p, saved, sizeof(saved));
   if (!pointer_wrap_is_read(p))
      return;

   if (count > MAX_SAVED)
      count = MAX_SAVED;
   if (is_rewound)
      take_back(device, saved, count, next_serial);
   else
      drop_all(device);
   if (is_attached && usb_device_attach(base))
   {
      resume_settings(device, config, alt_settings);
      if (has_instrument_input && !device->has_instrument_input)
         enable_instrument_input(device);
   }
   for (i = 0; i < count; i++)
      resume_transfer(device, &saved[i], kernel, is_rewound);
}

static void passthrough_resume(usb_device_t *base)
{
   drop_all((passthrough_t*)base);
}

static void passthrough_hold(usb_device_t *base)
{
   hold((passthrough_t*)base);
}

static void passthrough_release(usb_device_t *base)
{
   release((passthrough_t*)base);
}

static void passthrough_destroy(usb_device_t *base)
{
   passthrough_t *const device = (passthrough_t*)base;
   uint32_t i;

   hold(device);
   if (device->handle)
   {
      release_all(device);
      /* What is still in flight does not end, and the host's system may go on with its data, so
       * that is left to it */
      libusb_close(device->handle);
   }
   for (i = 0; i < MAX_IN_FLIGHT; i++)
   {
      in_flight_t *const item = item_at(device, i);
      if (item && retro_atomic_load_acquire_int(&item->has_ended))
         free_transfer(item);
   }
   for (i = 0; i < MAX_ENDED; i++)
   {
      if (device->ended[i])
         free_transfer(device->ended[i]);
   }
   libusb_unref_device(device->device);
   for (i = 0; i < device->num_configs; i++)
   {
      if (device->configs[i])
         libusb_free_config_descriptor(device->configs[i]);
   }
   free(device->configs);
   free(device);
}

/* Rock Band's instruments for the PS3 are nearly those for the Wii but for their models, so with
 * those the Wii's games have them. The microphones are the same ones. */
static void disguise(passthrough_t *device)
{
   static const struct
   {
      uint16_t pid;
      uint16_t wii_pid;
      bool wants_input;
   } models[] = {
      /* The PS3 has one model of guitar and of drums for Rock Band 1 and 2. They pass for the
       * second game's, which do more: calibrate the latency and have cymbals. */
      { 0x0200, 0x3010, false }, /* guitar */
      { 0x0210, 0x3110, false }, /* drums */
      { 0x0218, 0x3138, false }, /* MIDI Pro Adapter with drums, as all of these Rock Band 3's */
      { 0x2330, 0x3330, true },  /* keyboard */
      { 0x2338, 0x3338, true },  /* MIDI Pro Adapter with a keyboard */
      { 0x2430, 0x3430, true },  /* Mustang pro guitar */
      { 0x2438, 0x3438, true },  /* MIDI Pro Adapter with it */
      { 0x2530, 0x3530, true },  /* Squier pro guitar, which was never made */
      { 0x2538, 0x3538, true }   /* MIDI Pro Adapter with it */
   };
   usb_device_descriptor_t *const descriptor = &device->base.descriptor;
   size_t i;

   if (descriptor->vid != 0x12ba)
      return;
   for (i = 0; i < sizeof(models) / sizeof(models[0]); i++)
   {
      if (descriptor->pid != models[i].pid)
         continue;
      descriptor->vid                = 0x1bad;
      descriptor->pid                = models[i].wii_pid;
      device->wants_instrument_input = models[i].wants_input;
      return;
   }
}

usb_device_t *passthrough_device_new(struct libusb_device *source, uint64_t id)
{
   static const usb_device_ops_t ops = {
      passthrough_destroy, passthrough_config, passthrough_interface, passthrough_endpoint,
      passthrough_num_alt_settings, passthrough_attach, passthrough_set_alt_setting,
      passthrough_cancel, passthrough_submit, usb_library_error_name, passthrough_do_registers,
      passthrough_resume, passthrough_hold, passthrough_release
   };
   passthrough_t *const device = (passthrough_t*)calloc(1, sizeof(*device));
   struct libusb_device_descriptor descriptor;
   uint8_t i;

   if (!device)
      return NULL;
   usb_device_init(&device->base, &ops, NULL, id);
   libusb_get_device_descriptor(source, &descriptor);
   memcpy(&device->base.descriptor, &descriptor, sizeof(descriptor));
   device->device  = libusb_ref_device(source);
   device->configs = (struct libusb_config_descriptor**)calloc(
         descriptor.bNumConfigurations + 1u, sizeof(device->configs[0]));
   device->num_configs = device->configs ? descriptor.bNumConfigurations : 0;
   for (i = 0; i < device->num_configs; i++)
   {
      const int error = libusb_get_config_descriptor(source, i, &device->configs[i]);
      if (error == LIBUSB_SUCCESS)
         continue;
      log_error(device, "read a configuration", error);
      device->configs[i] = NULL;
   }
   if (config_get_bool(&MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII))
      disguise(device);
   return &device->base;
}
