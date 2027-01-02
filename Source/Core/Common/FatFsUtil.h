/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FAT_FS_UTIL_H
#define COMMON_FAT_FS_UTIL_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The disk FatFs reads and writes while it runs for one user: each function gets user, and
 * returns a DRESULT. get_fattime may be NULL, for the host's local time. */
typedef struct common_fatfs_callbacks
{
   int (*disk_read)(void *user, uint8_t pdrv, uint8_t *buff, uint32_t sector,
                    unsigned int count);
   int (*disk_write)(void *user, uint8_t pdrv, const uint8_t *buff, uint32_t sector,
                     unsigned int count);
   int (*disk_ioctl)(void *user, uint8_t pdrv, uint8_t cmd, void *buff);
   uint32_t (*get_fattime)(void *user);
   void *user;
} common_fatfs_callbacks_t;

/* Packs the SD card sync folder into the SD card image, which is made image_size bytes large;
 * 0 for a size that fits the folder with room to spare. An image that has just what the folder has
 * from the last time stays. Where is_writable, and the session ends
 * without the image unpacked, what was written to it is brought into the folder first the next
 * time. False too where that fails: the image is as it was then. */
bool common_fatfs_sync_sd_folder_to_image(uint64_t image_size, bool is_writable);
/* Unpacks the SD card image into the SD card sync folder, replacing what the folder held, unless
 * nothing was written to it. */
bool common_fatfs_sync_sd_image_to_folder(void);

/* Runs function with FatFs reading and writing through callbacks; false, without running it,
 * when FatFs is busy on another thread */
bool common_fatfs_run(const common_fatfs_callbacks_t *callbacks, void (*function)(void *user),
                      void *user);

RETRO_END_DECLS

#endif
