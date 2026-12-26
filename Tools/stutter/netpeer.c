/* netpeer: what is at the other end of the adapters that adapters.sh tests.
 *
 *    netpeer tap <port>          a tapserver that sends each frame back with
 *                                its two addresses swapped
 *    netpeer stall <port>        one that takes the connection and then reads
 *                                nothing
 *    netpeer busy <port>         one that takes no connection, and has as
 *                                many waiting as it can
 *    netpeer modem <port>        one that sends HDLC frames, each of which
 *                                has to come back, and has the program dial
 *                                again
 *    netpeer xlink [late]        XLink Kai's client, that sends each frame
 *                                back; late, it takes the first request to
 *                                connect a while
 *    netpeer gecko               a client of the USB Gecko's port, whose
 *                                bytes have to come back
 *
 * It says "ready" once it can be connected to, then what it saw, a line
 * each. The clients try until there is something to connect to. It ends when
 * it is killed, or after two minutes.
 *
 * C89, no dependencies: builds on Linux and on Windows (with -lws2_32). */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
typedef int address_size_t;
#define close closesocket
#define SEND_FLAGS 0
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
typedef socklen_t address_size_t;
#define SEND_FLAGS MSG_NOSIGNAL
#endif

#define XLINK_PORT 34523
#define GECKO_PORT 0xd6ec

#define SECONDS 120

static void wait_ms(int ms)
{
#ifdef _WIN32
   Sleep((DWORD)ms);
#else
   struct timespec time;
   time.tv_sec  = ms / 1000;
   time.tv_nsec = (long)(ms % 1000) * 1000000;
   nanosleep(&time, NULL);
#endif
}

static void say(const char *what, int number)
{
   printf("%s %d\n", what, number);
   fflush(stdout);
}

static void send_at_once(int fd)
{
   const int one = 1;
   setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
}

static struct sockaddr_in local(int port)
{
   struct sockaddr_in address;
   memset(&address, 0, sizeof(address));
   address.sin_family      = AF_INET;
   address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   address.sin_port        = htons((unsigned short)port);
   return address;
}

static int bound(int type, int port)
{
   const struct sockaddr_in address = local(port);
   const int one                    = 1;
   const int fd                     = (int)socket(AF_INET, type, 0);
   if (type == SOCK_STREAM)
      setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
   if (fd < 0 || bind(fd, (const struct sockaddr *)&address, sizeof(address)) != 0)
   {
      say("cannot have port", port);
      exit(1);
   }
   return fd;
}

static int listening(int port, int backlog)
{
   const int fd = bound(SOCK_STREAM, port);
   if (listen(fd, backlog) != 0)
      exit(1);
   say("ready", port);
   return fd;
}

static int connected(int port)
{
   const struct sockaddr_in address = local(port);
   int tries;
   for (tries = 0; tries < SECONDS * 20; tries++)
   {
      const int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
      if (connect(fd, (const struct sockaddr *)&address, sizeof(address)) == 0)
      {
         send_at_once(fd);
         return fd;
      }
      close(fd);
      wait_ms(50);
   }
   say("nothing on port", port);
   exit(1);
}

static int get(int fd, unsigned char *data, int size)
{
   int have = 0;
   while (have < size)
   {
      const int now = (int)recv(fd, (char *)data + have, (size_t)(size - have), 0);
      if (now <= 0)
         return 0;
      have += now;
   }
   return 1;
}

static int put(int fd, const unsigned char *data, int size)
{
   int done = 0;
   while (done < size)
   {
      const int now = (int)send(fd, (const char *)data + done, (size_t)(size - done), SEND_FLAGS);
      if (now <= 0)
         return 0;
      done += now;
   }
   return 1;
}

/* A tapserver's frame: its size, little-endian, and it */
static int get_frame(int fd, unsigned char *frame)
{
   unsigned char size[2];
   int n;
   if (!get(fd, size, 2))
      return -1;
   n = size[0] | size[1] << 8;
   return get(fd, frame, n) ? n : -1;
}

static int put_frame(int fd, const unsigned char *frame, int size)
{
   unsigned char head[2];
   head[0] = (unsigned char)size;
   head[1] = (unsigned char)(size >> 8);
   /* in pieces: the other end has to put it together */
   return put(fd, head, 1) && put(fd, head + 1, 1) && put(fd, frame, size / 2)
         && put(fd, frame + size / 2, size - size / 2);
}

static void swap(unsigned char *frame)
{
   int i;
   for (i = 0; i < 6; i++)
   {
      const unsigned char byte = frame[i];
      frame[i]     = frame[i + 6];
      frame[i + 6] = byte;
   }
}

static unsigned char data[0x10000];
static unsigned char back[0x10000];

static void tap(int port)
{
   const int listener = listening(port, 4);
   for (;;)
   {
      const int fd = (int)accept(listener, NULL, NULL);
      int count    = 0;
      int size;
      send_at_once(fd);
      /* one too large for the adapter first, which is to be passed over */
      put_frame(fd, data, 0x1234);
      while ((size = get_frame(fd, data)) >= 12)
      {
         swap(data);
         if (!put_frame(fd, data, size))
            break;
         count++;
      }
      say("frames", count);
      close(fd);
   }
}

static void busy(int port)
{
   const struct sockaddr_in address = local(port);
   const int listener               = bound(SOCK_STREAM, port);
   int i;
   if (listen(listener, 0) != 0)
      exit(1);
   for (i = 0; i < 8; i++)
   {
      const int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
#ifdef _WIN32
      u_long on = 1;
      ioctlsocket(fd, FIONBIO, &on);
      connect(fd, (const struct sockaddr *)&address, sizeof(address));
#else
      /* one that is not taken would wait: a child of its own has it */
      if (fork() == 0)
      {
         close(listener);
         connect(fd, (const struct sockaddr *)&address, sizeof(address));
         wait_ms(20000);
         _exit(0);
      }
#endif
   }
   wait_ms(500);
   say("ready", port);
   wait_ms(SECONDS * 1000);
}

static void modem(int port)
{
   const int listener = listening(port, 4);
   int calls          = 0;
   for (;;)
   {
      const int fd = (int)accept(listener, NULL, NULL);
      int same     = 0;
      int i, k;
      send_at_once(fd);
      for (i = 0; i < 30; i++)
      {
         const int size = 100 + i * 50;
         data[0] = data[size - 1] = 0x7e;
         for (k = 1; k < size - 1; k++)
            data[k] = (unsigned char)('A' + (i + k) % 50);
         if (!put_frame(fd, data, size) || get_frame(fd, back) != size)
            break;
         same += memcmp(data, back, (size_t)size) == 0;
      }
      say("same", same);
      /* and once more */
      if (calls++ == 0)
         put_frame(fd, (const unsigned char *)"+", 1);
      get(fd, back, 1); /* it hangs up, or this is killed */
      close(fd);
   }
}

static void xlink(int is_late)
{
   static const char keepalive[] = "keepalive;";
   const int fd                  = bound(SOCK_DGRAM, XLINK_PORT);
   int count                     = 0;
   say("ready", XLINK_PORT);
   for (;;)
   {
      struct sockaddr_in from;
      address_size_t from_size = sizeof(from);
      const int size           = (int)recvfrom(fd, (char *)data, sizeof(data) - 1, 0,
            (struct sockaddr *)&from, &from_size);
      if (size <= 0)
         continue;
      data[size] = '\0';
      if (!strncmp((const char *)data, "connect;", 8))
      {
         static const char answer[] = "connected;netpeer;";
         say("connect", size);
         if (is_late)
            wait_ms(2000);
         sendto(fd, answer, sizeof(answer) - 1, 0, (const struct sockaddr *)&from, from_size);
      }
      else if (!strncmp((const char *)data, "e;e;", 4))
      {
         swap(data + 4);
         sendto(fd, (const char *)data, (size_t)size, 0, (const struct sockaddr *)&from,
               from_size);
         if (is_late)
            say("frame", size - 4);
         if (++count % 7 == 0)
            sendto(fd, keepalive, sizeof(keepalive) - 1, 0, (const struct sockaddr *)&from,
                  from_size);
      }
      else if (!strncmp((const char *)data, "disconnect;", 11))
         say("disconnect", count);
   }
}

static void gecko(void)
{
   int times, i;
   for (i = 0; i < 3000; i++)
      data[i] = (unsigned char)(i * 7);
   for (times = 0; times < 3; times++)
   {
      const int fd = connected(GECKO_PORT);
      say("same", put(fd, data, 3000) && get(fd, back, 3000) && !memcmp(data, back, 3000));
      close(fd);
   }
}

int main(int argc, char **argv)
{
   const char *const what = argc > 1 ? argv[1] : "";
   const int port         = argc > 2 ? atoi(argv[2]) : 0;
#ifdef _WIN32
   WSADATA wsa;
   WSAStartup(MAKEWORD(2, 2), &wsa);
#else
   alarm(SECONDS);
#endif
   if (!strcmp(what, "tap"))
      tap(port);
   else if (!strcmp(what, "stall"))
   {
      const int listener = bound(SOCK_STREAM, port);
      const int little   = 4096;
      int fd;
      /* before it listens, for the connection to have it */
      setsockopt(listener, SOL_SOCKET, SO_RCVBUF, (const char *)&little, sizeof(little));
      if (listen(listener, 4) != 0)
         return 1;
      say("ready", port);
      fd = (int)accept(listener, NULL, NULL);
      say("connected", fd >= 0);
      wait_ms(SECONDS * 1000);
   }
   else if (!strcmp(what, "busy"))
      busy(port);
   else if (!strcmp(what, "modem"))
      modem(port);
   else if (!strcmp(what, "xlink"))
      xlink(argc > 2);
   else if (!strcmp(what, "gecko"))
      gecko();
   else
   {
      fprintf(stderr, "usage: netpeer tap|stall|busy|modem <port>, xlink [late] or gecko\n");
      return 2;
   }
   return 0;
}
