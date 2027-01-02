/* The Wii's NAND, its SD card and a file that is opened for each write, while a frontend runs
 * ahead: nand.sh builds this with them and runs it. Files are made, written, moved and deleted by
 * chance, held states are made in between, released and gone back to, forwards as well, and all
 * that is there then has to be what there was.
 *
 *    nand <directory> [rounds] [seed]
 *    nand <directory> lasting <left>
 *
 * The second writes files as titles do, with powerloss.c loaded, which has in left what a power
 * loss would leave of them: all, once nothing is written for a while, and nothing before. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/LastingFiles.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/ParallelFor.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/HW/MemmapC.h"
#include "Core/HeldFile.h"
#include "Core/HeldLog.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/SDIO/SdioDevice.h"
#include "VideoCommon/HeldStates.h"

#define RAM_SIZE 0x40000u
#define AT_IN 0x100u
#define AT_OUT 0x200u
#define AT_DATA 0x1000u
#define CARD_SIZE 0x20000u
#define STATES 5
#define STATE_SIZE 0x4000u
#define TEXT_SIZE 0x80000u

static u8 s_ram[RAM_SIZE];
static struct ios_kernel s_kernel;
static char s_card_path[1024];
static char s_root[1024];
static nand_fs_t *s_nand;
static ios_device_t *s_sd;
static held_file_t s_file_undo;
static char s_file_path[1024];
static bool s_is_there[HELD_STATES];
static bool s_is_sharing;
static u32 s_current = HELD_STATE_NONE;
static int s_failures;

/* What there was: the NAND as text, a line for each file, and the card */
struct snapshot
{
   u8 state[STATE_SIZE];
   u32 fds[16];
   u32 num_fds;
   u32 text_size;
   char text[TEXT_SIZE];
   u8 card[CARD_SIZE];
};
static struct snapshot s_snapshots[STATES + 1]; /* the last is not held */
static struct snapshot s_now;
static u8 s_file[0x4000];

/* ---- What the core has */

bool held_state_is_there(u32 index) { return index < HELD_STATES && s_is_there[index]; }
u32 held_state_current_index(void) { return s_current; }

void parallel_for(size_t count, parallel_for_fn fn, void *ctx)
{
   size_t i;
   for (i = 0; i < count; i++)
      fn(ctx, i);
}

retro_atomic_64_t common_config_version = { 1 };
config_bool_t MAIN_ALLOW_SD_WRITES;
config_bool_t MAIN_WII_SD_CARD;

bool config_reread_bool(config_bool_t *setting)
{
   (void)setting;
   return true;
}

size_t cpu_config_add_callback(void (*func)(void *user), void *user)
{
   (void)func;
   (void)user;
   return 0;
}

void cpu_config_remove_callback(size_t id) { (void)id; }

bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no;
   (void)style;
   (void)log_type;
   (void)file;
   (void)line;
   (void)format;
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

u32 mem_read_u32(const memory_manager_t *memory, u32 address)
{
   (void)memory;
   return common_read_be32(&s_ram[address]);
}

void mem_write_u32(memory_manager_t *memory, u32 value, u32 address)
{
   (void)memory;
   common_write_be32(&s_ram[address], value);
}

void mem_memset(memory_manager_t *memory, u32 address, u8 value, size_t size)
{
   (void)memory;
   memset(&s_ram[address], value, size);
}

u8 *mem_get_pointer_for_range(const memory_manager_t *memory, u32 address, size_t size)
{
   (void)memory;
   return address + size <= RAM_SIZE ? &s_ram[address] : NULL;
}

void ios_device_init(ios_device_t *device, const ios_device_ops_t *ops, ios_kernel_t *kernel,
      const char *name, uint32_t type)
{
   (void)name;
   device->ops    = ops;
   device->kernel = kernel;
   device->type   = type;
}

ios_reply_t ios_device_open(ios_device_t *device)
{
   ios_reply_t reply;
   memset(&reply, 0, sizeof(reply));
   device->is_active = true;
   return reply;
}

ios_reply_t ios_device_close(ios_device_t *device)
{
   ios_reply_t reply;
   memset(&reply, 0, sizeof(reply));
   device->is_active = false;
   return reply;
}

void ios_device_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   pointer_wrap_do_bool(p, &device->is_active);
}

void ios_kernel_reply_at(ios_kernel_t *ios, uint32_t request, int32_t result, ct_from_t from)
{
   (void)ios;
   (void)request;
   (void)result;
   (void)from;
}

uint32_t ios_kernel_version(const ios_kernel_t *ios)
{
   (void)ios;
   return 58;
}

uint32_t ios_version_features(uint32_t version)
{
   (void)version;
   return 0;
}

bool common_sd_card_create(uint64_t disk_size_mb, const char *filename)
{
   (void)disk_size_mb;
   (void)filename;
   return false;
}

/* ---- Made-up numbers. No expression takes more than one: their order would be the compiler's. */

static u32 s_seed;

static u32 below(u32 limit)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return (u32)(((u64)s_seed * limit) >> 32);
}

/* ---- What there is */

static void fail(const char *what, unsigned round)
{
   if (s_failures++ < 20)
      printf("round %u: %s\n", round, what);
}

static void say(struct snapshot *to, const char *text)
{
   const size_t length = strlen(text);
   if (to->text_size + length >= TEXT_SIZE)
      abort();
   memcpy(&to->text[to->text_size], text, length + 1);
   to->text_size += (u32)length;
}

static void look_at(nand_fs_t *nand, struct snapshot *to, const char *path)
{
   nand_fs_metadata_t data;
   nand_fs_list_t list;
   char line[256];
   u32 i;
   if (nand_fs_get_metadata(nand, 0, 0, path, &data) != NAND_FS_SUCCESS)
   {
      say(to, "nothing at ");
      say(to, path);
      return;
   }
   sprintf(line, "%s %lx %x %x %x%x%x %d", path, (unsigned long)data.uid, data.gid,
         data.attribute, data.modes.owner, data.modes.group, data.modes.other, data.is_file);
   say(to, line);
   if (data.is_file)
   {
      /* through what has it open already, where something does */
      nand_fs_file_status_t status;
      u32 sum = 0;
      u32 got = 0;
      u32 fd;
      u32 i;
      if (nand_fs_open(nand, path, NAND_FS_READ, &fd) == NAND_FS_SUCCESS)
      {
         nand_fs_get_file_status(nand, fd, &status);
         if (status.size > sizeof(s_file)
               || nand_fs_read(nand, fd, s_file, status.size, &got) != NAND_FS_SUCCESS)
            say(to, " unreadable");
         nand_fs_close(nand, fd);
         for (i = 0; i < got; i++)
            sum = sum * 0x01000193u + s_file[i];
         sprintf(line, " %lx %lx", (unsigned long)got, (unsigned long)sum);
         say(to, line);
      }
      else
         say(to, " does not open");
   }
   say(to, "\n");
   if (data.is_file)
      return;
   nand_fs_read_directory(nand, 0, 0, path, &list);
   for (i = 0; i < list.count; i++)
   {
      sprintf(line, "%s/%s", path[1] ? path : "", list.names[i]);
      look_at(nand, to, line);
   }
   nand_fs_list_free(&list);
}

static void do_card(u32 command, u32 offset, u32 blocks)
{
   ios_ioctl_request_t request;
   memset(&request, 0, sizeof(request));
   request.request         = 7;
   request.buffer_in       = AT_IN;
   request.buffer_in_size  = 36;
   request.buffer_out      = AT_OUT;
   request.buffer_out_size = 16;
   mem_write_u32(s_kernel.memory, command, AT_IN);
   mem_write_u32(s_kernel.memory, offset, AT_IN + 12);
   mem_write_u32(s_kernel.memory, blocks, AT_IN + 16);
   mem_write_u32(s_kernel.memory, 512, AT_IN + 20);
   mem_write_u32(s_kernel.memory, AT_DATA, AT_IN + 24);
   s_sd->ops->ioctl(s_sd, &request);
}

static void look(struct snapshot *to)
{
   nand_fs_stats_t stats;
   char line[80];
   u32 i;
   to->text_size = 0;
   look_at(s_nand, to, "/");
   for (i = 0; i < 16; i++)
   {
      nand_fs_file_status_t status;
      if (nand_fs_get_file_status(s_nand, i, &status) != NAND_FS_SUCCESS)
         continue;
      sprintf(line, "open %u at %lx of %lx\n", (unsigned)i, (unsigned long)status.offset,
            (unsigned long)status.size);
      say(to, line);
   }
   nand_fs_get_stats(s_nand, &stats);
   /* not the clusters, as the host is told late how long a file that is open is */
   sprintf(line, "%lx used\n", (unsigned long)stats.used_inodes);
   say(to, line);
   {
      void *bytes  = NULL;
      int64_t file_size = 0;
      u32 sum      = 0;
      if (path_is_valid(s_file_path) && filestream_read_file(s_file_path, &bytes, &file_size))
      {
         for (i = 0; i < file_size; i++)
            sum = sum * 0x01000193u + ((u8*)bytes)[i];
         free(bytes);
         sprintf(line, "file %lx %lx\n", (unsigned long)file_size, (unsigned long)sum);
         say(to, line);
      }
   }
   do_card(0x12, 0, CARD_SIZE / 512); /* read blocks */
   memcpy(to->card, &s_ram[AT_DATA], CARD_SIZE);
}

/* ---- What happens to it */

static const char *const s_shared[] = {
   "/tmp", "/shared2", "/title/00010000/52535445/data"
};
#define TITLE (((u64)0x00010000 << 32) | 0x52535445)

static void any_path(char *path)
{
   static const char *const names[] = { "a", "b", "c", "d:e", "f*", "g" };
   u32 depth = 1 + below(3);
   *path     = '\0';
   if (s_is_sharing && below(4))
      strcpy(path, s_shared[below(3)]);
   else if (!below(3))
      strcpy(path, "/tmp");
   while (depth--)
   {
      strcat(path, "/");
      strcat(path, names[below(6)]);
   }
}

static bool is_shared_path(const char *path)
{
   u32 i;
   for (i = 0; i < 3; i++)
      if (!strncmp(path, s_shared[i], strlen(s_shared[i])))
         return true;
   return false;
}

static void change_nand(void)
{
   nand_fs_file_status_t status;
   nand_fs_metadata_t data;
   nand_fs_modes_t modes;
   char path[80];
   char to[80];
   u8 bytes[600];
   u32 moved;
   u32 fd = below(16);
   u32 size;
   u32 i;
   any_path(path);
   any_path(to);
   modes.owner = (u8)below(4);
   modes.group = (u8)below(4);
   modes.other = (u8)below(4);
   switch (below(9))
   {
      case 0:
         nand_fs_create_file(s_nand, 0, (u16)below(9), path, (u8)below(9), modes);
         break;
      case 1:
         nand_fs_create_directory(s_nand, 0, (u16)below(9), path, (u8)below(9), modes);
         break;
      case 2:
         if (!below(3))
            nand_fs_delete(s_nand, 0, 0, path);
         break;
      case 3:
         /* a file keeps its name */
         if (below(2))
            strcpy(strrchr(to, '/'), strrchr(path, '/'));
         /* one that is replaced while it is open is not in any state */
         for (i = 0; i < 16; i++)
            nand_fs_close(s_nand, i);
         /* Under /title what is in a directory would get deeper than a NAND goes, and a guest's
          * file does not go out of what is shared */
         if (!s_is_sharing || (nand_fs_get_metadata(s_nand, 0, 0, path, &data) == NAND_FS_SUCCESS
                  && data.is_file && (is_shared_path(to) || !is_shared_path(path))))
            nand_fs_rename(s_nand, 0, 0, path, to);
         break;
      case 4:
         nand_fs_set_metadata(s_nand, 0, path, below(3), (u16)below(9), (u8)below(9), modes);
         break;
      case 5:
         /* one is left to look with */
         if (nand_fs_get_file_status(s_nand, 12, &status) != NAND_FS_SUCCESS)
            nand_fs_open(s_nand, path, NAND_FS_READ_WRITE, &fd);
         break;
      case 6:
         nand_fs_close(s_nand, fd);
         break;
      case 7:
         nand_fs_seek(s_nand, fd, below(500), NAND_FS_SEEK_SET, &moved);
         break;
      default:
         size = below(sizeof(bytes));
         for (i = 0; i < size; i++)
            bytes[i] = (u8)below(256);
         nand_fs_write(s_nand, fd, bytes, size, &moved);
         break;
   }
}

static void write_card(void)
{
   const u32 blocks = 1 + below(8);
   u32 i;
   for (i = 0; i < blocks * 512; i++)
      s_ram[AT_DATA + i] = (u8)below(256);
   do_card(0x19, below(CARD_SIZE / 512 - blocks + 1) * 512, blocks); /* write blocks */
}

/* Some of it, or all of it anew */
static void write_file(void)
{
   u8 bytes[700];
   const u32 size    = below(sizeof(bytes));
   const bool is_new = !below(3) || !path_is_valid(s_file_path);
   const u32 offset  = is_new ? 0 : below(500);
   RFILE *file;
   u32 i;
   for (i = 0; i < size; i++)
      bytes[i] = (u8)below(256);
   held_file_keep(&s_file_undo, offset, is_new ? UINT64_MAX : size);
   file = rfile_open(s_file_path, is_new ? "wb" : "r+b");
   rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START);
   rfile_write(file, bytes, size);
   rfile_close(file);
}

static void do_state(u32 index, enum pointer_wrap_mode mode)
{
   u8 *at = s_snapshots[index].state;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, STATE_SIZE, mode);
   p.is_held    = index < STATES;
   p.is_rewound = true;
   s_current    = p.is_held ? index : HELD_STATE_NONE;
   nand_fs_do_state(s_nand, &p);
   s_sd->ops->do_state(s_sd, &p);
   held_file_do_state(&s_file_undo, &p);
   s_current = HELD_STATE_NONE;
   if (p.mode != mode)
      fail("a state failed", index);
}

static void expect_as_in(const char *what, const struct snapshot *then, unsigned round)
{
   look(&s_now);
   if (strcmp(s_now.text, then->text))
   {
      fail(what, round);
      if (getenv("SHOW") && s_failures == 1)
         printf("%s---- was\n%s", s_now.text, then->text);
   }
   if (memcmp(s_now.card, then->card, CARD_SIZE))
      fail("the card is not as it was", round);
}

static void change_all(void)
{
   u32 i;
   for (i = below(12); i > 0; i--)
      change_nand();
   if (below(2))
      write_card();
   if (below(2))
      write_file();
}

/* With a state that is not held, as a frontend does that does not say when it is done with one */
static void run_ahead(unsigned round)
{
   do_state(STATES, POINTER_WRAP_WRITE);
   look(&s_snapshots[STATES]);
   change_all();
   do_state(STATES, POINTER_WRAP_READ);
   expect_as_in("the NAND is not as before what was run ahead", &s_snapshots[STATES], round);
}

static void play(unsigned round)
{
   u32 steps = 60 + below(60);
   u32 i;
   while (steps--)
   {
      const u32 index = below(STATES);
      change_all();
      if (below(3) == 0)
         run_ahead(round);
      if (below(8) == 0)
         held_logs_forget_unheld();
      switch (below(4))
      {
         case 0:
            s_is_there[index] = true;
            do_state(index, POINTER_WRAP_WRITE);
            /* closes nothing and goes nowhere */
            look(&s_snapshots[index]);
            break;
         case 1:
            s_is_there[index] = false;
            break;
         default:
            if (!s_is_there[index])
               break;
            do_state(index, POINTER_WRAP_READ);
            expect_as_in("the NAND is not as it was", &s_snapshots[index], round);
            break;
      }
   }
   /* the next session finds it so */
   for (i = 0; i < 16; i++)
      nand_fs_close(s_nand, i);
   look(&s_now);
   if (round & 1)
      memset(s_is_there, 0, sizeof(s_is_there));
   nand_fs_free(s_nand);
   s_nand = nand_fs_new(s_root);
   look(&s_snapshots[0]);
   if (strcmp(s_now.text, s_snapshots[0].text))
   {
      fail("the next session has another NAND", round);
      if (getenv("SHOW") && s_failures == 1)
         printf("%s---- was\n%s", s_snapshots[0].text, s_now.text);
   }
   memset(s_is_there, 0, sizeof(s_is_there));
   strcpy(s_now.text, s_root);
   strcat(s_now.text, "/deleted-since-a-savestate");
   if (path_is_valid(s_now.text))
      fail("what was deleted is still there", round);
}

static void close_all(void)
{
   u32 i;
   for (i = 0; i < 16; i++)
      nand_fs_close(s_nand, i);
}

static void look_at_shared(struct snapshot *to)
{
   u32 i;
   to->text_size = 0;
   for (i = 0; i < 3; i++)
      look_at(s_nand, to, s_shared[i]);
}

static void load_shared(u8 *state, size_t size, bool is_host, unsigned round)
{
   pointer_wrap_t p;
   pointer_wrap_init(&p, &state, size, POINTER_WRAP_READ);
   p.is_shared   = true;
   p.is_outdated = is_host;
   nand_fs_do_state(s_nand, &p);
   if (p.mode != POINTER_WRAP_READ || state != p.ptr_end)
      fail("the host's state does not load", round);
}

static void expect_shared(const char *what, const struct snapshot *then, unsigned round)
{
   look_at_shared(&s_now);
   if (!strcmp(s_now.text, then->text))
      return;
   fail(what, round);
   if (getenv("SHOW") && s_failures == 1)
      printf("%s---- was\n%s", s_now.text, then->text);
}

static void change_many(void)
{
   u32 i;
   for (i = 0; i < 80; i++)
      change_nand();
   close_all();
}

/* One plays along in a session of another's: what the title has of the NAND is the host's, and
 * nothing of it gets into his own */
static void share(const char *directory, unsigned round)
{
   static const nand_fs_modes_t modes = { 3, 3, 3 };
   struct snapshot *const host_then   = &s_snapshots[0];
   struct snapshot *const own         = &s_snapshots[1];
   struct snapshot *const last        = &s_snapshots[2];
   nand_fs_t *const host_nand         = s_nand;
   char root[1100];
   char folder[1100];
   char guest[1200];
   u8 *state = NULL;
   u8 *at    = NULL;
   size_t size;
   pointer_wrap_t p;

   s_is_sharing = true;
   nand_fs_create_full_path(s_nand, 0, 0, "/title/00010000/52535445/data/x", 0, modes);
   nand_fs_create_directory(s_nand, 0, 0, s_shared[2], 0, modes);
   nand_fs_create_directory(s_nand, 0, 0, s_shared[1], 0, modes);
   change_many();
   nand_fs_set_shared_title(s_nand, TITLE);
   pointer_wrap_init(&p, &at, 0, POINTER_WRAP_MEASURE);
   p.is_shared = true;
   nand_fs_do_state(s_nand, &p);
   size  = (size_t)at;
   state = (u8*)malloc(size);
   at    = state;
   pointer_wrap_init(&p, &at, size, POINTER_WRAP_WRITE);
   p.is_shared = true;
   nand_fs_do_state(s_nand, &p);
   if (p.mode != POINTER_WRAP_WRITE || at != state + size)
      fail("a state for a guest is not as large as was said", round);
   look_at_shared(host_then);

   /* the host's own, loaded, changes nothing */
   change_many();
   look_at_shared(last);
   load_shared(state, size, true, round);
   expect_shared("the host's NAND went back", last, round);

   sprintf(root, "%s/own", directory);
   sprintf(folder, "%s/session/", directory);
   sprintf(guest, "%sWii", folder);
   s_nand = nand_fs_new(root);
   nand_fs_create_full_path(s_nand, 0, 0, "/title/00010000/52535445/data/x", 0, modes);
   nand_fs_create_directory(s_nand, 0, 0, "/tmp", 0, modes);
   if (round & 1)
      change_many();
   own->text_size = 0;
   look_at(s_nand, own, "/");

   nand_fs_set_guest_path(guest);
   rfile_set_writable_folder(folder);
   rfile_set_read_only(true);
   load_shared(state, size, false, round);
   expect_shared("the guest has not the host's", host_then, round);
   change_many();
   look_at_shared(last);
   /* another IOS */
   nand_fs_free(s_nand);
   s_nand = nand_fs_new(root);
   expect_shared("the guest's changes are gone with the IOS", last, round);
   change_many();
   load_shared(state, size, false, round);
   expect_shared("the guest has not the host's again", host_then, round);
   change_many();
   nand_fs_free(s_nand);

   nand_fs_set_guest_path(NULL);
   rfile_set_writable_folder("");
   rfile_set_read_only(false);
   common_file_delete_dir_recursively(folder);
   s_nand          = nand_fs_new(root);
   s_now.text_size = 0;
   look_at(s_nand, &s_now, "/");
   if (strcmp(s_now.text, own->text))
   {
      fail("the guest's own NAND changed", round);
      if (getenv("SHOW") && s_failures == 1)
         printf("%s---- was\n%s", s_now.text, own->text);
   }
   nand_fs_free(s_nand);
   free(state);
   s_nand       = host_nand;
   s_is_sharing = false;
}

static void read_back(const char *path, char *to, size_t size)
{
   RFILE *const file = rfile_open(path, "rb");
   const size_t is   = file ? (size_t)rfile_size(file) : 0;
   memset(to, 0, size);
   if (!file || is >= size || (is && !rfile_read(file, to, is)))
      strcpy(to, "none");
   rfile_close(file);
}

static void do_shared_file(held_file_t *held, const char *path, u8 *state, size_t size,
      enum pointer_wrap_mode mode, bool is_outdated, unsigned round)
{
   u8 *at = state;
   pointer_wrap_t p;
   pointer_wrap_init(&p, &at, size, mode);
   p.is_shared   = true;
   p.is_outdated = is_outdated;
   held_file_do_shared(held, path, &p);
   if (p.mode != mode)
      fail("a file is not shared", round);
}

/* The host's file, open or not and there or not, is the guest's in another folder, and his own
 * stays */
static void share_file(const char *directory, unsigned round)
{
   const bool is_open  = (round & 1) != 0;
   const bool is_there = is_open || (round & 2);
   held_file_t held;
   char folder[1100], own[1200], guest[1200], text[64];
   u8 state[256];

   sprintf(folder, "%s/hosts/", directory);
   common_file_create_full_path(folder);
   sprintf(own, "%s/card.bin", directory);
   sprintf(guest, "%scard.bin", folder);
   common_file_set_user_path(D_TRIUSER_IDX, folder);
   common_file_delete(own);
   if (is_there)
      rfile_save(own, "the host's", 10);
   memset(&held, 0, sizeof(held));
   if (is_open)
   {
      held.file = rfile_open(own, "r+b");
      rfile_seek(held.file, 4, RETRO_VFS_SEEK_POSITION_START);
   }
   held_file_init(&held, own);
   do_shared_file(&held, own, state, sizeof(state), POINTER_WRAP_WRITE, false, round);
   if (is_open && rfile_tell(held.file) != 4)
      fail("the host's file is elsewhere", round);
   do_shared_file(&held, own, state, sizeof(state), POINTER_WRAP_READ, true, round);
   if (strcmp(held.path, own))
      fail("the host has another file", round);
   rfile_close(held.file);
   held.file = NULL;

   rfile_save(own, "a guest's own", 13);
   if (is_open)
      held.file = rfile_open(own, "r+b");
   do_shared_file(&held, own, state, sizeof(state), POINTER_WRAP_READ, false, round);
   if (strcmp(held.path, guest) || (held.file != NULL) != is_open)
      fail("the guest's file is not in the session's folder", round);
   if (is_open && (rfile_tell(held.file) != 4 || !rfile_write(held.file, "me", 2)))
      fail("the guest's file does not go on where the host's was", round);
   rfile_close(held.file);
   held_file_deinit(&held);
   read_back(guest, text, sizeof(text));
   if (strcmp(text, is_open ? "the mest's" : is_there ? "the host's" : "none"))
      fail("the guest has not the host's file", round);
   read_back(own, text, sizeof(text));
   if (strcmp(text, "a guest's own"))
      fail("the guest's own file changed", round);
   common_file_delete(own);
   common_file_delete_dir_recursively(folder);
}

/* Whether a power loss would leave all of a file */
static bool is_left(const char *host_path, const char *left)
{
   static char is[CARD_SIZE], was[CARD_SIZE];
   char path[1200];
   sprintf(path, "%s%s", left, strrchr(host_path, '/'));
   memset(is, 0, sizeof(is));
   memset(was, 0, sizeof(was));
   return rfile_read_first(host_path, is, (size_t)path_get_size(host_path))
      && path_get_size(path) == path_get_size(host_path)
      && rfile_read_first(path, was, (size_t)path_get_size(host_path))
      && !memcmp(is, was, sizeof(is));
}

static void write_title_file(const char *path, const char *text)
{
   if (!nand_fs_write_file(s_nand, 0, 0, path, text, (u32)strlen(text)))
      fail("a file is not written", 0);
}

/* The thread has its turn */
static void wait_until_left(const char *host_path, const char *left)
{
   unsigned i;
   for (i = 0; i < 1000 && !is_left(host_path, left); i++)
      retro_sleep(5);
}

static int play_lasting(const char *directory, const char *left)
{
   static const nand_fs_modes_t modes  = { 3, 3, 3 };
   static const char *const files[]    = { "/fst.bin", "/title/a/one.bin", "/title/a/two.bin",
      "/title/b/content/three.bin" };
   char path[1200];
   unsigned i, k;

   sprintf(s_root, "%s/nand", directory);
   common_file_delete_dir_recursively(s_root);
   sprintf(s_card_path, "%s/lasting.raw", directory);
   if (!filestream_write_file(s_card_path, s_now.card, CARD_SIZE))
      return 2;
   common_file_set_user_path(F_WIISDCARDIMAGE_IDX, s_card_path);
   s_kernel.memory = (memory_manager_t*)s_ram;
   s_sd            = ios_sdio_device_new(&s_kernel);
   s_sd->ops->open(s_sd, NULL);
   lasting_files_start();
   s_nand = nand_fs_new(s_root);
   nand_fs_create_directory(s_nand, 0, 0, "/tmp", 0, modes);
   nand_fs_create_directory(s_nand, 0, 0, "/title", 0, modes);

   /* in its place, from /tmp, and with a whole directory, over and over */
   write_title_file("/title/a/two.bin", "the one before");
   for (i = 0; i < 100; i++)
   {
      char text[32];
      sprintf(text, "%u", i);
      write_title_file("/title/a/one.bin", text);
      for (k = 0; k < 30; k++)
         frame_clock_advance(16667);
   }
   write_title_file("/tmp/two.bin", "the next one");
   if (nand_fs_rename(s_nand, 0, 0, "/tmp/two.bin", "/title/a/two.bin") != NAND_FS_SUCCESS)
      fail("a file is not moved", 0);
   write_title_file("/import/b/content/three.bin", "a title's");
   if (nand_fs_rename(s_nand, 0, 0, "/import/b", "/title/b") != NAND_FS_SUCCESS)
      fail("a directory is not moved", 0);
   /* the SD card's image stays open */
   for (i = 0; i < 200; i++)
      write_card();
   retro_sleep(50);
   sprintf(path, "%s/title/a/one.bin", s_root);
   if (is_left(path, left) || is_left(s_card_path, left))
      fail("the disk is waited for while files are written", 0);

   for (i = 0; i < 61; i++)
      frame_clock_advance(16667);
   for (i = 0; i < 4; i++)
   {
      sprintf(path, "%s%s", s_root, files[i]);
      wait_until_left(path, left);
      if (!is_left(path, left))
         fail(files[i], 0);
   }

   wait_until_left(s_card_path, left);
   if (!is_left(s_card_path, left))
      fail("the SD card", 0);
   /* once more, after its turn */
   write_card();
   for (i = 0; i < 61; i++)
      frame_clock_advance(16667);
   wait_until_left(s_card_path, left);
   if (!is_left(s_card_path, left))
      fail("the SD card, written again", 0);

   /* and at the end at once */
   write_title_file("/title/a/one.bin", "the last");
   write_card();
   s_sd->ops->destroy(s_sd);
   nand_fs_free(s_nand);
   lasting_files_stop();
   if (!is_left(s_card_path, left))
      fail("the SD card at the end", 0);
   sprintf(path, "%s%s", s_root, files[1]);
   if (!is_left(path, left))
      fail("what is written last is not on the disk at the end", 0);
   printf("lasting files, %d failures\n", s_failures);
   return s_failures != 0;
}

int main(int argc, char **argv)
{
   static const nand_fs_modes_t modes = { 3, 3, 3 };
   const unsigned rounds              = argc > 2 ? (unsigned)atoi(argv[2]) : 20;
   unsigned round;

   if (argc < 2)
      return 2;
   if (argc > 3 && !strcmp(argv[2], "lasting"))
      return play_lasting(argv[1], argv[3]);
   s_seed = argc > 3 ? (u32)atoi(argv[3]) : 1;
   sprintf(s_root, "%s/nand", argv[1]);
   sprintf(s_card_path, "%s/card.raw", argv[1]);
   common_file_delete_dir_recursively(s_root);
   path_mkdir(argv[1]);
   memset(s_now.card, 0, CARD_SIZE);
   if (!filestream_write_file(s_card_path, s_now.card, CARD_SIZE))
      return 2;
   common_file_set_user_path(F_WIISDCARDIMAGE_IDX, s_card_path);

   sprintf(s_file_path, "%s/file.bin", argv[1]);
   common_file_delete(s_file_path);
   held_file_init(&s_file_undo, s_file_path);
   s_kernel.memory = (memory_manager_t*)s_ram;
   s_nand          = nand_fs_new(s_root);
   s_sd            = ios_sdio_device_new(&s_kernel);
   nand_fs_create_directory(s_nand, 0, 0, "/tmp", 0, modes);
   s_sd->ops->open(s_sd, NULL);
   for (round = 0; round < rounds; round++)
   {
      play(round);
      share(argv[1], round);
      share_file(argv[1], round);
   }
   s_sd->ops->destroy(s_sd);
   nand_fs_free(s_nand);
   held_file_deinit(&s_file_undo);
   printf("%u rounds, %d failures\n", rounds, s_failures);
   return s_failures != 0;
}
