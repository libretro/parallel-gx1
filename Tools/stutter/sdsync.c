/* The Wii's SD card image and the folder it is kept in step with (Common/FatFsUtil.c): sdsync.sh
 * builds this with them and runs it. A folder is packed into an image, files in the image are
 * written, moved and deleted by chance as a game would, and the folder unpacked has to have just
 * what the image has, with the files that are the same left alone. After a session that stopped
 * without that, the next has what the image had, and what the user did in the folder since.
 *
 *    sdsync <directory> [rounds] [seed] [left]
 *
 * With powerloss.c loaded, left is where it has what a power loss would leave. */

#ifndef _WIN32
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff.h"

#include <boolean.h>
#include <compat/fopen_utf8.h>
#include <file/file_path.h>
#include <retro_timers.h>
#include <streams/file_stream.h>

#include "Common/FatFsUtil.h"
#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/LastingFiles.h"
#include "Common/Logging/LogC.h"
#include "Common/Timer.h"

#define MAX_FILES 400
#define MAX_SIZE 100000

typedef unsigned int u32;

typedef struct was
{
   char path[512];
   u32 hash;
   unsigned long inode;
} was_t;

static char s_folder[1024];
static char s_image[1024];
static const char *s_left;
static was_t s_was[MAX_FILES];
static unsigned s_num_was;
static unsigned s_names;
static int s_failures;
static bool s_is_quiet;
static u32 s_seed;
static unsigned char s_bytes[MAX_SIZE];

/* ---- What the core has */

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   va_list args;
   (void)type;
   (void)file;
   (void)line;
   if (level != COMMON_LOG_LERROR || s_is_quiet)
      return;
   va_start(args, format);
   vprintf(format, args);
   va_end(args);
   putchar('\n');
}

int64_t common_date_utc(void) { return 1000000000; }

/* ---- Made-up numbers */

static u32 below(u32 limit)
{
   s_seed ^= s_seed << 13;
   s_seed ^= s_seed >> 17;
   s_seed ^= s_seed << 5;
   return s_seed % limit;
}

static void fail(const char *what, const char *path, unsigned round)
{
   if (s_failures++ < 20)
      printf("round %u: %s: %s\n", round, what, path);
}

static u32 make_bytes(void)
{
   const u32 size = below(4) ? below(3000) : below(MAX_SIZE);
   u32 i;
   for (i = 0; i < size; i++)
      s_bytes[i] = (unsigned char)below(256);
   return size;
}

static u32 hash_bytes(u32 hash, const unsigned char *bytes, size_t size)
{
   while (size--)
      hash = (hash ^ *bytes++) * 16777619u;
   return hash;
}

static u32 hash_file(const char *path)
{
   const size_t size = path_get_size(path) < 0 ? 0 : (size_t)path_get_size(path);
   FILE *file        = (FILE*)fopen_utf8(path, "rb");
   u32 hash          = 2166136261u + (u32)size;
   if (!file)
      return 0;
   if (fread(s_bytes, 1, size, file) != size)
      hash = 0;
   fclose(file);
   return hash_bytes(hash, s_bytes, size);
}

static unsigned long inode_of(const char *path)
{
#ifndef _WIN32
   struct stat info;
   return stat(path, &info) ? 0 : (unsigned long)info.st_ino;
#else
   (void)path;
   return 1;
#endif
}

/* No two have the same, in whatever directory */
static void make_name(char *name, bool is_directory)
{
   static const char *const middles[] = { "", " with a longer name", "\xc3\xa9\xe3\x81\x82" };
   sprintf(name, "%c%u%s.bin", is_directory ? 'D' : 'f', s_names++, middles[below(3)]);
}

/* ---- The folder */

static void write_file(const char *path)
{
   const u32 size = make_bytes();
   FILE *file     = (FILE*)fopen_utf8(path, "wb");
   if (!file)
      return;
   fwrite(s_bytes, 1, size, file);
   fclose(file);
}

static void fill_folder(const char *path, unsigned depth)
{
   unsigned i;
   for (i = below(8); i; i--)
   {
      char name[128], child[1400];
      const bool is_directory = depth < 3 && !below(3);
      make_name(name, is_directory);
      sprintf(child, "%s/%s", path, name);
      if (is_directory)
      {
         common_file_create_dir(child);
         fill_folder(child, depth + 1);
      }
      else
         write_file(child);
   }
}

static void note_folder(const common_fst_entry_t *entry)
{
   size_t i;
   for (i = 0; i < entry->num_children; i++)
   {
      const common_fst_entry_t *const child = &entry->children[i];
      if (child->is_directory)
         note_folder(child);
      else if (s_num_was < MAX_FILES)
      {
         was_t *const was = &s_was[s_num_was++];
         strcpy(was->path, child->physical_name + strlen(s_folder));
         was->hash  = hash_file(child->physical_name);
         was->inode = inode_of(child->physical_name);
      }
   }
}

static void note(void)
{
   common_fst_entry_t tree;
   s_num_was = 0;
   common_file_scan_directory_tree(s_folder, true, &tree);
   note_folder(&tree);
   common_fst_entry_free(&tree);
}

static const was_t *find_was(const char *path)
{
   unsigned i;
   for (i = 0; i < s_num_was; i++)
   {
      if (!strcmp(s_was[i].path, path))
         return &s_was[i];
   }
   return NULL;
}

/* The file from before, in whatever directory it is now */
static bool is_left_alone(u32 hash, unsigned long inode)
{
   unsigned i;
   for (i = 0; i < s_num_was; i++)
   {
      if (s_was[i].hash == hash && s_was[i].inode == inode)
         return true;
   }
   return false;
}

static size_t count_folder(void)
{
   common_fst_entry_t tree;
   size_t count;
   common_file_scan_directory_tree(s_folder, true, &tree);
   count = (size_t)tree.size;
   common_fst_entry_free(&tree);
   return count;
}

/* ---- The image, through FatFs */

static int image_read(void *user, unsigned char drive, unsigned char *data, u32 sector,
      unsigned count)
{
   (void)drive;
   return fseek((FILE*)user, (long)sector * 512, SEEK_SET)
      || fread(data, 512, count, (FILE*)user) != count;
}

static int image_write(void *user, unsigned char drive, const unsigned char *data, u32 sector,
      unsigned count)
{
   (void)drive;
   return fseek((FILE*)user, (long)sector * 512, SEEK_SET)
      || fwrite(data, 512, count, (FILE*)user) != count;
}

static int image_ioctl(void *user, unsigned char drive, unsigned char command, void *data)
{
   (void)user;
   (void)drive;
   (void)command;
   (void)data;
   return 0;
}

static void with_image(void (*function)(void *user), void *user)
{
   common_fatfs_callbacks_t callbacks;
   FILE *const image     = fopen(s_image, "r+b");
   callbacks.disk_read   = image_read;
   callbacks.disk_write  = image_write;
   callbacks.disk_ioctl  = image_ioctl;
   callbacks.get_fattime = NULL;
   callbacks.user        = image;
   if (!image || !common_fatfs_run(&callbacks, function, user))
      fail("the image is not read", s_image, 0);
   if (image)
      fclose(image);
}

static void delete_all(const char *path)
{
   DIR directory;
   FILINFO info;
   while (f_opendir(&directory, path) == FR_OK && f_readdir(&directory, &info) == FR_OK
         && info.fname[0])
   {
      char child[1400];
      sprintf(child, "%s/%s", path, info.fname);
      f_closedir(&directory);
      if (info.fattrib & AM_DIR)
         delete_all(child);
      else if (f_unlink(child) != FR_OK)
         break;
   }
   f_closedir(&directory);
   if (*path)
      f_unlink(path);
}

static void write_image_file(const char *path)
{
   FIL file;
   UINT written;
   const u32 size = make_bytes();
   if (f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
      return;
   f_write(&file, s_bytes, size, &written);
   f_close(&file);
}

/* But for the extension, which powerloss.c goes by */
static void swap_case(char *name)
{
   for (; *name && *name != '.'; name++)
   {
      if (*name >= 'a' && *name <= 'z')
         *name = (char)(*name - 32);
      else if (*name >= 'A' && *name <= 'Z')
         *name = (char)(*name + 32);
   }
}

static void play_directory(const char *path)
{
   char children[64][260];
   DIR directory;
   FILINFO info;
   bool are_directories[64];
   unsigned num = 0;
   unsigned i;

   if (f_opendir(&directory, path) != FR_OK)
      return;
   while (num < 64 && f_readdir(&directory, &info) == FR_OK && info.fname[0])
   {
      are_directories[num] = (info.fattrib & AM_DIR) != 0;
      strcpy(children[num++], info.fname);
   }
   f_closedir(&directory);
   for (i = 0; i < num; i++)
   {
      char child[1700], other[2000];
      sprintf(child, "%s/%s", path, children[i]);
      switch (below(12))
      {
         case 0:
            delete_all(child);
            if (!are_directories[i])
               f_unlink(child);
            break;
         case 1: /* gone, and made again in another case */
            strcpy(other, children[i]);
            swap_case(other);
            if (are_directories[i])
               break;
            f_unlink(child);
            sprintf(child, "%s/%s", path, other);
            write_image_file(child);
            break;
         case 2: /* in another case */
            strcpy(other, children[i]);
            swap_case(other);
            sprintf(children[i], "%s", other);
            sprintf(other, "%s/%s", path, children[i]);
            f_rename(child, other);
            break;
         case 3: /* a file for a directory, and the other way round */
            delete_all(child);
            f_unlink(child);
            if (are_directories[i])
               write_image_file(child);
            else
            {
               f_mkdir(child);
               make_name(children[i], false);
               sprintf(other, "%s/%s", child, children[i]);
               write_image_file(other);
            }
            break;
         case 4:
            if (!are_directories[i])
               write_image_file(child);
            break;
         default:
            if (are_directories[i])
               play_directory(child);
            break;
      }
   }
   for (i = below(3); i; i--)
   {
      char child[1400], name[128];
      make_name(name, false);
      sprintf(child, "%s/%s", path, name);
      write_image_file(child);
   }
}

static void play(void *user)
{
   FATFS fs;
   (void)user;
   if (f_mount(&fs, "", 1) != FR_OK)
      fail("the image is not mounted", s_image, 0);
   play_directory("");
   f_unmount("");
}

typedef struct check
{
   unsigned round;
   size_t count;
   bool is_partial; /* a file can be the one from before still */
   bool is_start;   /* nothing is unpacked yet */
} check_t;

static void check_directory(check_t *check, const char *path)
{
   DIR directory;
   FILINFO info;

   if (f_opendir(&directory, path) != FR_OK)
   {
      fail("no directory in the image", path, check->round);
      return;
   }
   while (f_readdir(&directory, &info) == FR_OK && info.fname[0])
   {
      char child[1400], host[2500], left[2500];
      const was_t *was;
      FIL file;
      UINT size;
      u32 hash, there;

      check->count++;
      sprintf(child, "%s/%s", path, info.fname);
      sprintf(host, "%s%s", s_folder, child);
      if (info.fattrib & AM_DIR)
      {
         if (!check->is_partial && !common_file_is_directory(host))
            fail("no directory", child, check->round);
         check_directory(check, child);
         continue;
      }
      f_open(&file, child, FA_READ);
      f_read(&file, s_bytes, sizeof(s_bytes), &size);
      f_close(&file);
      hash  = hash_bytes(2166136261u + size, s_bytes, size);
      there = hash_file(host);
      was   = find_was(child);
      if (check->is_partial)
      {
         if (was && there != hash && there != was->hash)
            fail("neither the file from before nor the new one", child, check->round);
         continue;
      }
      if (there != hash)
         fail("another file", child, check->round);
      if (was && was->hash == hash && was->inode != inode_of(host) && check->round != 5)
         fail("written again", child, check->round);
      if (!s_left || check->is_start || is_left_alone(hash, inode_of(host)))
         continue;
      sprintf(left, "%s/%s", s_left, info.fname);
      if (hash_file(left) != hash)
         fail("a power loss takes it", child, check->round);
   }
   f_closedir(&directory);
}

static void check_image(void *user)
{
   FATFS fs;
   f_mount(&fs, "", 1);
   check_directory((check_t*)user, "");
   f_unmount("");
}

/* ---- Sessions that stop */

typedef struct found
{
   char path[300];
   u32 hash;
} found_t;

static found_t s_found[MAX_FILES]; /* the image's files */
static unsigned s_num_found;

static void find_directory(const char *path)
{
   DIR directory;
   FILINFO info;
   if (f_opendir(&directory, path) != FR_OK)
      return;
   while (f_readdir(&directory, &info) == FR_OK && info.fname[0])
   {
      char child[1400];
      FIL file;
      UINT size;
      sprintf(child, "%s/%s", path, info.fname);
      if (info.fattrib & AM_DIR)
      {
         find_directory(child);
         continue;
      }
      if (s_num_found == MAX_FILES)
         break;
      f_open(&file, child, FA_READ);
      f_read(&file, s_bytes, sizeof(s_bytes), &size);
      f_close(&file);
      strcpy(s_found[s_num_found].path, child);
      s_found[s_num_found++].hash = hash_bytes(2166136261u + size, s_bytes, size);
   }
   f_closedir(&directory);
}

static void find_image(void *user)
{
   FATFS fs;
   (void)user;
   s_num_found = 0;
   f_mount(&fs, "", 1);
   find_directory("");
   f_unmount("");
}

/* The next session packs. Before, the user changes a file the image has as well, and adds one. */
static void start_again(unsigned round)
{
   char edited[1400], added[1400], path[1400];
   u32 edited_hash = 0, added_hash;
   unsigned i;

   with_image(find_image, NULL);
   note();
   *edited = '\0';
   for (i = 0; i < s_num_found && !*edited; i++)
   {
      if (find_was(s_found[i].path) && !below(3))
      {
         FILE *file;
         sprintf(edited, "%.1000s%.300s", s_folder, s_found[i].path);
         file = (FILE*)fopen_utf8(edited, "ab");
         fwrite("more", 1, 4, file);
         fclose(file);
         edited_hash = hash_file(edited);
      }
   }
   sprintf(added, "%s/added %u.bin", s_folder, round);
   write_file(added);
   added_hash = hash_file(added);

   if (!common_fatfs_sync_sd_folder_to_image(0, true))
      fail("not packed after a session that stopped", s_folder, round);
   if (hash_file(added) != added_hash)
      fail("what the user added is gone", added, round);
   for (i = 0; i < s_num_found; i++)
   {
      sprintf(path, "%.1000s%.300s", s_folder, s_found[i].path);
      if (hash_file(path) != (strcmp(path, edited) ? s_found[i].hash : edited_hash))
         fail(strcmp(path, edited) ? "what the game wrote is gone" : "the user's change is gone",
               s_found[i].path, round);
   }
}

/* So that the disk has the image, and the session's file its name */
static void wait_for_session(unsigned round)
{
   char path[1100];
   unsigned i;
   for (i = 0; i < 61; i++)
      frame_clock_advance(16667);
   sprintf(path, "%s.session", s_image);
   for (i = 0; i < 1000 && !path_is_valid(path); i++)
      retro_sleep(5);
   if (!path_is_valid(path))
      fail("no file for the session", path, round);
}

static void expect_no_session(unsigned round)
{
   char path[1100];
   sprintf(path, "%s.session", s_image);
   if (path_is_valid(path))
      fail("the session's file is still there", path, round);
   strcat(path, ".tmp");
   if (path_is_valid(path))
      fail("the session's other file is still there", path, round);
}

/* After a session. Whether the next is to go on with the same image. */
static bool change_folder(unsigned round, unsigned kind)
{
   common_fst_entry_t tree;
   char path[1100];
   bool is_changed = true;
   size_t i;

   common_file_scan_directory_tree(s_folder, true, &tree);
   for (i = 0; i < tree.num_children && tree.children[i].is_directory; i++)
      ;
   switch (kind)
   {
      case 1:
         sprintf(path, "%s/new %u.bin", s_folder, round);
         write_file(path);
         break;
      case 2: /* an empty one, which has no file to tell */
         sprintf(path, "%s/New directory %u.bin", s_folder, round);
         common_file_create_dir(path);
         break;
      case 3:
         is_changed = i < tree.num_children && common_file_delete(tree.children[i].physical_name);
         break;
      case 4: /* as long as it was */
         is_changed = i < tree.num_children && tree.children[i].size;
         if (is_changed)
         {
            FILE *const file = (FILE*)fopen_utf8(tree.children[i].physical_name, "r+b");
            const int byte   = fgetc(file);
            rewind(file);
            fputc(byte ^ 1, file);
            fclose(file);
            path_set_mtime(tree.children[i].physical_name, 900000000 + (int64_t)round);
         }
         break;
      case 5: /* the image, in a session without the folder */
         with_image(play, NULL);
         break;
      default:
         is_changed = false;
         break;
   }
   common_fst_entry_free(&tree);
   return !is_changed;
}

/* So that what is written to it from here on is another time's */
static void age_image(unsigned round)
{
   path_set_mtime(s_image, 1000000000 + (int64_t)round);
}

/* No file is longer from here on; 0 for no end */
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

int main(int argc, char **argv)
{
   const unsigned rounds = argc > 2 ? (unsigned)atoi(argv[2]) : 20;
   char path[1100];
   unsigned round;
   bool is_same = false;

   if (argc < 2)
      return 2;
   s_seed = argc > 3 ? (u32)atoi(argv[3]) : 1;
   s_left = argc > 4 ? argv[4] : NULL;
   sprintf(s_folder, "%s/folder", argv[1]);
   sprintf(s_image, "%s/sd.raw", argv[1]);
   sprintf(path, "%s/", s_folder);
   path_mkdir(argv[1]);
   common_file_delete_dir_recursively(s_folder);
   common_file_create_dir(s_folder);
   common_file_set_user_path(F_WIISDCARDIMAGE_IDX, s_image);
   common_file_set_user_path(D_WIISDCARDSYNCFOLDER_IDX, path);
#ifndef _WIN32
   signal(SIGXFSZ, SIG_IGN);
#endif
   fill_folder(s_folder, 0);
   for (round = 0; round < rounds; round++)
   {
      const unsigned long inode = inode_of(s_image);
      check_t check;
      lasting_files_start();
      if (!common_fatfs_sync_sd_folder_to_image(0, true))
         fail("not packed", s_folder, round);
#ifndef _WIN32
      if (is_same != (inode_of(s_image) == inode))
         fail(is_same ? "packed again" : "not packed again", s_folder, round);
#endif
      memset(&check, 0, sizeof(check));
      check.round = round;
      note();
      check.is_start = true;
      with_image(check_image, &check);
      if (check.count != count_folder())
         fail("the image has not what the folder has", s_folder, round);
      if (is_same && !(round % 2))
      {
         /* a session that writes nothing, and a user who does */
         char added[1100];
         sprintf(added, "%s/meanwhile %u.bin", s_folder, round);
         write_file(added);
         if (!common_fatfs_sync_sd_image_to_folder())
            fail("not unpacked", s_folder, round);
         if (!path_is_valid(added))
            fail("what the user added meanwhile is gone", added, round);
         common_fatfs_sync_sd_folder_to_image(0, true);
      }
      if (round % 4)
         wait_for_session(round);
      if (round % 4 == 3)
      {
         with_image(play, NULL);
         if (round & 4)
         {
            /* the next one has no room for it at first */
            bool is_packed;
            limit_files(3000);
            s_is_quiet = true;
            common_fatfs_sync_sd_image_to_folder();
            lasting_files_stop();
            lasting_files_start();
            is_packed  = common_fatfs_sync_sd_folder_to_image(0, true);
            s_is_quiet = false;
            limit_files(0);
            if (is_packed)
               wait_for_session(round);
            with_image(play, NULL);
         }
         start_again(round);
         wait_for_session(round);
      }
      note();
      with_image(play, NULL);
      memset(&check, 0, sizeof(check));
      check.round = round;
#ifndef _WIN32
      if (round & 1)
      {
         /* the disk is full */
         bool is_done;
         limit_files(2000);
         s_is_quiet = true;
         is_done    = common_fatfs_sync_sd_image_to_folder();
         s_is_quiet = false;
         limit_files(0);
         if (!is_done)
         {
            check.is_partial = true;
            with_image(check_image, &check);
            memset(&check, 0, sizeof(check));
            check.round = round;
            note();
         }
      }
#endif
      if (round % 3 == 0)
      {
         /* what the image does not have goes */
         sprintf(path, "%s/stray: \"one\"?.bin", s_folder);
         write_file(path);
      }
      if (round == 5)
         common_file_delete_dir_recursively(s_folder);
      age_image(round);
      if (!common_fatfs_sync_sd_image_to_folder())
         fail("not unpacked", s_folder, round);
      with_image(check_image, &check);
      if (check.count != count_folder())
         fail("the folder has others", s_folder, round);
      if (round & 2)
         lasting_files_stop();
      expect_no_session(round);
      lasting_files_stop();
      if (round % 7 == 6)
      {
         common_file_delete_dir_recursively(s_folder);
         common_file_create_dir(s_folder);
         fill_folder(s_folder, 0);
         is_same = false;
      }
      else
         is_same = change_folder(round, below(7));
   }
   remove(s_image);
   printf("%u rounds, %d failures\n", rounds, s_failures);
   return s_failures != 0;
}
