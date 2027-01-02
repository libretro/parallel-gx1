/* Copyright 2027 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Wii's network (Core/IOS/Network) with a title and a server of this machine's. Both send each
 * other a stream of bytes, on the sockets alone or through /dev/net/ssl, whose TLS is none here;
 * the title looks names up and has WiiConnect24 send mails meanwhile. Whatever is run ahead and
 * taken back, each is to get all of the other's stream once, and each request its one reply.
 * Savestates, in this session and in another, are to have every request replied to that the title
 * waits for and no other, and to leave no connection open that it does not know.
 *
 *    netdev [seed]    exits 1 with a FAIL line for each that does not hold */

#include "Core/IOS/Network/HostSockets.h" /* first, for Winsock's sake */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <crypto/pk.h>
#include <crypto/x509.h>
#include <lrc_hash.h>
#include <net/net_socket_ssl.h>
#include <retro_timers.h>

#include "Common/FrameClock.h"
#include "Common/HttpRequest.h"
#include "Common/Logging/LogC.h"
#include "Common/Network.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/SettingsHandler.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/Network/IP/HostNetwork.h"
#include "Core/IOS/Network/IP/IpTopDevice.h"
#include "Core/IOS/Network/IosSockets.h"
#include "Core/IOS/Network/KD/KdConfig.h"
#include "Core/IOS/Network/KD/KdDevice.h"
#include "Core/IOS/Network/KD/KdDownloads.h"
#include "Core/IOS/Network/KD/KdMail.h"
#include "Core/IOS/Network/SslDevice.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define RAM_SIZE 0x10000u
#define STATE_SIZE 0x8000u
#define REQUEST_SIZE 0x100u
#define DATA_SIZE 0x1000u
#define MAX_RUN 200u /* of a stream at once */
#define MAX_TURNS 2000

static uint8_t s_ram[RAM_SIZE];
static struct memory_manager s_memory;
static ios_kernel_t s_kernel;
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

/* ---- What the devices need */

retro_atomic_int_t libretro_field_is_taken_back;
retro_atomic_int_t libretro_session_is_on;
retro_atomic_64_t common_config_version = { 1 };
config_bool_t MAIN_NETWORK_SSL_DUMP_ROOT_CA;
config_bool_t MAIN_NETWORK_SSL_VERIFY_CERTIFICATES;
config_int_t MAIN_NETWORK_TIMEOUT;
static retro_atomic_int_t s_mails; /* that the server got */
static uint32_t s_num_random;

int32_t config_reread_int(config_int_t *setting)
{
   (void)setting;
   return 10;
}

bool config_reread_bool(config_bool_t *setting)
{
   (void)setting;
   return false;
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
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

void common_random_generate(void *buffer, size_t size)
{
   s_num_random++;
   memset(buffer, 0, size);
   memcpy(buffer, &s_num_random, size < sizeof(s_num_random) ? size : sizeof(s_num_random));
}

const char *common_file_user_path(unsigned index)
{
   (void)index;
   return "";
}

void common_nand_title_data_file_path(uint64_t title_id, const char *name, char *out,
      size_t out_size)
{
   (void)title_id;
   (void)name;
   (void)out_size;
   out[0] = '\0';
}

bool nand_fs_read_file(nand_fs_t *nand, const char *path, void *out, uint32_t size)
{
   (void)nand;
   (void)path;
   (void)out;
   (void)size;
   return false;
}

void settings_reader_init(settings_reader_t *reader, const settings_buffer_t buffer)
{
   (void)reader;
   (void)buffer;
}

bool settings_reader_get(const settings_reader_t *reader, const char *key, char *out,
      size_t out_size)
{
   (void)reader;
   (void)key;
   (void)out;
   (void)out_size;
   return false;
}

bool rfile_save(const char *path, const void *data, size_t len)
{
   (void)path;
   (void)data;
   (void)len;
   return true;
}

bool rfile_loan_begin(rfile_loan_t *loan, const char *path)
{
   (void)path;
   memset(loan, 0, sizeof(*loan));
   return false;
}

void rfile_loan_end(rfile_loan_t *loan)
{
   (void)loan;
}

int x509_rsa_private_key_parse(struct rsa_private_key *key, const unsigned char *der,
      size_t size)
{
   (void)key;
   (void)der;
   (void)size;
   return -1;
}

void network_capture_new_socket(int32_t socket)
{
   (void)socket;
}

void network_capture_ssl_read(const void *data, size_t length, int32_t socket)
{
   (void)data;
   (void)length;
   (void)socket;
}

void network_capture_ssl_write(const void *data, size_t length, int32_t socket)
{
   (void)data;
   (void)length;
   (void)socket;
}

void network_capture_read(const void *data, size_t length, int32_t socket,
      const struct sockaddr *from)
{
   (void)data;
   (void)length;
   (void)socket;
   (void)from;
}

void network_capture_write(const void *data, size_t length, int32_t socket,
      const struct sockaddr *to)
{
   (void)data;
   (void)length;
   (void)socket;
   (void)to;
}

char *wc24_patch_payload(const char *data, size_t size, size_t *out_size)
{
   (void)data;
   (void)size;
   (void)out_size;
   return NULL;
}

const char *wc24_patch_domain(const char *domain, size_t length, bool is_kd)
{
   (void)domain;
   (void)length;
   (void)is_kd;
   return NULL;
}

void host_default_interface(host_interface_t *out)
{
   memset(out, 0, sizeof(*out));
}

uint32_t host_dns_server(void)
{
   return 0;
}

common_mac_address_t ios_mac_address(void)
{
   common_mac_address_t mac;
   memset(&mac, 0, sizeof(mac));
   return mac;
}

/* TLS that is none */

void *ssl_socket_init(int fd, const char *domain)
{
   int *const connection = (int*)malloc(sizeof(*connection));
   (void)domain;
   *connection = fd;
   return connection;
}

int ssl_socket_retro_configure(void *state, const struct ssl_socket_retro_config *config)
{
   (void)state;
   (void)config;
   return 0;
}

int ssl_socket_handshake_step(void *state, bool *read, bool *write)
{
   (void)state;
   *read  = false;
   *write = false;
   return 1;
}

ssize_t ssl_socket_send_all_nonblocking(void *state, const void *data, size_t size, bool no_signal)
{
   const int sent = (int)send(*(int*)state, (const char*)data, size, COMMON_SEND_FLAGS);
   (void)no_signal;
   return sent < 0 ? 0 : sent;
}

int ssl_socket_flush_nonblocking(void *state)
{
   (void)state;
   return 0;
}

ssize_t ssl_socket_receive_all_nonblocking(void *state, bool *error, void *data, size_t size)
{
   const int received = (int)recv(*(int*)state, (char*)data, size, 0);
   *error             = received == 0;
   return received < 0 ? 0 : received;
}

int ssl_socket_last_error(void *state)
{
   (void)state;
   return 0;
}

void ssl_socket_free(void *state)
{
   free(state);
}

/* WiiConnect24's server and its files */

void common_http_request_init(common_http_request_t *request, int timeout_ms)
{
   memset(request, 0, sizeof(*request));
   request->timeout_ms = timeout_ms;
}

void common_http_request_free(common_http_request_t *request)
{
   (void)request;
}

const char *common_http_request_header_value(const common_http_request_t *request,
      const char *name)
{
   (void)request;
   (void)name;
   return NULL;
}

bool common_http_request_get(common_http_request_t *request, const char *url)
{
   (void)request;
   (void)url;
   return false;
}

bool common_http_request_post(common_http_request_t *request, const char *url,
      const char *payload, size_t payload_size)
{
   (void)request;
   (void)url;
   (void)payload;
   (void)payload_size;
   return false;
}

bool common_http_request_post_multiform(common_http_request_t *request, const char *url,
      const common_http_multiform_t *multiform, size_t multiform_count)
{
   static uint8_t body[] = "cd=100\ncd1=100\n";
   (void)url;
   (void)multiform;
   expect("the parts of a mail", (uint32_t)multiform_count, 2);
   request->body      = body;
   request->body_size = sizeof(body) - 1;
   retro_atomic_fetch_add_int(&s_mails, 1);
   return true;
}

uint32_t iosc_device_id(const iosc_t *iosc)
{
   (void)iosc;
   return 1;
}

bool iosc_has_default_id(const iosc_t *iosc)
{
   (void)iosc;
   return true;
}

uint64_t ios_kd_time_utc(const ios_device_t *device)
{
   (void)device;
   return 0;
}

bool kd_make_user_id(uint32_t device_id, uint32_t id_generation, const char *area,
      const char *model, uint64_t *out)
{
   (void)device_id;
   (void)id_generation;
   (void)area;
   (void)model;
   (void)out;
   return false;
}

kd_error_t kd_vff_write(nand_fs_t *nand, const char *vff_path, const char *name, const void *data,
      size_t size)
{
   (void)nand;
   (void)vff_path;
   (void)name;
   (void)data;
   (void)size;
   return KD_OK;
}

void kd_config_load(kd_config_t *config, nand_fs_t *nand)
{
   memset(config, 0, sizeof(*config));
   config->nand = nand;
}

void kd_config_save(kd_config_t *config)
{
   (void)config;
}

uint64_t kd_config_id(const kd_config_t *config)
{
   (void)config;
   return 1;
}

kd_stage_t kd_config_stage(const kd_config_t *config)
{
   (void)config;
   return KD_STAGE_REGISTERED;
}

void kd_config_set_stage(kd_config_t *config, kd_stage_t stage)
{
   (void)config;
   (void)stage;
}

void kd_config_set_id(kd_config_t *config, uint64_t id)
{
   (void)config;
   (void)id;
}

uint32_t kd_config_id_generation(const kd_config_t *config)
{
   (void)config;
   return 0;
}

void kd_config_set_login(kd_config_t *config, const char *password, const char *check_id)
{
   (void)config;
   (void)password;
   (void)check_id;
}

void kd_copy_text(const char *text, size_t text_size, char *out, size_t out_size)
{
   (void)text;
   (void)text_size;
   (void)out_size;
   out[0] = '\0';
}

void kd_mails_init(kd_mails_t *mails, nand_fs_t *nand)
{
   memset(mails, 0, sizeof(*mails));
   mails->nand = nand;
}

bool kd_mails_load(kd_mails_t *mails)
{
   (void)mails;
   return true;
}

void kd_mails_save(const kd_mails_t *mails)
{
   (void)mails;
}

uint32_t kd_mails_to_send(const kd_mails_t *mails, uint32_t entries[KD_MAX_SENT_MAILS])
{
   (void)mails;
   entries[0] = 0;
   return 1;
}

uint32_t kd_mails_id(const kd_mails_t *mails, uint32_t entry)
{
   (void)mails;
   return entry + 1;
}

uint32_t kd_mails_size(const kd_mails_t *mails, uint32_t entry)
{
   (void)mails;
   (void)entry;
   return 4;
}

kd_error_t kd_mails_read(const kd_mails_t *mails, uint32_t entry, void *out)
{
   (void)mails;
   (void)entry;
   memset(out, 0, 4);
   return KD_OK;
}

kd_error_t kd_mails_delete(kd_mails_t *mails, uint32_t entry)
{
   (void)mails;
   (void)entry;
   return KD_OK;
}

void kd_downloads_init(kd_downloads_t *downloads, nand_fs_t *nand)
{
   memset(downloads, 0, sizeof(*downloads));
   downloads->nand = nand;
}

bool kd_downloads_load(kd_downloads_t *downloads)
{
   (void)downloads;
   return false;
}

void kd_downloads_save(const kd_downloads_t *downloads)
{
   (void)downloads;
}

bool kd_downloads_find_due(const kd_downloads_t *downloads, uint64_t time, uint32_t *entry,
      int32_t *subtask)
{
   (void)downloads;
   (void)time;
   (void)entry;
   (void)subtask;
   return false;
}

bool kd_downloads_exists(const kd_downloads_t *downloads, uint32_t entry)
{
   (void)downloads;
   (void)entry;
   return false;
}

void kd_downloads_set_done(kd_downloads_t *downloads, uint32_t entry, int32_t subtask,
      uint64_t time, bool has_succeeded)
{
   (void)downloads;
   (void)entry;
   (void)subtask;
   (void)time;
   (void)has_succeeded;
}

bool kd_downloads_is_encrypted(const kd_downloads_t *downloads, uint32_t entry)
{
   (void)downloads;
   (void)entry;
   return false;
}

bool kd_downloads_is_signed(const kd_downloads_t *downloads, uint32_t entry)
{
   (void)downloads;
   (void)entry;
   return false;
}

bool kd_downloads_key(const kd_downloads_t *downloads, uint32_t entry, uint8_t *key)
{
   (void)downloads;
   (void)entry;
   (void)key;
   return false;
}

void kd_downloads_url(const kd_downloads_t *downloads, uint32_t entry, int32_t subtask, char *out)
{
   (void)downloads;
   (void)entry;
   (void)subtask;
   out[0] = '\0';
}

void kd_downloads_vff_path(const kd_downloads_t *downloads, uint32_t entry, char *out)
{
   (void)downloads;
   (void)entry;
   out[0] = '\0';
}

void kd_downloads_name(const kd_downloads_t *downloads, uint32_t entry, int32_t subtask,
      char *out)
{
   (void)downloads;
   (void)entry;
   (void)subtask;
   out[0] = '\0';
}

/* Emulated memory */

static bool is_ram(uint32_t address, size_t size)
{
   return address <= RAM_SIZE && size <= RAM_SIZE - address;
}

uint8_t *mem_get_pointer_for_range(const memory_manager_t *mem, uint32_t address, size_t size)
{
   (void)mem;
   return is_ram(address, size) ? s_ram + address : NULL;
}

uint8_t *mem_get_pointer_and_size(const memory_manager_t *mem, uint32_t address, size_t *size)
{
   (void)mem;
   *size = is_ram(address, 0) ? RAM_SIZE - address : 0;
   return *size ? s_ram + address : NULL;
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

uint64_t mem_read_u64(const memory_manager_t *mem, uint32_t address)
{
   return ((uint64_t)mem_read_u32(mem, address) << 32) | mem_read_u32(mem, address + 4);
}

void mem_write_u8(memory_manager_t *mem, uint8_t var, uint32_t address)
{
   (void)mem;
   s_ram[address % RAM_SIZE] = var;
}

void mem_write_u32(memory_manager_t *mem, uint32_t var, uint32_t address)
{
   (void)mem;
   if (is_ram(address, 4))
      common_write_be32(s_ram + address, var);
}

void mem_write_u64(memory_manager_t *mem, uint64_t var, uint32_t address)
{
   mem_write_u32(mem, (uint32_t)(var >> 32), address);
   mem_write_u32(mem, (uint32_t)var, address + 4);
}

/* ---- The server. Each byte of a stream is known from where it is. */

typedef struct client
{
   int fd;
   uint32_t sent;
   uint32_t received;
   bool is_other; /* the title went back to another time */
   bool is_open;
} client_t;

#define MAX_CLIENTS 512
static client_t s_clients[MAX_CLIENTS];
static uint32_t s_num_clients;
static bool s_is_other; /* what the title's next connection is not */
static int s_listener;
static uint16_t s_port; /* in network order */

static uint8_t stream_byte(uint32_t at)
{
   return (uint8_t)(at * 7 + (at >> 8) * 3);
}

static void set_nonblocking(int fd)
{
#ifdef _WIN32
   u_long non_block = 1;
   ioctlsocket(fd, FIONBIO, &non_block);
#else
   fcntl(fd, F_SETFL, O_NONBLOCK);
#endif
}

static bool would_block_here(void)
{
#ifdef _WIN32
   return WSAGetLastError() == WSAEWOULDBLOCK;
#else
   return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

static void run_client(client_t *client, uint32_t total_sent)
{
   uint8_t data[1024];
   uint32_t i;
   int size;

   while ((size = (int)recv(client->fd, (char*)data, sizeof(data), 0)) > 0)
   {
      for (i = 0; i < (uint32_t)size && !client->is_other; i++)
      {
         if (data[i] != stream_byte(client->received + i))
         {
            expect("a byte the server got", data[i], stream_byte(client->received + i));
            client->is_other = true;
         }
      }
      client->received += (uint32_t)size;
   }
   if (size == 0 || !would_block_here())
   {
      if (!client->is_other)
         expect("how much the server got", size == 0 ? client->received : 0xffffffff, total_sent);
      host_socket_close(client->fd);
      client->is_open = false;
      return;
   }
   if (client->sent - client->received < 4 * MAX_RUN)
   {
      const uint32_t run = any() % MAX_RUN;
      for (i = 0; i < run; i++)
         data[i] = stream_byte(client->sent + i);
      size = (int)send(client->fd, (const char*)data, run, COMMON_SEND_FLAGS);
      if (size > 0)
         client->sent += (uint32_t)size;
   }
}

static void run_server(uint32_t total_sent)
{
   uint32_t i;
   int fd;
   while (s_num_clients < MAX_CLIENTS && (fd = (int)accept(s_listener, NULL, NULL)) >= 0)
   {
      client_t *const client = &s_clients[s_num_clients++];
      memset(client, 0, sizeof(*client));
      client->fd       = fd;
      client->is_open  = true;
      client->is_other = s_is_other; /* one from before can come late */
      set_nonblocking(fd);
   }
   for (i = 0; i < s_num_clients; i++)
   {
      if (s_clients[i].is_open)
         run_client(&s_clients[i], total_sent);
   }
}

static void start_server(void)
{
   struct sockaddr_in address;
   socklen_t length = sizeof(address);
   memset(&address, 0, sizeof(address));
   address.sin_family      = AF_INET;
   address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   s_listener              = (int)socket(AF_INET, SOCK_STREAM, 0);
   if (s_listener < 0 || bind(s_listener, (struct sockaddr*)&address, sizeof(address)) != 0
         || listen(s_listener, 16) != 0
         || getsockname(s_listener, (struct sockaddr*)&address, &length) != 0)
   {
      printf("FAIL: no socket to listen at\n");
      exit(1);
   }
   set_nonblocking(s_listener);
   s_port = address.sin_port;
}

/* ---- The title */

enum
{
   CONTROL, /* the connection's making and ending */
   RECEIVE,
   SEND,
   LOOK_UP,
   MAIL,
   NUM_REQUESTS
};

typedef enum phase
{
   PHASE_SOCKET,
   PHASE_MODE,
   PHASE_CONNECT,
   PHASE_SSL_NEW,
   PHASE_SSL_CONNECT,
   PHASE_HANDSHAKE,
   PHASE_RUNS,
   PHASE_ENDS,   /* it sends no more */
   PHASE_SSL_SHUTDOWN,
   PHASE_CLOSE
} phase_t;

typedef struct title
{
   uint32_t seed;
   bool is_waiting[NUM_REQUESTS];
   bool has_reply[NUM_REQUESTS];
   int32_t replies[NUM_REQUESTS];
   phase_t phase;
   bool is_ssl;
   bool is_nonblocking;
   bool is_polling;  /* what is waited for with RECEIVE */
   bool is_other;    /* the connection, as a client's */
   bool has_ended;   /* the server has no more */
   bool is_stopping; /* nothing new is begun */
   int32_t fd;
   uint32_t ssl_id;
   uint32_t sent;
   uint32_t sending;
   uint32_t received;
   uint32_t num_mails;
   uint32_t num_lookups;
   uint32_t lookup_type;
   uint32_t turns_waited;
   int64_t poll_end; /* when what polls is replied to, with nothing to receive */
} title_t;

static title_t s_title;
static ios_device_t *s_ip;
static ios_device_t *s_ssl;
static ios_device_t *s_kd;

static uint32_t some(uint32_t below)
{
   return step(&s_title.seed) % below;
}

void ios_kernel_reply_at(ios_kernel_t *ios, uint32_t address, int32_t value, ct_from_t from)
{
   const uint32_t which = address / REQUEST_SIZE - 1;
   (void)ios;
   (void)from;
   expect("a reply's request", address % REQUEST_SIZE, 0);
   if (which >= NUM_REQUESTS || !s_title.is_waiting[which] || s_title.has_reply[which])
   {
      expect("a reply that is not waited for", which, 0xffffffff);
      return;
   }
   s_title.has_reply[which] = true;
   s_title.replies[which]   = value;
}

void ios_kernel_reply(ios_kernel_t *ios, const ios_request_t *request, int32_t value)
{
   ios_kernel_reply_at(ios, request->address, value, CT_FROM_CPU);
}

void ios_device_init(ios_device_t *device, const ios_device_ops_t *ops, ios_kernel_t *kernel,
      const char *name, uint32_t type)
{
   (void)name;
   (void)type;
   device->ops    = ops;
   device->kernel = kernel;
}

ios_device_t *ios_kernel_find_device(const ios_kernel_t *ios, const char *name)
{
   (void)ios;
   return strstr(name, "/ip/") ? s_ip : s_kd;
}

static uint32_t request_of(uint32_t which)
{
   return (which + 1) * REQUEST_SIZE;
}

/* Of two buffers a request can have */
static uint32_t data_of(uint32_t which, uint32_t index)
{
   return 0x1000u + (which * 2 + index) * DATA_SIZE;
}

static void put(uint32_t address, uint32_t value)
{
   common_write_be32(s_ram + address, value);
}

static void begin(uint32_t which, uint32_t command, uint32_t number)
{
   const uint32_t address = request_of(which);
   memset(s_ram + address, 0, REQUEST_SIZE);
   put(address, command);
   put(address + 0x0c, number);
   s_title.is_waiting[which] = true;
   s_title.has_reply[which]  = false;
}

static void reply_at_once(uint32_t which, ios_reply_t reply)
{
   if (reply.has_reply)
      ios_kernel_reply_at(&s_kernel, request_of(which), reply.return_value, CT_FROM_CPU);
}

static void ioctl_to(ios_device_t *device, uint32_t which, uint32_t number, uint32_t in_size,
      uint32_t out_size)
{
   const uint32_t address = request_of(which);
   ios_ioctl_request_t request;
   begin(which, IPC_CMD_IOCTL, number);
   put(address + 0x10, data_of(which, 0));
   put(address + 0x14, in_size);
   put(address + 0x18, data_of(which, 1));
   put(address + 0x1c, out_size);
   request = ios_ioctl_request_at(&s_memory, address);
   reply_at_once(which, device->ops->ioctl(device, &request));
}

/* vectors has the address and the size of each */
static void ioctlv_to(ios_device_t *device, uint32_t which, uint32_t number, uint32_t num_in,
      uint32_t num_io, const uint32_t *vectors)
{
   const uint32_t address = request_of(which);
   ios_ioctlv_request_t request;
   uint32_t i;
   begin(which, IPC_CMD_IOCTLV, number);
   put(address + 0x10, num_in);
   put(address + 0x14, num_io);
   put(address + 0x18, address + 0x40);
   for (i = 0; i < (num_in + num_io) * 2; i++)
      put(address + 0x40 + i * 4, vectors[i]);
   ios_read_ioctlv_request(&request, &s_memory, address);
   reply_at_once(which, device->ops->ioctlv(device, &request));
}

/* An SSL command: its result is at the start of the second buffer, its ID behind that */
static void ssl_to(uint32_t which, uint32_t number, uint32_t in, uint32_t in_size, uint32_t io,
      uint32_t io_size)
{
   const uint32_t result = data_of(which, 1);
   uint32_t vectors[8];
   put(result + 0x20, number == 1 ? 0 : s_title.ssl_id);
   vectors[0] = result;
   vectors[1] = 4;
   vectors[2] = in;
   vectors[3] = in_size;
   vectors[4] = result + 0x20;
   vectors[5] = 4;
   vectors[6] = io;
   vectors[7] = io_size;
   ioctlv_to(s_ssl, which, number, 2, 2, vectors);
}

/* The reply there is, which an SSL command has in memory */
static bool take_reply(uint32_t which, bool is_ssl, int32_t *value)
{
   if (!s_title.has_reply[which])
      return false;
   s_title.has_reply[which]  = false;
   s_title.is_waiting[which] = false;
   *value                    = s_title.replies[which];
   if (is_ssl && *value == 0)
      *value = (int32_t)common_read_be32(s_ram + data_of(which, 1));
   return true;
}

static bool is_ssl_phase(phase_t phase)
{
   return phase == PHASE_SSL_NEW || phase == PHASE_SSL_CONNECT || phase == PHASE_HANDSHAKE
         || phase == PHASE_SSL_SHUTDOWN;
}

static void begin_control(void)
{
   const uint32_t in = data_of(CONTROL, 0);

   put(in, (uint32_t)s_title.fd);
   switch (s_title.phase)
   {
      case PHASE_SOCKET:
         if (s_title.is_stopping)
            return;
         s_title.is_ssl         = some(3) == 0;
         s_title.is_nonblocking = some(2) == 0;
         s_title.is_other       = false;
         if (!libretro_is_taken_back())
            s_is_other = false;
         s_title.has_ended      = false;
         s_title.sent           = 0;
         s_title.sending        = 0;
         s_title.received       = 0;
         s_title.ssl_id         = 0;
         put(in, 2);
         put(in + 4, 1);
         put(in + 8, 0);
         ioctl_to(s_ip, CONTROL, 15, 12, 0);
         break;
      case PHASE_MODE:
         put(in + 4, 4);
         put(in + 8, s_title.is_nonblocking ? 4 : 0);
         ioctl_to(s_ip, CONTROL, IOS_SO_FCNTL, 12, 0);
         break;
      case PHASE_CONNECT:
         s_ram[in + 8] = 8;
         s_ram[in + 9] = 2;
         memcpy(s_ram + in + 10, &s_port, 2);
         put(in + 12, INADDR_LOOPBACK);
         ioctl_to(s_ip, CONTROL, IOS_SO_CONNECT, 16, 0);
         break;
      case PHASE_SSL_NEW:
         strcpy((char*)s_ram + in, "server");
         ssl_to(CONTROL, 1, 0, 0, in, 64);
         break;
      case PHASE_SSL_CONNECT:
         ssl_to(CONTROL, 2, 0, 0, in, 4);
         break;
      case PHASE_HANDSHAKE:
         ssl_to(CONTROL, IOS_SSL_DOHANDSHAKE, 0, 0, 0, 0);
         break;
      case PHASE_RUNS:
         if (!s_title.is_waiting[SEND] && (s_title.is_other || s_title.is_stopping || !some(60)))
         {
            put(in + 4, 1);
            s_title.phase = PHASE_ENDS;
            ioctl_to(s_ip, CONTROL, 14, 8, 0);
         }
         break;
      case PHASE_ENDS:
         if (s_title.has_ended || s_title.is_other)
            s_title.phase = s_title.ssl_id ? PHASE_SSL_SHUTDOWN : PHASE_CLOSE;
         break;
      case PHASE_SSL_SHUTDOWN:
         ssl_to(CONTROL, 6, 0, 0, 0, 0);
         break;
      case PHASE_CLOSE:
         ioctl_to(s_ip, CONTROL, 3, 4, 0);
         break;
   }
}

static void run_control(void)
{
   int32_t value;

   if (!s_title.is_waiting[CONTROL])
   {
      begin_control();
      return;
   }
   if (!take_reply(CONTROL, is_ssl_phase(s_title.phase), &value))
      return;
   switch (s_title.phase)
   {
      case PHASE_SOCKET:
         expect("a socket", value < 0, 0);
         s_title.fd    = value;
         s_title.phase = PHASE_MODE;
         break;
      case PHASE_MODE:
         s_title.phase = PHASE_CONNECT;
         break;
      case PHASE_CONNECT:
         if (value == -SO_EINPROGRESS || value == -SO_EALREADY)
            break;
         if (!s_title.is_other && value != -SO_EISCONN)
            expect("the connect", (uint32_t)value, 0);
         s_title.phase = s_title.is_ssl ? PHASE_SSL_NEW : PHASE_RUNS;
         break;
      case PHASE_SSL_NEW:
         expect("an SSL connection", value < 1, 0);
         s_title.ssl_id = (uint32_t)value;
         s_title.phase  = PHASE_SSL_CONNECT;
         break;
      case PHASE_SSL_CONNECT:
         s_title.phase = PHASE_HANDSHAKE;
         break;
      case PHASE_HANDSHAKE:
         if (value == SSL_ERR_RAGAIN)
            break;
         if (!s_title.is_other)
            expect("the handshake", (uint32_t)value, SSL_OK);
         s_title.phase = PHASE_RUNS;
         break;
      case PHASE_SSL_SHUTDOWN:
         s_title.phase = PHASE_CLOSE;
         break;
      case PHASE_CLOSE:
         s_title.phase = PHASE_SOCKET;
         s_title.fd    = -1;
         break;
      default:
         break;
   }
}

static void begin_receive(void)
{
   const uint32_t data = data_of(RECEIVE, 0);
   uint32_t vectors[6];

   if (s_title.is_ssl)
   {
      ssl_to(RECEIVE, IOS_SSL_READ, data, 1 + some(MAX_RUN), 0, 0);
      return;
   }
   if (some(3) == 0)
   {
      const uint32_t poll = data_of(RECEIVE, 1);
      s_title.is_polling  = true;
      put(data, 0);
      put(data + 4, some(200));
      s_title.poll_end = core_clock_now() + DT_FROM_MS(common_read_be32(s_ram + data + 4));
      put(poll, (uint32_t)s_title.fd);
      put(poll + 4, 1);
      put(poll + 8, 0);
      ioctl_to(s_ip, RECEIVE, 11, 8, 12);
      return;
   }
   put(data_of(RECEIVE, 1), (uint32_t)s_title.fd);
   put(data_of(RECEIVE, 1) + 4, some(2) ? 4 : 0);
   vectors[0] = data_of(RECEIVE, 1);
   vectors[1] = 8;
   vectors[2] = data;
   vectors[3] = 1 + some(MAX_RUN);
   vectors[4] = 0;
   vectors[5] = 0;
   ioctlv_to(s_ip, RECEIVE, IOS_SO_RECVFROM, 1, 2, vectors);
}

static void run_receive(void)
{
   const uint8_t *const data = s_ram + data_of(RECEIVE, 0);
   int32_t value;
   int32_t i;

   if (!s_title.is_waiting[RECEIVE])
   {
      if ((s_title.phase == PHASE_RUNS || s_title.phase == PHASE_ENDS) && !s_title.has_ended
            && !s_title.is_other)
         begin_receive();
      return;
   }
   if (!take_reply(RECEIVE, s_title.is_ssl, &value))
      return;
   if (s_title.is_polling)
   {
      s_title.is_polling = false;
      if (value == 0)
         expect("a poll without anything ends before its time",
               core_clock_now() < s_title.poll_end, 0);
      return;
   }
   if (s_title.is_other || (s_title.is_ssl ? value == SSL_ERR_RAGAIN : value == -SO_EAGAIN))
      return;
   if (value == (s_title.is_ssl ? SSL_ERR_ZERO : 0))
   {
      s_title.has_ended = true;
      return;
   }
   expect("what the title receives", value < 0 ? (uint32_t)value : 0, 0);
   for (i = 0; i < value; i++)
   {
      if (data[i] != stream_byte(s_title.received + (uint32_t)i))
      {
         expect("a byte the title got", data[i], stream_byte(s_title.received + (uint32_t)i));
         break;
      }
   }
   s_title.received += value > 0 ? (uint32_t)value : 0;
}

static void run_send(void)
{
   const uint32_t data = data_of(SEND, 0);
   uint32_t vectors[4];
   int32_t value;
   uint32_t i;

   if (s_title.is_waiting[SEND])
   {
      if (!take_reply(SEND, s_title.is_ssl, &value))
         return;
      if (!s_title.is_other && value != (s_title.is_ssl ? SSL_ERR_WAGAIN : -SO_EAGAIN))
      {
         expect("what was sent", value < 1 ? (uint32_t)value : 0, 0);
         s_title.sent += (uint32_t)value;
      }
      return;
   }
   if (s_title.phase != PHASE_RUNS || s_title.is_other || s_title.is_waiting[CONTROL] || some(3))
      return;
   s_title.sending = 1 + some(MAX_RUN);
   for (i = 0; i < s_title.sending; i++)
      s_ram[data + i] = stream_byte(s_title.sent + i);
   if (s_title.is_ssl)
   {
      ssl_to(SEND, IOS_SSL_WRITE, 0, 0, data, s_title.sending);
      return;
   }
   put(data_of(SEND, 1), (uint32_t)s_title.fd);
   put(data_of(SEND, 1) + 4, some(2) ? 4 : 0);
   put(data_of(SEND, 1) + 8, 0);
   vectors[0] = data;
   vectors[1] = s_title.sending;
   vectors[2] = data_of(SEND, 1);
   vectors[3] = 0x14;
   ioctlv_to(s_ip, SEND, IOS_SO_SENDTO, 2, 0, vectors);
}

/* Addresses, as text, for each of the ways there are */
static void run_lookup(void)
{
   const uint32_t in  = data_of(LOOK_UP, 0);
   const uint32_t out = data_of(LOOK_UP, 1);
   int32_t value;
   uint32_t at;

   if (!s_title.is_waiting[LOOK_UP])
   {
      uint32_t vectors[8];
      if (s_title.is_stopping || some(4))
         return;
      memset(s_ram + out, 0x55, 0x834);
      strcpy((char*)s_ram + in, "127.0.0.1");
      s_title.lookup_type = some(3);
      if (s_title.lookup_type == 0)
         ioctl_to(s_ip, LOOK_UP, 21, 10, 4);
      else if (s_title.lookup_type == 1)
         ioctl_to(s_ip, LOOK_UP, 17, 10, 0x460);
      else
      {
         memset(vectors, 0, sizeof(vectors));
         vectors[0] = in;
         vectors[1] = 10;
         vectors[6] = out;
         vectors[7] = 0x834;
         ioctlv_to(s_ip, LOOK_UP, 24, 3, 1, vectors);
      }
      return;
   }
   if (!take_reply(LOOK_UP, false, &value))
      return;
   at = out;
   if (s_title.lookup_type == 1)
      at = common_read_be32(s_ram + (common_read_be32(s_ram + out + 12) % RAM_SIZE)) % RAM_SIZE;
   else if (s_title.lookup_type == 2)
      at = (common_read_be32(s_ram + out + 0x18) + 4) % RAM_SIZE;
   expect("a lookup", (uint32_t)value, s_title.lookup_type == 0);
   expect("the address looked up", common_read_be32(s_ram + at), INADDR_LOOPBACK);
   s_title.num_lookups++;
}

static void run_mail(void)
{
   int32_t value;
   if (!s_title.is_waiting[MAIL])
   {
      if (!s_title.is_stopping && some(8) == 0)
      {
         put(data_of(MAIL, 1), 0x55);
         ioctl_to(s_kd, MAIL, 0x0b, 0, 32);
      }
      return;
   }
   if (!take_reply(MAIL, false, &value))
      return;
   expect("the mail's result", common_read_be32(s_ram + data_of(MAIL, 1)), KD_OK);
   s_title.num_mails++;
}

static void run_title(void)
{
   uint32_t turns = 1 + some(8);
   uint32_t i;
   while (turns--)
   {
      s_ip->ops->update(s_ip);
      s_kd->ops->update(s_kd);
      run_control();
      run_receive();
      run_send();
      run_lookup();
      run_mail();
   }
   for (i = 0; i < NUM_REQUESTS && !s_title.is_waiting[i];)
      i++;
   s_title.turns_waited = i == NUM_REQUESTS ? 0 : s_title.turns_waited + 1;
}

/* ---- Sessions and states */

typedef struct saved
{
   uint8_t bytes[STATE_SIZE];
   uint8_t ram[RAM_SIZE];
   title_t title;
} saved_t;

static void do_state(saved_t *state, enum pointer_wrap_mode mode, bool is_rewound)
{
   uint8_t *at = state->bytes;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, STATE_SIZE, mode);
   ios_sockets_do_state(s_kernel.sockets, &p);
   ios_network_do_state(&s_kernel, &p, is_rewound);
   expect("the state's mode", p.mode, mode);
}

static void save(saved_t *state)
{
   memcpy(state->ram, s_ram, RAM_SIZE);
   state->title = s_title;
   do_state(state, POINTER_WRAP_WRITE, true);
}

static void load(saved_t *state, bool is_rewound)
{
   memcpy(s_ram, state->ram, RAM_SIZE);
   s_title = state->title;
   do_state(state, POINTER_WRAP_READ, is_rewound);
}

static void start_session(void)
{
   s_kernel.memory  = &s_memory;
   s_kernel.sockets = ios_sockets_new(&s_kernel);
   s_kd             = ios_kd_device_new(&s_kernel, NULL);
   s_ip             = ios_ip_top_device_new(&s_kernel);
   s_ssl            = ios_ssl_device_new(&s_kernel);
}

static void end_session(void)
{
   s_ssl->ops->destroy(s_ssl);
   s_ip->ops->destroy(s_ip);
   s_kd->ops->destroy(s_kd);
   ios_sockets_free(s_kernel.sockets);
}

/* The title goes back to another time, and the server does not */
static void go_back(saved_t *state)
{
   uint32_t i;
   run_server(s_title.sent);
   if (any() % 2)
   {
      end_session();
      start_session();
   }
   load(state, false);
   s_title.is_other = true;
   s_is_other       = true;
   for (i = 0; i < s_num_clients; i++)
      s_clients[i].is_other = true;
}

static void run_ahead(saved_t *state)
{
   uint32_t fields = 1 + any() % 3;
   save(state);
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 1);
   if (any() % 2)
      s_title.seed ^= 0x5a5a5a5a;
   while (fields--)
   {
      run_title();
      if (any() % 2)
         retro_sleep(0);
   }
   retro_atomic_store_release_int(&libretro_field_is_taken_back, 0);
   load(state, true);
}

static void run_field(saved_t *state, bool runs_ahead)
{
   frame_clock_advance(16667);
   run_title();
   if (runs_ahead)
      run_ahead(state);
   run_server(s_title.sent);
   if (any() % 4 == 0)
      retro_sleep(0);
}

/* Before and after an update, as the request has it */
static void expect_reply(const char *what, uint32_t which, bool is_ssl, int32_t expected)
{
   int32_t value = 0x55555555;
   if (!take_reply(which, is_ssl, &value))
   {
      s_ip->ops->update(s_ip);
      s_kd->ops->update(s_kd);
      if (!take_reply(which, is_ssl, &value))
         value = 0x55555555;
   }
   expect(what, (uint32_t)value, (uint32_t)expected);
}

/* A netplay session begins at some time or other: what waited ends with the next update, and from
 * then on a request has the same reply on every machine, in the same update */
static void check_netplay(void)
{
   static saved_t state;
   uint32_t i, fields, sizes;
   uint32_t vectors[8];

   start_session();
   memset(&s_title, 0, sizeof(s_title));
   s_title.seed = s_seed ^ 0x777u;
   s_title.fd   = -1;
   s_is_other   = false;
   for (fields = any() % 200; fields; fields--)
      run_field(&state, false);
   s_is_other = true;
   for (i = 0; i < s_num_clients; i++)
      s_clients[i].is_other = true;
   retro_atomic_store_release_int(&libretro_session_is_on, 1);
   s_ip->ops->update(s_ip);
   s_kd->ops->update(s_kd);
   for (i = 0; i < NUM_REQUESTS; i++)
      expect("a request that waits in a netplay session",
            s_title.is_waiting[i] && !s_title.has_reply[i] ? i : 0xffffffff, 0xffffffff);
   memset(s_title.is_waiting, 0, sizeof(s_title.is_waiting));
   memset(s_title.has_reply, 0, sizeof(s_title.has_reply));
   s_title.ssl_id = 1;

   put(data_of(CONTROL, 0), 2);
   put(data_of(CONTROL, 0) + 4, 1);
   put(data_of(CONTROL, 0) + 8, 0);
   ioctl_to(s_ip, CONTROL, 15, 12, 0);
   expect_reply("a socket in a netplay session", CONTROL, false, -SO_ENETDOWN);
   put(data_of(CONTROL, 0), 0);
   ioctl_to(s_ip, CONTROL, 3, 4, 0);
   expect_reply("a close in a netplay session", CONTROL, false, -SO_EBADF);
   ioctl_to(s_ip, CONTROL, IOS_SO_CONNECT, 16, 0);
   expect_reply("a connect in a netplay session", CONTROL, false, -SO_EBADF);
   ioctl_to(s_ip, CONTROL, 16, 0, 0);
   expect_reply("the address in a netplay session", CONTROL, false, 0);
   ssl_to(CONTROL, 1, 0, 0, data_of(CONTROL, 0), 64);
   expect_reply("an SSL connection in a netplay session", CONTROL, true, SSL_ERR_FAILED);
   ssl_to(CONTROL, IOS_SSL_DOHANDSHAKE, 0, 0, 0, 0);
   expect_reply("a handshake in a netplay session", CONTROL, true, SSL_ERR_ID);

   put(data_of(RECEIVE, 0), 0);
   put(data_of(RECEIVE, 0) + 4, 5000);
   put(data_of(RECEIVE, 1), 0);
   put(data_of(RECEIVE, 1) + 4, 1);
   put(data_of(RECEIVE, 1) + 8, 0);
   ioctl_to(s_ip, RECEIVE, 11, 8, 12);
   expect_reply("a poll in a netplay session", RECEIVE, false, 0);

   strcpy((char*)s_ram + data_of(LOOK_UP, 0), "127.0.0.1");
   ioctl_to(s_ip, LOOK_UP, 21, 10, 4);
   expect_reply("an address in a netplay session", LOOK_UP, false, 0);
   ioctl_to(s_ip, LOOK_UP, 17, 10, 0x460);
   expect_reply("a host in a netplay session", LOOK_UP, false, -1);
   memset(vectors, 0, sizeof(vectors));
   vectors[0] = data_of(LOOK_UP, 0);
   vectors[1] = 10;
   vectors[6] = data_of(LOOK_UP, 1);
   vectors[7] = 0x834;
   ioctlv_to(s_ip, LOOK_UP, 24, 3, 1, vectors);
   expect_reply("the addresses in a netplay session", LOOK_UP, false, -305);

   ioctl_to(s_kd, MAIL, 0x0b, 0, 32);
   expect_reply("a mail in a netplay session", MAIL, false, 0);
   expect("its result", common_read_be32(s_ram + data_of(MAIL, 1)), (uint32_t)KD_ERR_SERVER);

   /* Nothing of it is in the state, but who made it */
   save(&state);
   for (i = 16, sizes = 0; i < 64; i++)
      sizes += state.bytes[i];
   expect("what a netplay session's state has of the network", sizes, 0);
   retro_atomic_store_release_int(&libretro_session_is_on, 0);
   end_session();
   run_server(s_title.sent);
}

int main(int argc, char **argv)
{
   static saved_t ahead;
   static saved_t kept;
   const uint32_t seed = argc > 1 ? (uint32_t)atoi(argv[1]) : 1;
   const bool goes_back = seed % 2 == 0;
   uint32_t num_open    = 0;
   uint32_t i;
#ifdef _WIN32
   WSADATA data;
   WSAStartup(MAKEWORD(2, 2), &data);
#endif

   s_seed = seed * 0x9e3779b9u | 1;
   start_server();
   start_session();
   s_title.seed = s_seed ^ 0x12345678u;
   s_title.fd   = -1;
   save(&kept);
   for (i = 0; i < MAX_TURNS && s_failures < 20; i++)
   {
      if (goes_back && any() % 40 == 0)
         save(&kept);
      if (goes_back && any() % 50 == 0)
         go_back(&kept);
      run_field(&ahead, any() % 4 != 0);
   }

   s_title.is_stopping  = true;
   s_title.turns_waited = 0;
   for (i = 0; i < 2000 && (s_title.turns_waited || s_title.phase != PHASE_SOCKET || i < 10); i++)
   {
      run_field(&ahead, false);
      if (i > 500)
         retro_sleep(1);
   }
   for (i = 0; i < NUM_REQUESTS; i++)
      expect("a request without a reply", s_title.is_waiting[i] ? i : 0xffffffff, 0xffffffff);
   expect("the connection's end", s_title.phase, PHASE_SOCKET);
   run_server(s_title.sent);
   for (i = 0; i < s_num_clients; i++)
      num_open += s_clients[i].is_open;
   expect("the connections left open", num_open, 0);
   expect("whether any was made", s_num_clients > 3, 1);
   expect("whether any name was looked up", s_title.num_lookups > 0, 1);
   if (!goes_back)
      expect("the mails the server got", (uint32_t)retro_atomic_load_acquire_int(&s_mails),
            s_title.num_mails);
   if (getenv("VERBOSE"))
      printf("%u connections, %u lookups, %u mails\n", (unsigned)s_num_clients,
            (unsigned)s_title.num_lookups, (unsigned)s_title.num_mails);
   end_session();
   check_netplay();
   host_socket_close(s_listener);
   return s_failures ? 1 : 0;
}
