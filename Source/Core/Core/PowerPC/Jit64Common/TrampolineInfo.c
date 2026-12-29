/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64Common/TrampolineInfo.h"

#include <stdlib.h>
#include <string.h>

#define CHUNK_SIZE ((u32)1 << TRAMPOLINE_INFOS_CHUNK_SHIFT)

static trampoline_info_t *get_info(trampoline_infos_t *infos, u32 number)
{
   return &infos->chunks[(number - 1) >> TRAMPOLINE_INFOS_CHUNK_SHIFT][(number - 1)
         & (CHUNK_SIZE - 1)];
}

/* A number not in use, or 0 without memory for more */
static u32 take_number(trampoline_infos_t *infos)
{
   const u32 number = infos->first_free;
   u32 chunk;

   if (number)
   {
      infos->first_free = get_info(infos, number)->next;
      return number;
   }
   chunk = infos->made >> TRAMPOLINE_INFOS_CHUNK_SHIFT;
   if (chunk == TRAMPOLINE_INFOS_CHUNKS)
      return 0;
   if (!infos->chunks[chunk])
   {
      infos->chunks[chunk] = (trampoline_info_t*)malloc(CHUNK_SIZE * sizeof(trampoline_info_t));
      if (!infos->chunks[chunk])
         return 0;
   }
   return ++infos->made;
}

bool trampoline_infos_init(trampoline_infos_t *infos, const u8 *code, size_t size)
{
   const size_t pieces = (size >> TRAMPOLINE_INFOS_PIECE_SHIFT) + 1;
   if (!infos->newest || pieces != infos->pieces)
   {
      free(infos->newest);
      infos->newest = (u32*)calloc(pieces, sizeof(u32));
      infos->pieces = infos->newest ? pieces : 0;
   }
   infos->code = code;
   trampoline_infos_clear(infos);
   return infos->newest != NULL;
}

void trampoline_infos_free(trampoline_infos_t *infos)
{
   u32 i;
   for (i = 0; i < TRAMPOLINE_INFOS_CHUNKS; i++)
      free(infos->chunks[i]);
   free(infos->newest);
   memset(infos, 0, sizeof(*infos));
}

void trampoline_infos_clear(trampoline_infos_t *infos)
{
   if (infos->made)
      memset(infos->newest, 0, infos->pieces * sizeof(u32));
   infos->made       = 0;
   infos->first_free = 0;
}

trampoline_info_t *trampoline_infos_add(trampoline_infos_t *infos, const u8 *address)
{
   const size_t piece      = (size_t)(address - infos->code) >> TRAMPOLINE_INFOS_PIECE_SHIFT;
   const u32 number        = piece < infos->pieces ? take_number(infos) : 0;
   trampoline_info_t *info = number ? get_info(infos, number) : &infos->unused;

   memset(info, 0, sizeof(*info));
   info->address = address;
   if (number)
   {
      info->next           = infos->newest[piece];
      infos->newest[piece] = number;
   }
   return info;
}

trampoline_info_t *trampoline_infos_find(trampoline_infos_t *infos, const u8 *address)
{
   const size_t piece = (size_t)(address - infos->code) >> TRAMPOLINE_INFOS_PIECE_SHIFT;
   u32 number         = piece < infos->pieces ? infos->newest[piece] : 0;
   while (number)
   {
      trampoline_info_t *const info = get_info(infos, number);
      if (info->address == address)
         return info;
      number = info->next;
   }
   return NULL;
}

void trampoline_infos_forget(trampoline_infos_t *infos, const u8 *from, const u8 *to)
{
   size_t piece = (size_t)(from - infos->code) >> TRAMPOLINE_INFOS_PIECE_SHIFT;
   size_t last;

   if (from >= to)
      return;
   last = (size_t)(to - 1 - infos->code) >> TRAMPOLINE_INFOS_PIECE_SHIFT;
   for (; piece <= last && piece < infos->pieces; piece++)
   {
      u32 *link = &infos->newest[piece];
      while (*link)
      {
         const u32 number              = *link;
         trampoline_info_t *const info = get_info(infos, number);
         if (info->address < from || info->address >= to)
         {
            link = &info->next;
            continue;
         }
         *link             = info->next;
         info->next        = infos->first_free;
         infos->first_free = number;
      }
   }
}
