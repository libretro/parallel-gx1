/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_endianness.h>
#include <streams/file_stream.h>

#include "Core/HW/Sram.h"

/* What a console without an SRAM file has */
static const sram_t sram_dump = {
   0,
   {
      0, 0, /* the checksums: sram_init's */
      0, 0, 0, 0, 0, 0,
      0x20 | SRAM_FLAG_OOBE_DONE | SRAM_FLAG_STEREO
   },
   {
      {
         {'D', 'O', 'L', 'P', 'H', 'I', 'N', 'S', 'L', 'O', 'T', 'A'},
         {'D', 'O', 'L', 'P', 'H', 'I', 'N', 'S', 'L', 'O', 'T', 'B'}
      },
      0,
      {0, 0, 0, 0},
      0,
      0,
      {0x6E, 0x6D},
      0,
      {0, 0}
   }
};

void sram_init(sram_t *sram, const char *filename)
{
   RFILE *file = filestream_open(filename, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (file)
   {
      const int64_t read = filestream_read(file, sram, sizeof(*sram));
      filestream_close(file);
      if (read == (int64_t)sizeof(*sram))
         return;
   }
   memcpy(sram, &sram_dump, sizeof(*sram));
   sram->settings.checksum_be = swap_if_little16(0x002c);
   sram->settings.checksum_inv_be = swap_if_little16(0xffd0);
}

void sram_set_card_flash_id(sram_t *sram, const uint8_t *buffer, int card_index)
{
   uint64_t rand;
   uint8_t csum = 0;
   int i;

   memcpy(&rand, &buffer[12], sizeof(rand));
   rand = swap_if_little64(rand);
   for (i = 0; i < 12; i++)
   {
      rand = ((rand * 0x41c64e6dULL) + 0x3039ULL) >> 16;
      sram->settings_ex.flash_id[card_index][i] = (uint8_t)(buffer[i] - ((uint8_t)rand & 0xff));
      csum += sram->settings_ex.flash_id[card_index][i];
      rand = ((rand * 0x41c64e6dULL) + 0x3039ULL) >> 16;
      rand &= 0x7fffULL;
   }
   sram->settings_ex.flash_id_checksum[card_index] = csum ^ 0xFF;
}

/* 16bit big-endian additive checksum */
void sram_fix_checksums(sram_t *sram)
{
   uint16_t checksum = 0;
   uint16_t checksum_inv = 0;
   const uint8_t *p = (const uint8_t*)&sram->settings.rtc_bias;
   const uint8_t *end = (const uint8_t*)&sram->settings_ex;

   for (; p != end; p += 2)
   {
      const uint16_t value = (uint16_t)((p[0] << 8) | p[1]);
      checksum += value;
      checksum_inv += (uint16_t)~value;
   }
   sram->settings.checksum_be = swap_if_little16(checksum);
   sram->settings.checksum_inv_be = swap_if_little16(checksum_inv);
}
