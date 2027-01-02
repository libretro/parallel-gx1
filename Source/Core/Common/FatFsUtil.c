/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FatFsUtil.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Does not compile if diskio.h is included first. */
#include "ff.h"
#include "diskio.h"

#include <compat/posix_string.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"
#include "Common/TimeUtil.h"
#include "Common/Timer.h"

#define FATFS_SECTOR_SIZE      512u
#define FATFS_MAX_CLUSTER_SIZE (64u * FATFS_SECTOR_SIZE)
#define FATFS_MEBIBYTE         ((uint64_t)1024 * 1024)
#define FATFS_GIBIBYTE         ((uint64_t)1024 * 1024 * 1024)

#define FATFS_LOG(level) level, COMMON_LOG_COMMON, __FILE__, __LINE__
#define FATFS_ERROR      FATFS_LOG(COMMON_LOG_LERROR)

/* The SD card image FatFs works on */
typedef struct fatfs_sd_card
{
   RFILE *image;
   bool deterministic;
} fatfs_sd_card_t;

/* FatFs keeps global state, so one user at a time. Users are rare and never overlap in
 * practice; one that finds FatFs taken gives up with an error instead of waiting. */
static retro_atomic_int_t s_fatfs_in_use;
static const common_fatfs_callbacks_t *s_callbacks;

static bool fatfs_acquire(void)
{
   if (retro_atomic_cas_int(&s_fatfs_in_use, 0, 1) != 0)
      return true;
   common_log(FATFS_ERROR, "FatFs is busy on another thread");
   return false;
}

static void fatfs_release(void)
{
   retro_atomic_store_release_int(&s_fatfs_in_use, 0);
}

static uint64_t fatfs_align_up(uint64_t value)
{
   value += FATFS_MAX_CLUSTER_SIZE - 1;
   return value - value % FATFS_MAX_CLUSTER_SIZE;
}

static int fatfs_sd_card_read(void *user, uint8_t pdrv, uint8_t *buff, uint32_t sector,
                              unsigned int count)
{
   fatfs_sd_card_t *card = (fatfs_sd_card_t*)user;
   const uint64_t offset = (uint64_t)sector * FATFS_SECTOR_SIZE;
   const size_t size     = (size_t)count * FATFS_SECTOR_SIZE;

   (void)pdrv;
   if (!rfile_seek(card->image, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START))
   {
      common_log(FATFS_ERROR, "SD image seek failed (offset=%" PRIu64 ")", offset);
      return RES_ERROR;
   }

   if (!rfile_read(card->image, buff, size))
   {
      common_log(FATFS_ERROR, "SD image read failed (offset=%" PRIu64 ", size=%" PRIu64 ")",
                 offset, (uint64_t)size);
      return RES_ERROR;
   }

   return RES_OK;
}

static int fatfs_sd_card_write(void *user, uint8_t pdrv, const uint8_t *buff, uint32_t sector,
                               unsigned int count)
{
   fatfs_sd_card_t *card = (fatfs_sd_card_t*)user;
   const uint64_t offset = (uint64_t)sector * FATFS_SECTOR_SIZE;
   const size_t size     = (size_t)count * FATFS_SECTOR_SIZE;

   (void)pdrv;
   if (!rfile_seek(card->image, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START))
   {
      common_log(FATFS_ERROR, "SD image seek failed (offset=%" PRIu64 ")", offset);
      return RES_ERROR;
   }

   if (!rfile_write(card->image, buff, size))
   {
      common_log(FATFS_ERROR, "SD image write failed (offset=%" PRIu64 ", size=%" PRIu64 ")",
                 offset, (uint64_t)size);
      return RES_ERROR;
   }

   return RES_OK;
}

static int fatfs_sd_card_ioctl(void *user, uint8_t pdrv, uint8_t cmd, void *buff)
{
   fatfs_sd_card_t *card = (fatfs_sd_card_t*)user;

   (void)pdrv;
   switch (cmd)
   {
      case CTRL_SYNC:
         return RES_OK;
      case GET_SECTOR_COUNT:
         *(LBA_t*)buff = (LBA_t)(rfile_size(card->image) / FATFS_SECTOR_SIZE);
         return RES_OK;
      default:
         common_log(FATFS_LOG(COMMON_LOG_LWARNING), "Unexpected SD image ioctl %u",
                    (unsigned)cmd);
         return RES_OK;
   }
}

static uint32_t fatfs_system_time(void)
{
   /* the boot's date */
   const time_t now = (time_t)common_date_utc();
   struct tm tm;
   uint32_t fattime = 0;

   /* zeroed, should the host fail to convert it */
   memset(&tm, 0, sizeof(tm));
   common_local_time(now, &tm);

   fattime |= (uint32_t)(tm.tm_year - 80) << 25;
   fattime |= (uint32_t)(tm.tm_mon + 1) << 21;
   fattime |= (uint32_t)tm.tm_mday << 16;
   fattime |= (uint32_t)tm.tm_hour << 11;
   fattime |= (uint32_t)tm.tm_min << 5;
   fattime |= (uint32_t)((tm.tm_sec < 59 ? tm.tm_sec : 59) >> 1);
   return fattime;
}

static uint32_t fatfs_sd_card_time(void *user)
{
   const fatfs_sd_card_t *card = (const fatfs_sd_card_t*)user;

   if (card->deterministic)
      return 0;

   return fatfs_system_time();
}

static void fatfs_sd_card_callbacks(common_fatfs_callbacks_t *callbacks, fatfs_sd_card_t *card)
{
   callbacks->disk_read   = fatfs_sd_card_read;
   callbacks->disk_write  = fatfs_sd_card_write;
   callbacks->disk_ioctl  = fatfs_sd_card_ioctl;
   callbacks->get_fattime = fatfs_sd_card_time;
   callbacks->user        = card;
}

DSTATUS disk_status(BYTE pdrv)
{
   (void)pdrv;
   return 0;
}

DSTATUS disk_initialize(BYTE pdrv)
{
   (void)pdrv;
   return 0;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
   return (DRESULT)s_callbacks->disk_read(s_callbacks->user, pdrv, buff, sector, count);
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
   return (DRESULT)s_callbacks->disk_write(s_callbacks->user, pdrv, buff, sector, count);
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
   return (DRESULT)s_callbacks->disk_ioctl(s_callbacks->user, pdrv, cmd, buff);
}

DWORD get_fattime(void)
{
   if (s_callbacks->get_fattime)
      return (DWORD)s_callbacks->get_fattime(s_callbacks->user);
   return (DWORD)fatfs_system_time();
}

#if FF_USE_LFN == 3 /* match ff.h; currently unused */
void *ff_memalloc(UINT msize)
{
   return malloc(msize);
}

void ff_memfree(void *mblock)
{
   free(mblock);
}
#endif

static const char *fatfs_error_to_string(FRESULT error_code)
{
   /* These are taken from the comment next to each value in ff.h */
   switch (error_code)
   {
      case FR_OK:
         return "Succeeded";
      case FR_DISK_ERR:
         return "A hard error occurred in the low level disk I/O layer";
      case FR_INT_ERR:
         return "Assertion failed";
      case FR_NOT_READY:
         return "The physical drive cannot work";
      case FR_NO_FILE:
         return "Could not find the file";
      case FR_NO_PATH:
         return "Could not find the path";
      case FR_INVALID_NAME:
         return "The path name format is invalid";
      case FR_DENIED:
         return "Access denied due to prohibited access or directory full";
      case FR_EXIST:
         return "Access denied due to prohibited access";
      case FR_INVALID_OBJECT:
         return "The file/directory object is invalid";
      case FR_WRITE_PROTECTED:
         return "The physical drive is write protected";
      case FR_INVALID_DRIVE:
         return "The logical drive number is invalid";
      case FR_NOT_ENABLED:
         return "The volume has no work area";
      case FR_NO_FILESYSTEM:
         return "There is no valid FAT volume";
      case FR_MKFS_ABORTED:
         return "The f_mkfs() aborted due to any problem";
      case FR_TIMEOUT:
         return "Could not get a grant to access the volume within defined period";
      case FR_LOCKED:
         return "The operation is rejected according to the file sharing policy";
      case FR_NOT_ENOUGH_CORE:
         return "LFN working buffer could not be allocated";
      case FR_TOO_MANY_OPEN_FILES:
         return "Number of open files > FF_FS_LOCK";
      case FR_INVALID_PARAMETER:
         return "Given parameter is invalid";
      default:
         break;
   }
   return "Unknown error";
}

/* How many bytes follow a UTF-8 lead byte, by its leading one bits; -1 for a byte that leads
 * nothing */
static int fatfs_utf8_trail_count(uint8_t lead)
{
   if (lead < 0x80)
      return 0;
   if ((lead & 0xe0) == 0xc0)
      return 1;
   if ((lead & 0xf0) == 0xe0)
      return 2;
   if ((lead & 0xf8) == 0xf0)
      return 3;
   return -1;
}

/* The length of a UTF-8 name in UTF-16 code units, as FatFs stores it: each invalid sequence
 * counts as one replacement character */
static size_t fatfs_utf16_length(const char *name)
{
   const uint8_t *ptr = (const uint8_t*)name;
   size_t length      = 0;

   while (*ptr)
   {
      const uint8_t lead = *ptr++;
      const int trail    = fatfs_utf8_trail_count(lead);

      length++;
      if (trail > 0)
      {
         uint32_t code_point = lead & (0x7fu >> (trail + 1));
         int remaining       = trail;

         /* a terminator is not a continuation byte either */
         for (; remaining != 0 && (*ptr & 0xc0) == 0x80; remaining--)
            code_point = (code_point << 6) | (*ptr++ & 0x3fu);

         /* a surrogate pair, for what is beyond the basic plane */
         if (remaining == 0 && trail == 3 && code_point >= 0x10000 && code_point <= 0x10ffff)
            length++;
      }
   }
   return length;
}

static bool fatfs_check_compatible(const common_fst_entry_t *entry)
{
   size_t i;

   if (!entry->is_directory)
      return true;

   if (entry->num_children > 65536)
   {
      common_log(FATFS_ERROR, "Directory %s has too many entries (%" PRIu64 ")",
                 entry->physical_name, (uint64_t)entry->num_children);
      return false;
   }

   for (i = 0; i < entry->num_children; i++)
   {
      const common_fst_entry_t *child = &entry->children[i];
      const size_t size               = fatfs_utf16_length(child->virtual_name);

      if (size > 255)
      {
         common_log(FATFS_ERROR, "Filename %s (in directory %s) is too long (%" PRIu64 ")",
                    child->virtual_name, entry->physical_name, (uint64_t)size);
         return false;
      }

      if (child->size >= 4 * FATFS_GIBIBYTE)
      {
         common_log(FATFS_ERROR, "File %s (in directory %s) is too large (%" PRIu64 ")",
                    child->virtual_name, entry->physical_name, (uint64_t)child->size);
         return false;
      }

      if (!fatfs_check_compatible(child))
         return false;
   }

   return true;
}

static uint64_t fatfs_tree_size(const common_fst_entry_t *entry)
{
   uint64_t size = 0;
   size_t i;

   if (!entry->is_directory)
      return fatfs_align_up(entry->size);

   for (i = 0; i < entry->num_children; i++)
   {
      /* For simplicity, assume that all names are LFN. */
      const uint64_t num_lfn_entries =
            (fatfs_utf16_length(entry->children[i].virtual_name) + 13 - 1) / 13;
      size += 32;
      size += num_lfn_entries * 32;
   }
   size = fatfs_align_up(size);

   for (i = 0; i < entry->num_children; i++)
      size += fatfs_tree_size(&entry->children[i]);

   return size;
}

/* The file entry describes, open in src, copied into the SD image */
static bool fatfs_pack_file(RFILE *src, const common_fst_entry_t *entry, uint8_t *tmp_buffer)
{
   FIL dst;
   FRESULT error_code;
   uint64_t src_size;
   uint64_t size;

   memset(&dst, 0, sizeof(dst));
   error_code = f_open(&dst, entry->virtual_name, FA_CREATE_ALWAYS | FA_WRITE);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to open file %s in SD image: %s", entry->physical_name,
                 fatfs_error_to_string(error_code));
      return false;
   }

   src_size = rfile_size(src);
   if (src_size != entry->size)
   {
      common_log(FATFS_ERROR,
                 "File at %s does not match previously read filesize (%" PRIu64 " != %" PRIu64
                 ")",
                 entry->physical_name, (uint64_t)entry->size, src_size);
      return false;
   }

   if (entry->size >= 4 * FATFS_GIBIBYTE)
   {
      common_log(FATFS_ERROR, "File at %s is too large to fit into FAT (%" PRIu64 " >= 4GiB)",
                 entry->physical_name, (uint64_t)entry->size);
      return false;
   }

   size = entry->size;
   while (size > 0)
   {
      const UINT chunk_size = size < FATFS_MAX_CLUSTER_SIZE ? (UINT)size : FATFS_MAX_CLUSTER_SIZE;
      UINT written_size;

      if (!rfile_read(src, tmp_buffer, chunk_size))
      {
         common_log(FATFS_ERROR, "Failed to read data from file at %s", entry->physical_name);
         return false;
      }

      error_code = f_write(&dst, tmp_buffer, chunk_size, &written_size);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to write file %s to SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }

      if (written_size != chunk_size)
      {
         common_log(FATFS_ERROR, "Failed to write bytes of file %s to SD image (%u != %u)",
                    entry->physical_name, written_size, chunk_size);
         return false;
      }

      size -= chunk_size;
   }

   error_code = f_close(&dst);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to close file %s in SD image: %s", entry->physical_name,
                 fatfs_error_to_string(error_code));
      return false;
   }

   return true;
}

static bool fatfs_pack(const common_fst_entry_t *entry, bool is_root, uint8_t *tmp_buffer)
{
   FRESULT error_code;
   size_t i;

   if (!entry->is_directory)
   {
      bool packed;
      RFILE *const src = rfile_open(entry->physical_name, "rb");

      if (!src)
      {
         common_log(FATFS_ERROR, "Failed to open file %s", entry->physical_name);
         return false;
      }

      packed = fatfs_pack_file(src, entry, tmp_buffer);
      if (!rfile_close(src) && packed)
      {
         common_log(FATFS_ERROR, "Failed to close file %s", entry->physical_name);
         return false;
      }
      return packed;
   }

   if (!is_root)
   {
      error_code = f_mkdir(entry->virtual_name);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to make directory %s in SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }

      error_code = f_chdir(entry->virtual_name);
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to entry directory %s in SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }
   }

   for (i = 0; i < entry->num_children; i++)
   {
      if (!fatfs_pack(&entry->children[i], false, tmp_buffer))
         return false;
   }

   if (!is_root)
   {
      error_code = f_chdir("..");
      if (error_code != FR_OK)
      {
         common_log(FATFS_ERROR, "Failed to leave directory %s in SD image: %s",
                    entry->physical_name, fatfs_error_to_string(error_code));
         return false;
      }
   }

   return true;
}

/* A file is written under this name in the folder until it is whole and on the disk. The card never
 * has it. */
#define FATFS_TEMP_NAME "parallel-gx1-sd-card-unpacking.tmp"

/* folder ends in a separator */
static bool fatfs_temp_path(char *out, size_t size, const char *folder)
{
   return (size_t)snprintf(out, size, "%s" FATFS_TEMP_NAME, folder) < size;
}

bool common_fatfs_sync_sd_folder_to_image(uint64_t image_size)
{
   char temp_image_path[PATH_MAX_LENGTH];
   common_fst_entry_t root;
   common_fatfs_callbacks_t callbacks;
   fatfs_sd_card_t card;
   MKFS_PARM options;
   FATFS fs;
   FRESULT error_code;
   uint64_t size          = image_size;
   uint8_t *tmp_buffer    = NULL;
   bool mounted           = false;
   bool result            = false;
   const char *source_dir = common_file_user_path(D_WIISDCARDSYNCFOLDER_IDX);
   const char *image_path = common_file_user_path(F_WIISDCARDIMAGE_IDX);

   if (!*source_dir || !*image_path)
      return false;

   common_log(FATFS_LOG(COMMON_LOG_LINFO),
              "Starting SD card conversion from folder %s to file %s", source_dir, image_path);

   if (!common_file_is_directory(source_dir))
   {
      common_log(FATFS_ERROR, "%s is not a directory, not converting", source_dir);
      return false;
   }

   /* one that an end in the middle of unpacking left */
   if (fatfs_temp_path(temp_image_path, sizeof(temp_image_path), source_dir)
         && common_file_exists(temp_image_path))
      common_file_delete(temp_image_path);

   common_file_scan_directory_tree(source_dir, true, &root);
   if (!fatfs_check_compatible(&root))
      goto free_root;

   if (size == 0)
   {
      /* Allocate a reasonable amount of free space */
      uint64_t extra;

      size  = fatfs_tree_size(&root);
      extra = size / 2;
      if (extra < 512 * FATFS_MEBIBYTE)
         extra = 512 * FATFS_MEBIBYTE;
      else if (extra > 8 * FATFS_GIBIBYTE)
         extra = 8 * FATFS_GIBIBYTE;
      size += extra;
   }
   size = fatfs_align_up(size);

   if (!fatfs_acquire())
      goto free_root;
   card.image         = NULL;
   card.deterministic = false;
   fatfs_sd_card_callbacks(&callbacks, &card);
   s_callbacks = &callbacks;

   if (!common_file_temp_name(image_path, temp_image_path, sizeof(temp_image_path)))
      goto release;
   card.image = rfile_open(temp_image_path, "w+b");
   if (!card.image)
   {
      common_log(FATFS_ERROR, "Failed to create or overwrite SD image at %s", image_path);
      goto release;
   }

   if (!rfile_truncate(card.image, size))
   {
      common_log(FATFS_ERROR, "Failed to allocate %" PRIu64 " bytes for SD image at %s", size,
                 image_path);
      goto delete_image;
   }

   memset(&options, 0, sizeof(options));
   options.fmt     = FM_FAT32 | FM_SFD;
   options.n_fat   = 0; /* Number of FATs: automatic */
   options.align   = 1; /* Alignment of the data region (in sectors) */
   options.n_root  = 0; /* Number of root directory entries: automatic (and unused for FAT32) */
   options.au_size = 0; /* Cluster size: automatic */

   tmp_buffer = (uint8_t*)calloc(1, FATFS_MAX_CLUSTER_SIZE);
   if (!tmp_buffer)
      goto delete_image;
   error_code = f_mkfs("", &options, tmp_buffer, FATFS_MAX_CLUSTER_SIZE);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to initialize SD image filesystem: %s",
                 fatfs_error_to_string(error_code));
      goto delete_image;
   }

   memset(&fs, 0, sizeof(fs));
   error_code = f_mount(&fs, "", 0);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to mount SD image filesystem: %s",
                 fatfs_error_to_string(error_code));
      goto delete_image;
   }
   mounted = true;

   if (!fatfs_pack(&root, true, tmp_buffer))
   {
      common_log(FATFS_ERROR, "Failed to pack folder %s to SD image at %s", source_dir,
                 temp_image_path);
      goto delete_image;
   }

   /* unmount before closing the image */
   f_unmount("");
   mounted = false;

   {
      const bool closed = rfile_close(card.image);
      card.image        = NULL;
      if (!closed)
      {
         common_log(FATFS_ERROR, "Failed to close SD image at %s", temp_image_path);
         goto delete_image;
      }
   }

   if (!common_file_rename(temp_image_path, image_path))
   {
      common_log(FATFS_ERROR, "Failed to rename SD image from %s to %s", temp_image_path,
                 image_path);
      goto delete_image;
   }

   common_log(FATFS_LOG(COMMON_LOG_LINFO), "Successfully packed folder %s to SD image at %s",
              source_dir, image_path);
   result = true;

delete_image:
   if (mounted)
      f_unmount("");
   free(tmp_buffer);
   if (!result)
   {
      /* delete temp file in failure case */
      rfile_close(card.image);
      common_file_delete(temp_image_path);
   }
release:
   s_callbacks = NULL;
   fatfs_release();
free_root:
   common_fst_entry_free(&root);
   return result;
}

/* ---- From the image to the folder */

typedef struct fatfs_unpacker
{
   char path[PATH_MAX_LENGTH];      /* of what is unpacked, in the folder */
   char temp_path[PATH_MAX_LENGTH];
   uint8_t from_image[FATFS_MAX_CLUSTER_SIZE];
   uint8_t from_folder[FATFS_MAX_CLUSTER_SIZE];
} fatfs_unpacker_t;

/* The next bytes of src, a file in the image, as many as fit or as it has left */
static bool fatfs_read_image(fatfs_unpacker_t *unpacker, FIL *src, UINT *size)
{
   const FSIZE_t left = f_size(src) - f_tell(src);
   const UINT wanted  = left < FATFS_MAX_CLUSTER_SIZE ? (UINT)left : FATFS_MAX_CLUSTER_SIZE;
   FRESULT error_code = f_read(src, unpacker->from_image, wanted, size);

   if (error_code == FR_OK && *size != wanted)
      error_code = FR_DISK_ERR;
   if (error_code == FR_OK)
      return true;
   common_log(FATFS_ERROR, "Failed to read from file %s in SD image: %s", unpacker->path,
              fatfs_error_to_string(error_code));
   return false;
}

/* Whether the folder has just that file */
static bool fatfs_is_unpacked(fatfs_unpacker_t *unpacker, FIL *src)
{
   RFILE *const file = rfile_open(unpacker->path, "rb");
   bool is_same      = file && rfile_size(file) == f_size(src);

   while (is_same && !f_eof(src))
   {
      UINT size;
      is_same = fatfs_read_image(unpacker, src, &size)
         && rfile_read(file, unpacker->from_folder, size)
         && !memcmp(unpacker->from_image, unpacker->from_folder, size);
   }
   rfile_close(file);
   return is_same;
}

/* The file called name in the directory FatFs is in. What the folder has there is left alone when
 * it is the same, and otherwise until the new one is on the disk. */
static bool fatfs_unpack_file(fatfs_unpacker_t *unpacker, const char *name)
{
   FIL src;
   RFILE *dst;
   bool is_whole;
   FRESULT error_code;

   memset(&src, 0, sizeof(src));
   error_code = f_open(&src, name, FA_READ);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to open file %s in SD image: %s", unpacker->path,
                 fatfs_error_to_string(error_code));
      return false;
   }
   if (fatfs_is_unpacked(unpacker, &src))
   {
      f_close(&src);
      return true;
   }

   dst      = rfile_open(unpacker->temp_path, "wb");
   is_whole = dst && f_rewind(&src) == FR_OK;
   while (is_whole && !f_eof(&src))
   {
      UINT size;
      is_whole = fatfs_read_image(unpacker, &src, &size)
         && rfile_write(dst, unpacker->from_image, size);
   }
   f_close(&src);
   is_whole = rfile_close(dst) && is_whole && path_sync(unpacker->temp_path);
   if (is_whole && common_file_is_directory(unpacker->path))
      is_whole = common_file_delete_dir_recursively(unpacker->path);
   if (filestream_finish_atomic_temp(unpacker->path, unpacker->temp_path, is_whole) == 0)
      return true;
   if (is_whole)
      filestream_delete(unpacker->temp_path);
   common_log(FATFS_ERROR, "Failed to write file %s", unpacker->path);
   return false;
}

/* A child's name that would leave its directory: one with a separator, or made of dots */
static bool fatfs_is_path_traversal(const char *name)
{
   if (strchr(name, '\\') || strchr(name, '/'))
      return true;
   while (*name == '.')
      name++;
   return *name == '\0';
}

/* name after the path, which is path_len characters; the new length, or 0 where it does not fit */
static size_t fatfs_append_name(fatfs_unpacker_t *unpacker, size_t path_len, const char *name)
{
   const size_t name_len = strlen(name);

   if (path_len >= sizeof(unpacker->path) - 1
         || name_len >= sizeof(unpacker->path) - 1 - path_len)
   {
      common_log(FATFS_ERROR, "Path of %s in directory %s in SD image is too long", name,
                 unpacker->path);
      return 0;
   }
   unpacker->path[path_len] = '/';
   memcpy(unpacker->path + path_len + 1, name, name_len + 1);
   return path_len + 1 + name_len;
}

static void fatfs_cut_path(fatfs_unpacker_t *unpacker, size_t path_len)
{
   if (path_len < sizeof(unpacker->path))
      unpacker->path[path_len] = '\0';
}

static bool fatfs_change_directory(const fatfs_unpacker_t *unpacker, const char *name)
{
   const FRESULT error_code = f_chdir(name);

   if (error_code == FR_OK)
      return true;
   common_log(FATFS_ERROR, "Failed to go to directory %s of %s in SD image: %s", name,
              unpacker->path, fatfs_error_to_string(error_code));
   return false;
}

/* What the image has in a directory */
typedef struct fatfs_listing
{
   FILINFO *entries; /* owned */
   size_t count;
   size_t capacity;
   size_t next; /* where fatfs_find starts: the folder is mostly in the same order */
} fatfs_listing_t;

/* Of the directory FatFs is in, which is the one at the path. False on error; the entries are to be
 * freed either way. */
static bool fatfs_list(const fatfs_unpacker_t *unpacker, fatfs_listing_t *listing)
{
   DIR directory;
   FRESULT error_code;

   memset(listing, 0, sizeof(*listing));
   memset(&directory, 0, sizeof(directory));
   error_code = f_opendir(&directory, ".");
   while (error_code == FR_OK)
   {
      FILINFO *info;
      if (listing->count == listing->capacity)
      {
         const size_t capacity = listing->capacity ? listing->capacity * 2 : 32;
         FILINFO *const grown  = (FILINFO*)realloc(listing->entries, capacity * sizeof(*grown));
         if (!grown)
         {
            error_code = FR_NOT_ENOUGH_CORE;
            break;
         }
         listing->entries  = grown;
         listing->capacity = capacity;
      }
      info = &listing->entries[listing->count];
      memset(info, 0, sizeof(*info));
      error_code = f_readdir(&directory, info);
      if (error_code != FR_OK)
         break;
      if (info->fname[0] == '\0')
      {
         f_closedir(&directory);
         return true;
      }

      /* FATFS indicates entries that have neither a short nor a long filename this way.
       * These are likely corrupted file entries so just skip them. */
      if (info->fname[0] == '?' && info->fname[1] == '\0' && info->altname[0] == '\0')
         continue;

      /* Check for path traversal attacks. */
      if (fatfs_is_path_traversal(info->fname))
      {
         common_log(FATFS_ERROR,
                    "Path traversal attack detected in directory %s in SD image, child filename "
                    "is %s",
                    unpacker->path, info->fname);
         return false;
      }
      listing->count++;
   }
   common_log(FATFS_ERROR, "Failed to read directory %s in SD image: %s", unpacker->path,
              fatfs_error_to_string(error_code));
   return false;
}

/* What the image has by a name of the folder's, in the directory FatFs is in, which the listing is
 * of: FatFs has no regard to case, so the name found can be another. NULL in found for nothing,
 * false on error. */
static bool fatfs_find(fatfs_listing_t *listing, const char *name, const FILINFO **found)
{
   FILINFO info;
   FRESULT error_code;
   size_t i;

   *found = NULL;
   for (i = 0; i < listing->count; i++)
   {
      const size_t at = (listing->next + i) % listing->count;
      if (!strcmp(listing->entries[at].fname, name))
      {
         listing->next = at + 1;
         *found        = &listing->entries[at];
         return true;
      }
   }

   memset(&info, 0, sizeof(info));
   error_code = f_stat(name, &info);
   if (error_code == FR_NO_FILE || error_code == FR_NO_PATH || error_code == FR_INVALID_NAME
         || error_code == FR_INVALID_DRIVE)
      return true;
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to look for %s in SD image: %s", name,
                 fatfs_error_to_string(error_code));
      return false;
   }
   /* f_stat has the name it was given for a long one: the short one says which it is */
   for (i = 0; i < listing->count && !*found; i++)
   {
      const FILINFO *const entry = &listing->entries[i];
      if (info.altname[0] ? !strcmp(entry->altname, info.altname)
            : !strcmp(entry->fname, info.fname))
         *found = entry;
   }
   return true;
}

/* The entry of that very name in a directory of the folder's, which may be NULL; NULL for none */
static common_fst_entry_t *fatfs_find_entry(const common_fst_entry_t *folder, const char *name)
{
   size_t i;
   for (i = 0; folder && i < folder->num_children; i++)
   {
      if (!strcmp(folder->children[i].virtual_name, name))
         return &folder->children[i];
   }
   return NULL;
}

/* What the image has in another case, as where the game wrote it again, gets that name in the
 * folder too: where the host tells the two apart there would be both, and where it does not, the
 * old name would be taken for that of a file which is gone */
static bool fatfs_match_case(fatfs_unpacker_t *unpacker, size_t path_len,
      fatfs_listing_t *listing, common_fst_entry_t *folder)
{
   size_t i;
   for (i = 0; i < folder->num_children; i++)
   {
      common_fst_entry_t *const entry = &folder->children[i];
      const FILINFO *info;
      char *old_path;
      char *name;
      bool is_renamed;

      if (!fatfs_find(listing, entry->virtual_name, &info))
         return false;
      if (!info || !strcmp(info->fname, entry->virtual_name)
            || fatfs_find_entry(folder, info->fname))
         continue;

      old_path   = fatfs_append_name(unpacker, path_len, entry->virtual_name)
         ? strdup(unpacker->path) : NULL;
      name       = strdup(info->fname);
      is_renamed = old_path && name && fatfs_append_name(unpacker, path_len, name)
         && common_file_rename(old_path, unpacker->path);
      fatfs_cut_path(unpacker, path_len);
      free(old_path);
      if (!is_renamed)
      {
         free(name);
         return false;
      }
      free(entry->physical_name);
      entry->physical_name = name;
      entry->virtual_name  = name;
   }
   return true;
}

/* The directory FatFs is in, into that at the path, which is path_len characters. folder is what
 * was there, NULL for nothing. */
static bool fatfs_unpack_directory(fatfs_unpacker_t *unpacker, size_t path_len,
      common_fst_entry_t *folder)
{
   fatfs_listing_t listing;
   bool is_unpacked = fatfs_list(unpacker, &listing);
   size_t i;

   if (is_unpacked && folder)
      is_unpacked = fatfs_match_case(unpacker, path_len, &listing, folder);
   else if (is_unpacked)
   {
      if (common_file_exists(unpacker->path) && !common_file_is_directory(unpacker->path))
         common_file_delete(unpacker->path);
      is_unpacked = common_file_create_dir(unpacker->path);
   }

   for (i = 0; is_unpacked && i < listing.count; i++)
   {
      const FILINFO *const info = &listing.entries[i];
      const size_t child_len    = fatfs_append_name(unpacker, path_len, info->fname);

      if (!child_len)
         is_unpacked = false;
      else if (!(info->fattrib & AM_DIR))
         is_unpacked = fatfs_unpack_file(unpacker, info->fname);
      else
      {
         common_fst_entry_t *const was = fatfs_find_entry(folder, info->fname);
         is_unpacked = fatfs_change_directory(unpacker, info->fname)
            && fatfs_unpack_directory(unpacker, child_len, was && was->is_directory ? was : NULL)
            && fatfs_change_directory(unpacker, "..");
      }
      fatfs_cut_path(unpacker, path_len);
   }
   free(listing.entries);
   return is_unpacked;
}

/* Once all is unpacked: what was in the folder and is not in the image goes */
static bool fatfs_delete_missing(fatfs_unpacker_t *unpacker, size_t path_len,
      const common_fst_entry_t *folder)
{
   fatfs_listing_t listing;
   bool is_done = fatfs_list(unpacker, &listing);
   size_t i;

   for (i = 0; is_done && i < folder->num_children; i++)
   {
      const common_fst_entry_t *const entry = &folder->children[i];
      const size_t child_len = fatfs_append_name(unpacker, path_len, entry->virtual_name);
      const FILINFO *info;

      if (!child_len || !fatfs_find(&listing, entry->virtual_name, &info))
         is_done = false;
      else if (!info || strcmp(info->fname, entry->virtual_name))
      {
         /* One that cannot be deleted is logged */
         if (entry->is_directory)
            common_file_delete_dir_recursively(unpacker->path);
         else
            common_file_delete(unpacker->path);
      }
      else if (entry->is_directory && (info->fattrib & AM_DIR))
         is_done = fatfs_change_directory(unpacker, entry->virtual_name)
            && fatfs_delete_missing(unpacker, child_len, entry)
            && fatfs_change_directory(unpacker, "..");
      fatfs_cut_path(unpacker, path_len);
   }
   free(listing.entries);
   return is_done;
}

bool common_fatfs_sync_sd_image_to_folder(void)
{
   common_fatfs_callbacks_t callbacks;
   common_fst_entry_t folder;
   fatfs_sd_card_t card;
   FATFS fs;
   FRESULT error_code;
   fatfs_unpacker_t *unpacker;
   size_t target_len;
   bool mounted           = false;
   bool result            = false;
   const char *image_path = common_file_user_path(F_WIISDCARDIMAGE_IDX);
   const char *target_dir = common_file_user_path(D_WIISDCARDSYNCFOLDER_IDX);

   if (!*image_path || !*target_dir)
      return false;
   /* the folder is not this session's to write */
   if (rfile_is_read_only())
      return true;

   if (!fatfs_acquire())
      return false;
   /* the time shouldn't matter since we're not modifying the SD image here, but initialize it
    * to something consistent just in case */
   card.image         = NULL;
   card.deterministic = true;
   fatfs_sd_card_callbacks(&callbacks, &card);
   s_callbacks = &callbacks;

   common_log(FATFS_LOG(COMMON_LOG_LINFO),
              "Starting SD card conversion from file %s to folder %s", image_path, target_dir);

   /* without the trailing separator */
   target_len = strlen(target_dir) - 1;
   unpacker   = (fatfs_unpacker_t*)malloc(sizeof(*unpacker));
   if (!unpacker || target_len >= sizeof(unpacker->path)
         || !fatfs_temp_path(unpacker->temp_path, sizeof(unpacker->temp_path), target_dir))
      goto release;
   memcpy(unpacker->path, target_dir, target_len);
   fatfs_cut_path(unpacker, target_len);

   card.image = rfile_open(image_path, "r+b");
   if (!card.image)
   {
      common_log(FATFS_ERROR, "Failed to open SD image at %s", image_path);
      goto release;
   }

   memset(&fs, 0, sizeof(fs));
   error_code = f_mount(&fs, "", 0);
   if (error_code != FR_OK)
   {
      common_log(FATFS_ERROR, "Failed to mount SD image file system: %s",
                 fatfs_error_to_string(error_code));
      goto release;
   }
   mounted = true;

   common_file_scan_directory_tree(unpacker->path, true, &folder);
   result = fatfs_unpack_directory(unpacker, target_len, folder.is_directory ? &folder : NULL)
      && fatfs_change_directory(unpacker, "/")
      && fatfs_delete_missing(unpacker, target_len, &folder);
   common_fst_entry_free(&folder);

   if (result)
      common_log(FATFS_LOG(COMMON_LOG_LINFO), "Successfully unpacked SD image %s to %s",
                 image_path, target_dir);
   else
      common_log(FATFS_ERROR, "Failed to unpack SD image %s to %s", image_path, target_dir);

release:
   if (mounted)
      f_unmount("");
   rfile_close(card.image);
   free(unpacker);
   s_callbacks = NULL;
   fatfs_release();
   return result;
}

bool common_fatfs_run(const common_fatfs_callbacks_t *callbacks, void (*function)(void *user),
                      void *user)
{
   if (!fatfs_acquire())
      return false;
   s_callbacks = callbacks;
   function(user);
   s_callbacks = NULL;
   fatfs_release();
   return true;
}
