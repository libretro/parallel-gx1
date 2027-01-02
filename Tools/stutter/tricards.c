/* The Triforce's magnetic and IC card readers and their cards' files: tricards.sh builds this with
 * them and runs it. Cards are made, written and read back as games do, over sessions, with a disk
 * that is full, and with states that are gone back to.
 *
 *    tricards <directory> [left]
 *
 * With powerloss.c loaded, left is where it has what a power loss would leave. */

#ifndef _WIN32
#include <signal.h>
#include <sys/resource.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/LastingFiles.h"
#include "Common/Logging/LogC.h"
#include "Common/ParallelFor.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Core/ConfigManager.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/MagCard/MagneticCardReader.h"
#include "Core/HW/Triforce/ICCardReader.h"
#include "VideoCommon/HeldStates.h"

#define TRACK MAG_CARD_TRACK_SIZE
#define CARD (MAG_CARD_TRACKS * TRACK)

static core_game_t s_game;
static int s_failures;
static const char *s_left;
static bool s_is_there[HELD_STATES];
static u32 s_current = HELD_STATE_NONE;
static u8 s_state[0x40000];

/* ---- What the core has */

const core_game_t *core_game_enter(void) { return &s_game; }
void core_game_exit(void) {}
am_game_type_t am_mediaboard_game_type(void) { return AM_GAME_KEY_OF_AVALON; }
bool am_mediaboard_has_test_menu(void) { return false; }

GCPadStatus pad_get_status(int pad_num)
{
   GCPadStatus status;
   (void)pad_num;
   memset(&status, 0, sizeof(status));
   return status;
}

bool held_state_is_there(u32 index) { return index < HELD_STATES && s_is_there[index]; }
u32 held_state_current_index(void) { return s_current; }

void parallel_for(size_t count, parallel_for_fn fn, void *ctx)
{
   size_t i;
   for (i = 0; i < count; i++)
      fn(ctx, i);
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

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

static void check(const char *what, bool is_right)
{
   if (is_right)
      return;
   s_failures++;
   printf("%s\n", what);
}

/* Whether the file has that, and on the disk as well where that can be told */
static bool file_is(const char *path, const u8 *data, size_t size)
{
   char left[1400];
   if (!filestream_matches_buf(path, data, size))
      return false;
   sprintf(left, "%s%s", s_left ? s_left : "", strrchr(path, '/'));
   return !s_left || filestream_matches_buf(left, data, size);
}

/* Any file's largest size from here on, 0 for no end */
static void limit_files(unsigned long size)
{
#ifndef _WIN32
   struct rlimit limit;
   getrlimit(RLIMIT_FSIZE, &limit);
   limit.rlim_cur = size ? (rlim_t)size : limit.rlim_max;
   setrlimit(RLIMIT_FSIZE, &limit);
#else
   (void)size;
#endif
}

/* ---- Magnetic cards */

/* A command, then enquiries until it is done; its data, or NULL for an error */
static const u8 *mag_command(mag_card_reader_t *reader, u8 command, const u8 *parameters,
      u32 size)
{
   static u8 answer[MAG_CARD_MAX_DATA + 16];
   const u8 enquiry = 0x05;
   u8 packet[300];
   u32 i, count;

   packet[0] = 0x02;
   packet[1] = (u8)(size + 6);
   packet[2] = command;
   packet[3] = packet[4] = packet[5] = 0x30;
   if (size)
      memcpy(packet + 6, parameters, size);
   packet[6 + size] = 0x03;
   packet[7 + size] = 0;
   for (i = 1; i < 7 + size; i++)
      packet[7 + size] ^= packet[i];
   tri_queue_write(&reader->base.rx, packet, size + 8);
   for (i = 0; i < 40; i++)
   {
      tri_queue_consume(&reader->base.tx, tri_queue_count(&reader->base.tx));
      tri_queue_write(&reader->base.rx, &enquiry, 1);
      tri_serial_update(&reader->base);
      if (!reader->step)
         break;
   }
   count = tri_queue_count(&reader->base.tx);
   if (reader->step || reader->error != 0x30 || count < 8 || count > sizeof(answer))
      return NULL;
   /* what was written to the stream last is the answer: an acknowledgment can be before it */
   memcpy(answer, tri_queue_bytes(&reader->base.tx), count);
   return answer + (answer[0] == 0x06) + 6;
}

static bool mag_write(mag_card_reader_t *reader, u8 tracks, const u8 *data, u32 size)
{
   u8 parameters[3 + CARD];
   parameters[0] = parameters[1] = 0x30;
   parameters[2] = tracks;
   memcpy(parameters + 3, data, size);
   return mag_command(reader, 0x53, parameters, 3 + size) != NULL;
}

static void mag_state(mag_card_reader_t *reader, enum pointer_wrap_mode mode)
{
   u8 *at = s_state;
   pointer_wrap_t p;
   s_current = 0;
   pointer_wrap_init(&p, &at, sizeof(s_state), mode);
   p.is_held    = true;
   p.is_rewound = true;
   mag_card_reader_do_state(reader, &p);
   s_current = HELD_STATE_NONE;
}

static void play_magnetic(const char *directory, tri_serial_kind_t kind)
{
   static const u8 dispense = 0x31, capture[3] = { 0x32, 0x30, 0x30 };
   mag_card_reader_t *reader = mag_card_reader_new(kind);
   char path[1200];
   u8 data[CARD], changed[CARD];
   const u8 *answer;
   u32 i;

   for (i = 0; i < CARD; i++)
   {
      data[i]    = (u8)(i * 7);
      changed[i] = (u8)(i * 7);
      if (i >= TRACK && i < 2 * TRACK)
         changed[i] ^= 0x55;
   }
   sprintf(path, "%s/tricard_GAME.bin", directory);
   common_file_delete(path);
   lasting_files_start();
   check("no card is dispensed", mag_command(reader, 0xb0, &dispense, 1) != NULL);
   check("a blank card has a file", !path_is_valid(path));
   check("the first track is not written", mag_write(reader, 0x30, data, TRACK));
   check("the file has not the first track", filestream_matches_buf(path, data, TRACK));
   check("the card is not written", mag_write(reader, 0x36, data, CARD));
   check("the file has not the card", filestream_matches_buf(path, data, CARD));
   check("the second track is not written", mag_write(reader, 0x31, changed + TRACK, TRACK));
   check("the file has not the second track", filestream_matches_buf(path, changed, CARD));
#ifndef _WIN32
   limit_files(50);
   mag_write(reader, 0x36, data, CARD);
   limit_files(0);
   check("a full disk takes the card", filestream_matches_buf(path, changed, CARD));
   mag_write(reader, 0x36, changed, CARD);
#endif

   /* a write that is taken back */
   mag_state(reader, POINTER_WRAP_MEASURE);
   s_is_there[0] = true;
   mag_state(reader, POINTER_WRAP_WRITE);
   check("the card is not written after a state", mag_write(reader, 0x36, data, CARD));
   check("the file has not what was written after a state",
         filestream_matches_buf(path, data, CARD));
   mag_state(reader, POINTER_WRAP_READ);
   check("the file is not as it was with the state", filestream_matches_buf(path, changed, CARD));
   s_is_there[0] = false;
   tri_serial_free(&reader->base);
   lasting_files_stop();
   check("the disk has not the card", file_is(path, changed, CARD));

   /* another session */
   reader = mag_card_reader_new(kind);
   lasting_files_start();
   for (i = 0; i < 20; i++)
      mag_command(reader, 0x20, NULL, 0);
   check("the card is not taken in", mag_command(reader, 0x33, capture, 3) != NULL);
   answer = mag_command(reader, 0x35, NULL, 0);
   check("the card does not read as it was written", answer && !memcmp(answer, changed, CARD));
   tri_serial_free(&reader->base);
   lasting_files_stop();
}

/* ---- IC cards */

/* The reply's payload, or NULL for an error */
static const u8 *ic_command(ic_card_reader_t *reader, u8 command, const u8 *payload, u32 size)
{
   static u8 answer[0x1000];
   u8 request[0x900];
   u8 checksum = 0;
   u32 i, count;

   request[0] = 0;
   request[1] = command;
   request[2] = (u8)(size >> 8);
   request[3] = (u8)size;
   memcpy(request + 4, payload, size);
   for (i = 0; i < size + 4; i++)
      checksum ^= request[i];
   request[size + 4] = checksum;
   tri_queue_write(&reader->base.rx, request, size + 5);
   tri_serial_update(&reader->base);
   count = tri_queue_count(&reader->base.tx);
   if (count < 7 || count > sizeof(answer))
      return NULL;
   memcpy(answer, tri_queue_bytes(&reader->base.tx), count);
   tri_queue_consume(&reader->base.tx, count);
   return answer[4] || answer[5] ? NULL : answer + 6;
}

static bool ic_write(ic_card_reader_t *reader, u32 page, const u8 *data, u32 pages)
{
   u8 payload[0x800];
   memset(payload, 0, sizeof(payload));
   payload[0] = 0x23;
   payload[3] = (u8)page;
   payload[5] = (u8)pages;
   memcpy(payload + 6, data, pages * 8);
   return ic_command(reader, 0x35, payload, 8 + pages * 8) != NULL;
}

static void play_ic(const char *directory)
{
   static const u8 read[8] = { 0x23, 0, 0, 16, 0, 200, 0, 0 };
   static u8 is[IC_PAGE_SIZE * IC_PAGES], wanted[IC_PAGE_SIZE * IC_PAGES];
   ic_card_reader_t *reader = ic_card_reader_new(0);
   char path[1200];
   const u8 *answer;
   u32 size, i;

   sprintf(path, "%s/tricard_GAME_slot1.bin", directory);
   common_file_delete(path);
   lasting_files_start();
   ic_card_reader_insert(reader);
   check("a new IC card has no file", path_is_valid(path));

   /* many small ones, as games do */
   for (i = 0; i < 200 * 8; i++)
      wanted[16 * 8 + i] = (u8)(i * 13 + 1);
   for (i = 0; i < 200; i++)
      if (!ic_write(reader, 16 + i, wanted + (16 + i) * 8, 1))
         check("a page is not written", false);
   tri_serial_free(&reader->base);
   lasting_files_stop();

   size = (u32)path_get_size(path);
   check("the IC card's file is not as long as what is written", size == (16 + 200) * 8);
   if (size > sizeof(is) || !rfile_read_first(path, is, size))
      size = 0;
   check("the file has not the pages", size && !memcmp(is + 16 * 8, wanted + 16 * 8, 200 * 8));
   check("the disk has not the IC card", file_is(path, is, size));

   reader = ic_card_reader_new(0);
   ic_card_reader_insert(reader);
   answer = ic_command(reader, 0x34, read, 8);
   check("the IC card does not read as it was written",
         answer && !memcmp(answer, wanted + 16 * 8, 200 * 8));
   tri_serial_free(&reader->base);
}

int main(int argc, char **argv)
{
   char folder[1100];
   if (argc < 2)
      return 2;
   s_left = argc > 2 ? argv[2] : NULL;
   strcpy(s_game.id, "GAME");
   path_mkdir(argv[1]);
   sprintf(folder, "%s/", argv[1]);
   common_file_set_user_path(D_TRIUSER_IDX, folder);
#ifndef _WIN32
   signal(SIGXFSZ, SIG_IGN);
#endif
   play_magnetic(argv[1], TRI_SERIAL_MAG_CARD_READER_LR);
   play_magnetic(argv[1], TRI_SERIAL_MAG_CARD_READER_BR);
   play_ic(argv[1]);
   printf("cards, %d failures\n", s_failures);
   return s_failures != 0;
}
