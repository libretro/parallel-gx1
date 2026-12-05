/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

#include "Common/RFile.h"
#include "Core/IOS/USB/Emulated/Skylanders/SkylanderCrypto.h"
#include "Core/IOS/USB/Emulated/Skylanders/SkylanderFigure.h"

#define SKY_HASH_IN_SIZE 0x56

/* The block's key comes from the MD5 of: the first two blocks, the block's index, then this */
static const uint8_t sky_hash_const[0x35] = {
   /* " Copyright (C) 2010 Activision. All Rights Reserved. " */
   0x20, 0x43, 0x6F, 0x70, 0x79, 0x72, 0x69, 0x67, 0x68, 0x74, 0x20, 0x28, 0x43, 0x29,
   0x20, 0x32, 0x30, 0x31, 0x30, 0x20, 0x41, 0x63, 0x74, 0x69, 0x76, 0x69, 0x73, 0x69,
   0x6F, 0x6E, 0x2E, 0x20, 0x41, 0x6C, 0x6C, 0x20, 0x52, 0x69, 0x67, 0x68, 0x74, 0x73,
   0x20, 0x52, 0x65, 0x73, 0x65, 0x72, 0x76, 0x65, 0x64, 0x2E, 0x20};

/* hash_in: SKY_HASH_IN_SIZE octets, all but the block index at 0x20 */
static void sky_figure_hash_in(const sky_figure_t *figure, uint8_t *hash_in)
{
   memcpy(hash_in, figure->data, 2 * SKY_BLOCK_SIZE);
   hash_in[0x20] = 0;
   memcpy(hash_in + 0x21, sky_hash_const, sizeof(sky_hash_const));
}

/* The AES key of block index */
static void sky_figure_block_key(uint8_t *hash_in, uint8_t index, struct aes_ctx *aes)
{
   uint8_t hash_out[16];
   MD5_CTX md5;
   hash_in[0x20] = index;
   MD5_Init(&md5);
   MD5_Update(&md5, hash_in, SKY_HASH_IN_SIZE);
   MD5_Final(hash_out, &md5);
   aes_init(aes, hash_out, sizeof(hash_out));
}

/* The sector trailers and the first 8 blocks are kept in the clear */
static int sky_block_is_plain(unsigned index)
{
   return (index + 1) % 4 == 0 || index < 8;
}

static uint16_t sky_get16(const uint8_t *p)
{
   uint16_t v;
   memcpy(&v, p, sizeof(v));
   return v;
}

static uint32_t sky_get32(const uint8_t *p)
{
   uint32_t v;
   memcpy(&v, p, sizeof(v));
   return v;
}

static uint64_t sky_get64(const uint8_t *p)
{
   uint64_t v;
   memcpy(&v, p, sizeof(v));
   return v;
}

static void sky_get_date_time(const uint8_t *p, sky_date_time_t *out)
{
   out->minute = p[0];
   out->hour   = p[1];
   out->day    = p[2];
   out->month  = p[3];
   out->year   = sky_get16(p + 4);
}

static void sky_put_date_time(uint8_t *p, const sky_date_time_t *in)
{
   p[0] = in->minute;
   p[1] = in->hour;
   p[2] = in->day;
   p[3] = in->month;
   memcpy(p + 4, &in->year, 2);
}

/* input: SKY_FIGURE_SIZE octets decrypted, encrypted into the figure's data */
static void sky_figure_encrypt(sky_figure_t *figure, const uint8_t *input)
{
   uint8_t hash_in[SKY_HASH_IN_SIZE];
   unsigned i;

   /* the key comes from the first two blocks, which stay in the clear */
   memcpy(figure->data, input, 2 * SKY_BLOCK_SIZE);
   sky_figure_hash_in(figure, hash_in);
   for (i = 0; i < SKY_BLOCK_COUNT; ++i)
   {
      const uint8_t *in = input + i * SKY_BLOCK_SIZE;
      uint8_t *out      = figure->data + i * SKY_BLOCK_SIZE;
      struct aes_ctx aes;

      if (sky_block_is_plain(i))
      {
         memcpy(out, in, SKY_BLOCK_SIZE);
         continue;
      }
      sky_figure_block_key(hash_in, (uint8_t)i, &aes);
      aes_encrypt_block(&aes, in, out);
   }
}

sky_figure_t *sky_figure_new(const char *path)
{
   sky_figure_t *figure = (sky_figure_t*)calloc(1, sizeof(*figure));
   if (figure)
      figure->file = rfile_open(path, "w+b");
   return figure;
}

sky_figure_t *sky_figure_open(RFILE *file)
{
   sky_figure_t *figure = (sky_figure_t*)calloc(1, sizeof(*figure));
   if (!figure)
   {
      rfile_close(file);
      return NULL;
   }
   figure->file = file;
   rfile_seek(file, 0, RETRO_VFS_SEEK_POSITION_START);
   rfile_read(file, figure->data, sizeof(figure->data));
   return figure;
}

void sky_figure_free(sky_figure_t *figure)
{
   if (!figure)
      return;
   rfile_close(figure->file);
   free(figure);
}

void sky_figure_save(sky_figure_t *figure)
{
   rfile_seek(figure->file, 0, RETRO_VFS_SEEK_POSITION_START);
   rfile_write(figure->file, figure->data, SKY_FIGURE_SIZE);
}

void sky_figure_close(sky_figure_t *figure)
{
   rfile_close(figure->file);
   figure->file = NULL;
}

void sky_figure_get_block(const sky_figure_t *figure, uint8_t index, uint8_t *dest)
{
   memcpy(dest, figure->data + index * SKY_BLOCK_SIZE, SKY_BLOCK_SIZE);
}

void sky_figure_set_block(sky_figure_t *figure, uint8_t index, const uint8_t *src)
{
   memcpy(figure->data + index * SKY_BLOCK_SIZE, src, SKY_BLOCK_SIZE);
}

void sky_figure_decrypt(const sky_figure_t *figure, uint8_t *dest)
{
   uint8_t hash_in[SKY_HASH_IN_SIZE];
   unsigned i;

   sky_figure_hash_in(figure, hash_in);
   for (i = 0; i < SKY_BLOCK_COUNT; ++i)
   {
      const uint8_t *in = figure->data + i * SKY_BLOCK_SIZE;
      uint8_t *out      = dest + i * SKY_BLOCK_SIZE;
      unsigned total    = 0;
      unsigned j;
      struct aes_ctx aes;

      if (sky_block_is_plain(i))
      {
         memcpy(out, in, SKY_BLOCK_SIZE);
         continue;
      }
      /* an empty block stays empty */
      for (j = 0; j < SKY_BLOCK_SIZE; j++)
         total += in[j];
      if ((uint16_t)total == 0)
      {
         memset(out, 0, SKY_BLOCK_SIZE);
         continue;
      }
      sky_figure_block_key(hash_in, (uint8_t)i, &aes);
      aes_decrypt_block(&aes, in, out);
   }
}

/* Of the two copies of an area, the one with the higher counter is the newer */
static unsigned sky_newest_area(const uint8_t *decrypted)
{
   return (decrypted[0x89] + 1U) != decrypted[0x249] ? 0x80 : 0x240;
}

void sky_figure_get_data(const sky_figure_t *figure, sky_figure_data_t *out)
{
   const sky_data_t *found;
   uint8_t decrypted[SKY_FIGURE_SIZE];
   unsigned area;

   memset(out, 0, sizeof(*out));
   out->figure_id       = sky_get16(figure->data + 0x10);
   out->variant_id      = sky_get16(figure->data + 0x1C);
   found                = sky_find(out->figure_id, out->variant_id);
   out->normalized_type = sky_normalize_type(found ? found->type : SKY_TYPE_ITEM);

   if (out->normalized_type == SKY_TYPE_SKYLANDER)
   {
      sky_skylander_data_t *sky = &out->u.skylander;
      unsigned i;

      sky_figure_decrypt(figure, decrypted);
      area             = sky_newest_area(decrypted);
      sky->money       = sky_get16(decrypted + area + 0x3);
      sky->hero_level  = sky_get16(decrypted + area + 0x5A);
      sky->playtime    = sky_get32(decrypted + area + 0x5);
      sky_get_date_time(decrypted + area + 0x60, &sky->last_reset);
      sky_get_date_time(decrypted + area + 0x50, &sky->last_placed);
      sky_toy_code(sky_get64(decrypted + 0x14), sky->toy_code);
      /* the nickname in two halves */
      for (i = 0; i < 8; ++i)
      {
         sky->nickname[i]     = sky_get16(decrypted + area + 0x20 + i * 2);
         sky->nickname[i + 8] = sky_get16(decrypted + area + 0x40 + i * 2);
      }
   }
   else if (out->normalized_type == SKY_TYPE_TROPHY)
   {
      sky_figure_decrypt(figure, decrypted);
      area                          = sky_newest_area(decrypted);
      out->u.trophy.unlocked_villains = decrypted[area + 0x14];
   }
}

/* The checksums of the area at area, and its counter one past the other copy's */
static void sky_seal_area(uint8_t *decrypted, unsigned area)
{
   const unsigned other = area == 0x80 ? 0x240 : 0x80;
   sky_checksum_type3(decrypted + area + 0x50, decrypted + area + 0xA);
   sky_checksum_type2(decrypted + area + 0x10, decrypted + area + 0xC);
   decrypted[area + 9] = (uint8_t)(decrypted[other + 9] + 1);
   sky_checksum_type1(decrypted + area, decrypted + area + 0xE);
}

/* The same for the second pair of areas */
static void sky_seal_second_area(uint8_t *decrypted)
{
   const unsigned area  = (decrypted[0x112] != (decrypted[0x2D2] + 1U)) ? 0x110 : 0x2D0;
   const unsigned other = area == 0x110 ? 0x2D0 : 0x110;
   decrypted[area + 2] = (uint8_t)(decrypted[other + 2] + 1);
   sky_checksum_type6(decrypted + area, decrypted + area);
}

void sky_figure_set_data(sky_figure_t *figure, const sky_figure_data_t *data)
{
   uint8_t decrypted[SKY_FIGURE_SIZE];
   /* only the older copy of an area is written */
   unsigned area;

   sky_figure_decrypt(figure, decrypted);
   area = (decrypted[0x89] != (decrypted[0x249] + 1U)) ? 0x80 : 0x240;

   if (data->normalized_type == SKY_TYPE_SKYLANDER)
   {
      const sky_skylander_data_t *sky = &data->u.skylander;
      unsigned i;

      memcpy(decrypted + area + 0x3, &sky->money, 2);
      memcpy(decrypted + area + 0x5A, &sky->hero_level, 2);
      memcpy(decrypted + area + 0x5, &sky->playtime, 4);
      sky_put_date_time(decrypted + area + 0x60, &sky->last_reset);
      sky_put_date_time(decrypted + area + 0x50, &sky->last_placed);
      for (i = 0; i < 8; ++i)
      {
         memcpy(decrypted + area + 0x20 + i * 2, &sky->nickname[i], 2);
         memcpy(decrypted + area + 0x40 + i * 2, &sky->nickname[8 + i], 2);
      }
      sky_seal_area(decrypted, area);
      sky_seal_second_area(decrypted);
   }
   else if (data->normalized_type == SKY_TYPE_TROPHY)
   {
      decrypted[area + 0x14] = data->u.trophy.unlocked_villains;
      sky_seal_area(decrypted, area);
      sky_seal_second_area(decrypted);
   }

   sky_figure_encrypt(figure, decrypted);
   sky_figure_save(figure);
}
