/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#ifndef __SWITCH__
#include <sys/un.h>
#endif
#endif

#include "Core/HW/EXI/BBA/TAPServerConnection.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/NetSocket.h"
#include "Common/Network.h"
#include "Common/Thread.h"

#define TAP_LOG(level) level, COMMON_LOG_SP1, __FILE__, __LINE__

#define HDLC_FLAG 0x7e

/* Holds what is on its way out where the server does not take it; a frame there is no more room for
 * is lost */
#define TAP_SEND_RING_SIZE (128 * 1024)

void tap_server_init(tap_server_t *server, const char *destination, size_t max_frame_size,
      tap_server_room_t room, tap_server_received_t received, tap_server_answered_t answered,
      void *user)
{
   const size_t length = strlen(destination) + 1;
   memset(server, 0, sizeof(*server));
   server->room           = room;
   server->received       = received;
   server->answered       = answered;
   server->user           = user;
   server->max_frame_size = max_frame_size;
   server->waker          = -1;
   server->destination    = (char*)malloc(length);
   if (!server->destination || !retro_spsc_init(&server->sent, TAP_SEND_RING_SIZE))
      abort();
   memcpy(server->destination, destination, length);
   common_socket_context_init(&server->socket_context);
}

void tap_server_deinit(tap_server_t *server)
{
   tap_server_deactivate(server);
   retro_spsc_free(&server->sent);
   free(server->destination);
   common_socket_context_free(&server->socket_context);
}

/* The connection's thread, which alone has the socket */

/* A connection that is being made: whether it is there now. False also where the thread is to end
 * first. */
static bool tap_server_finish_connect(tap_server_t *server, int fd)
{
   int error        = 0;
   socklen_t length = sizeof(error);
   while (!net_wait_or_woken(fd, true, server->waker))
      if (common_flag_is_set(&server->is_stopping))
         return false;
   if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&error, &length) != 0)
      return false;
#ifdef _WIN32
   WSASetLastError(error);
#else
   errno = error;
#endif
   return !error;
}

static bool tap_is_connecting(void)
{
#ifdef _WIN32
   return WSAGetLastError() == WSAEWOULDBLOCK;
#else
   return errno == EINPROGRESS;
#endif
}

static int tap_server_connect_to(tap_server_t *server, int domain, const struct sockaddr *address,
      size_t address_size)
{
   const int fd = (int)socket(domain, SOCK_STREAM, domain == AF_INET ? IPPROTO_TCP : 0);
   if (fd < 0)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR),
            "Couldn't create socket; unable to create tapserver connection");
      return -1;
   }

   common_net_set_platform_socket_options(fd);
   if (domain == AF_INET)
   {
      /* a frame does not wait for the last one to be acknowledged */
      const int one = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
   }

   if (!net_set_blocking(fd, false) || (connect(fd, address, (int)address_size) != 0
            && (!tap_is_connecting() || !tap_server_finish_connect(server, fd))))
   {
      common_log(TAP_LOG(COMMON_LOG_LINFO),
            "Couldn't connect socket (%s), unable to create tapserver connection",
            common_net_str_error());
      net_close(fd);
      return -1;
   }
   return fd;
}

static int tap_server_connect_ip(tap_server_t *server)
{
   const char *const destination = server->destination;
   const char *const colon       = strchr(destination, ':');
   struct sockaddr_in address;
   uint32_t ip;
   char host[256];
   size_t host_length;
   int port;

   if (!colon)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Destination IP address does not include port");
      return -1;
   }
   host_length = (size_t)(colon - destination);
   if (host_length < sizeof(host))
   {
      memcpy(host, destination, host_length);
      host[host_length] = '\0';
   }
   if (host_length >= sizeof(host) || !net_resolve_ipv4(host, &ip))
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Destination IP address is not valid");
      return -1;
   }
   port = atoi(colon + 1);
   if (port < 1 || port > 65535)
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Destination port is not valid");
      return -1;
   }

   memset(&address, 0, sizeof(address));
   address.sin_family      = AF_INET;
   address.sin_addr.s_addr = ip;
   address.sin_port        = htons((uint16_t)port);
   return tap_server_connect_to(server, AF_INET, (const struct sockaddr*)&address,
         sizeof(address));
}

static int tap_server_connect(tap_server_t *server)
{
   const char *const destination = server->destination;
   if (!destination[0])
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "Cannot connect: destination is empty");
      return -1;
   }
   if (destination[0] != '/')
      return tap_server_connect_ip(server);

#if defined(_WIN32) || defined(__SWITCH__)
   common_log(TAP_LOG(COMMON_LOG_LERROR), "UNIX sockets are not supported here");
   return -1;
#else
   {
      struct sockaddr_un address;
      memset(&address, 0, sizeof(address));
      if (strlen(destination) >= sizeof(address.sun_path))
      {
         common_log(TAP_LOG(COMMON_LOG_LERROR),
               "Socket path is too long; unable to create tapserver connection");
         return -1;
      }
      address.sun_family = AF_UNIX;
      strcpy(address.sun_path, destination);
      return tap_server_connect_to(server, AF_UNIX, (const struct sockaddr*)&address,
            sizeof(address));
   }
#endif
}

/* Sends what is there from its ring; false where the server went. *is_left is whether some of it
 * has to wait for room. */
static bool tap_server_flush(tap_server_t *server, int fd, bool *is_left)
{
   const void *data;
   size_t size;
   *is_left = false;
   while ((size = retro_spsc_read_begin(&server->sent, &data)) != 0)
   {
      const int sent = net_tcp_send(fd, data, size);
      retro_spsc_read_end(&server->sent, sent > 0 ? (size_t)sent : 0);
      if (sent < 0)
         return false;
      if ((size_t)sent < size)
      {
         *is_left = true;
         break;
      }
   }
   return true;
}

/* Exactly size bytes, with what is to be sent sent meanwhile; false where this is to end */
static bool tap_server_read(tap_server_t *server, int fd, u8 *data, size_t size)
{
   for (;;)
   {
      bool is_left;
      int got;
      if (common_flag_is_set(&server->is_stopping))
         return false;
      if (!tap_server_flush(server, fd, &is_left)
            || (got = net_tcp_recv(fd, data, size)) < 0)
      {
         common_log(TAP_LOG(COMMON_LOG_LERROR), "The tapserver closed the connection");
         return false;
      }
      data += got;
      size -= (size_t)got;
      if (!size)
         return true;
      if (!got)
         net_wait_or_woken(fd, is_left, server->waker);
   }
}

/* The protocol is very simple, each way: the size of a frame, 16 bits of little-endian, and that
 * many bytes of it */
static void tap_server_run(tap_server_t *server, int fd)
{
   u8 size_bytes[2];

   while (tap_server_read(server, fd, size_bytes, sizeof(size_bytes)))
   {
      size_t size = size_bytes[0] | ((size_t)size_bytes[1] << 8);
      if (!size)
         continue;

      if (size <= server->max_frame_size)
      {
         u8 *const data = server->room(server->user, size);
         if (!tap_server_read(server, fd, data, size))
            return;
         server->received(server->user, data, size);
         continue;
      }

      common_log(TAP_LOG(COMMON_LOG_LERROR), "Packet is too large (%u bytes); dropping it",
            (unsigned)size);
      /* It has to be read all the same, or the other end would have to wait */
      while (size)
      {
         u8 dropped[1024];
         const size_t run = size < sizeof(dropped) ? size : sizeof(dropped);
         if (!tap_server_read(server, fd, dropped, run))
            return;
         size -= run;
      }
   }
}

static void tap_server_thread(void *user)
{
   tap_server_t *const server = (tap_server_t*)user;
   const int fd               = tap_server_connect(server);

   retro_atomic_store_release_int(&server->state, fd >= 0 ? TAP_SERVER_UP : TAP_SERVER_GONE);
   if (server->answered)
      server->answered(server->user);
   if (fd < 0)
      return;
   tap_server_run(server, fd);
   net_close(fd);
   retro_atomic_store_release_int(&server->state, TAP_SERVER_GONE);
}

/* The CPU thread */

tap_server_state_t tap_server_state(const tap_server_t *server)
{
   return server->thread
      ? (tap_server_state_t)retro_atomic_load_acquire_int(&server->state) : TAP_SERVER_GONE;
}

bool tap_server_activate(tap_server_t *server)
{
   if (tap_server_state(server) != TAP_SERVER_GONE)
      return true;
   tap_server_deactivate(server);

   server->waker = net_waker_open();
   if (server->waker < 0)
      return false;
   retro_atomic_store_release_int(&server->state, TAP_SERVER_CONNECTING);
   common_flag_set(&server->is_stopping, false);
   server->thread = sthread_create(tap_server_thread, server);
   if (!server->thread)
      tap_server_deactivate(server);
   return server->thread != NULL;
}

void tap_server_deactivate(tap_server_t *server)
{
   if (server->thread)
   {
      common_flag_set(&server->is_stopping, true);
      net_waker_wake(server->waker);
      common_join_thread(&server->thread);
   }
   net_close(server->waker);
   server->waker = -1;
   /* Its two ends are quiet now */
   retro_spsc_clear(&server->sent);
}

bool tap_server_send(tap_server_t *server, const u8 *frame, u32 size)
{
   u8 size_bytes[2];
   size_bytes[0] = (u8)size;
   size_bytes[1] = (u8)(size >> 8);

   if (tap_server_state(server) == TAP_SERVER_GONE)
      return false;
   if (size > 0xffff
         || !retro_spsc_write_pair(&server->sent, size_bytes, sizeof(size_bytes), frame, size))
   {
      common_log(TAP_LOG(COMMON_LOG_LERROR), "A frame of %u bytes could not be sent", size);
      return false;
   }
   net_waker_wake(server->waker);
   return true;
}

size_t tap_server_send_hdlc(tap_server_t *server, const u8 *data, size_t size)
{
   size_t sent = 0;
   for (;;)
   {
      const u8 *const start = (const u8*)memchr(data + sent, HDLC_FLAG, size - sent);
      const u8 *end;
      if (!start)
         break;
      end = (const u8*)memchr(start + 1, HDLC_FLAG, (size_t)(data + size - start) - 1);
      if (!end)
         break;
      if (server)
         tap_server_send(server, start, (u32)(end + 1 - start));
      sent = (size_t)(end + 1 - data);
   }
   return sent;
}
