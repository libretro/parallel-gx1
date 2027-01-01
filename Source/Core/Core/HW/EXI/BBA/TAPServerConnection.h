/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_BBA_TAP_SERVER_CONNECTION_H
#define CORE_HW_EXI_BBA_TAP_SERVER_CONNECTION_H

/* A connection to a tapserver, which the broadband adapter and the modem can be on. The CPU thread
 * makes all of the calls, and never waits for the server. */

#include "Common/SocketContext.h" /* first, for Winsock's sake */

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>

#include "Common/CommonTypes.h"
#include "Common/Flag.h"

RETRO_BEGIN_DECLS

/* On the connection's thread: where a frame that comes is to go, all size bytes of it, and then
 * that it is there. One that is cut off is not, and the next has its room asked for anew. */
typedef u8 *(*tap_server_room_t)(void *user, size_t size);
typedef void (*tap_server_received_t)(void *user, u8 *data, size_t size);
/* On it as well: the state is no longer that it connects */
typedef void (*tap_server_answered_t)(void *user);

typedef enum tap_server_state
{
   TAP_SERVER_GONE, /* or never there */
   TAP_SERVER_CONNECTING,
   TAP_SERVER_UP
} tap_server_state_t;

typedef struct tap_server
{
   common_socket_context_t socket_context;
   tap_server_room_t room;
   tap_server_received_t received;
   tap_server_answered_t answered;
   void *user;
   char *destination;   /* owned */
   size_t max_frame_size;
   sthread_t *thread;
   common_flag_t is_stopping;
   /* A tap_server_state_t, the thread's to change while there is one */
   retro_atomic_int_t state;
   /* What is to be sent, from the CPU thread to the connection's */
   retro_spsc_t sent;
   int waker;
} tap_server_t;

/* destination is a host and port with a colon between, or a Unix socket's path. answered can be
 * NULL. */
void tap_server_init(tap_server_t *server, const char *destination, size_t max_frame_size,
      tap_server_room_t room, tap_server_received_t received, tap_server_answered_t answered,
      void *user);
void tap_server_deinit(tap_server_t *server);

/* Starts to connect, where it is not connected and does not try to; true where it is or does */
bool tap_server_activate(tap_server_t *server);
void tap_server_deactivate(tap_server_t *server);
tap_server_state_t tap_server_state(const tap_server_t *server);

/* A frame while it connects goes out once it is connected. False where it is lost. */
bool tap_server_send(tap_server_t *server, const u8 *frame, u32 size);
/* Sends every whole HDLC frame in data. The bytes up to the end of the last one are done with; how
 * many that is, whether or not all could be sent, or for no server: nothing is then. */
size_t tap_server_send_hdlc(tap_server_t *server, const u8 *data, size_t size);

RETRO_END_DECLS

#endif
