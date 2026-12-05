/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "Core/IOS/USB/Emulated/Skylanders/SkylanderCrypto.h"

uint16_t sky_crc16(const uint8_t *data, size_t size)
{
   const uint16_t polynomial = 0x1021;
   uint16_t crc              = 0xFFFF;
   size_t i;

   for (i = 0; i < size; ++i)
   {
      unsigned j;
      crc ^= (uint16_t)(data[i] << 8);
      for (j = 0; j < 8; j++)
      {
         if (crc & 0x8000)
            crc = (uint16_t)((crc << 1) ^ polynomial);
         else
            crc = (uint16_t)(crc << 1);
      }
   }

   return crc;
}

void sky_checksum_type1(const uint8_t *data_start, uint8_t *output)
{
   uint8_t input[0x10];
   uint16_t crc;
   memcpy(input, data_start, 0x10);
   input[0xE] = 0x05;
   input[0xF] = 0x00;
   crc        = sky_crc16(input, sizeof(input));
   memcpy(output, &crc, 2);
}

void sky_checksum_type2(const uint8_t *data_start, uint8_t *output)
{
   uint8_t input[0x30];
   uint16_t crc;
   memcpy(input, data_start, 0x20);
   memcpy(input + 0x20, data_start + 0x30, 0x10);
   crc = sky_crc16(input, sizeof(input));
   memcpy(output, &crc, 2);
}

/* Of 0x110 octets, all but the first 0x30 zero */
void sky_checksum_type3(const uint8_t *data_start, uint8_t *output)
{
   uint8_t input[0x110];
   uint16_t crc;
   memcpy(input, data_start, 0x20);
   memcpy(input + 0x20, data_start + 0x30, 0x10);
   memset(input + 0x30, 0, sizeof(input) - 0x30);
   crc = sky_crc16(input, sizeof(input));
   memcpy(output, &crc, 2);
}

void sky_checksum_type6(const uint8_t *data_start, uint8_t *output)
{
   uint8_t input[0x40];
   uint16_t crc;
   memcpy(input, data_start, 0x20);
   memcpy(input + 0x20, data_start + 0x30, 0x20);
   input[0x0] = 0x06;
   input[0x1] = 0x01;
   crc        = sky_crc16(input, sizeof(input));
   memcpy(output, &crc, 2);
}

void sky_toy_code(uint64_t code, uint8_t *out)
{
   static const char lookup_table[] = "23456789BCDFGHJKLMNPQRSTVWXYZ";
   uint8_t code_bytes[10];
   size_t i;

   if (code == 0)
   {
      memset(out, 0, 11);
      out[0] = 'N';
      out[1] = '/';
      out[2] = 'A';
      return;
   }

   for (i = 0; i < 10; ++i)
   {
      code_bytes[i] = (uint8_t)(code % 29);
      code         /= 29;
   }

   /* most significant digit first, a dash after the fifth */
   for (i = 0; i < 5; ++i)
      out[i] = (uint8_t)lookup_table[code_bytes[9 - i]];
   out[5] = '-';
   for (i = 5; i < 10; ++i)
      out[i + 1] = (uint8_t)lookup_table[code_bytes[9 - i]];
}
