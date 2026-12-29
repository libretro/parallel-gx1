/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitCommon/CodeRecords.h"

#include <stdlib.h>
#include <string.h>

#define CHUNK_SIZE ((u32)1 << CODE_RECORDS_CHUNK_SHIFT)

static code_record_t *get_record(const code_records_t *records, u32 number)
{
   u8 *const chunk = records->chunks[(number - 1) >> CODE_RECORDS_CHUNK_SHIFT];
   return (code_record_t*)(chunk + ((number - 1) & (CHUNK_SIZE - 1)) * records->record_size);
}

static size_t get_piece(const code_records_t *records, const u8 *address)
{
   return (size_t)(address - records->code) >> CODE_RECORDS_PIECE_SHIFT;
}

/* A number not in use, or 0 without memory for more */
static u32 take_number(code_records_t *records)
{
   const u32 number = records->first_free;
   u32 chunk;

   if (number)
   {
      records->first_free = get_record(records, number)->next;
      return number;
   }
   chunk = records->made >> CODE_RECORDS_CHUNK_SHIFT;
   if (chunk == CODE_RECORDS_CHUNKS)
      return 0;
   if (!records->chunks[chunk])
   {
      records->chunks[chunk] = (u8*)malloc(CHUNK_SIZE * records->record_size);
      if (!records->chunks[chunk])
         return 0;
   }
   return ++records->made;
}

bool code_records_init(code_records_t *records, size_t record_size, const u8 *code, size_t size)
{
   const size_t pieces = (size >> CODE_RECORDS_PIECE_SHIFT) + 1;
   if (!records->newest || pieces != records->pieces)
   {
      free(records->newest);
      records->newest = (u32*)calloc(pieces, sizeof(u32));
      records->pieces = records->newest ? pieces : 0;
   }
   records->record_size = record_size;
   records->code        = code;
   code_records_clear(records);
   return records->newest != NULL;
}

void code_records_free(code_records_t *records)
{
   u32 i;
   for (i = 0; i < CODE_RECORDS_CHUNKS; i++)
      free(records->chunks[i]);
   free(records->newest);
   memset(records, 0, sizeof(*records));
}

void code_records_clear(code_records_t *records)
{
   if (records->made)
      memset(records->newest, 0, records->pieces * sizeof(u32));
   records->made       = 0;
   records->first_free = 0;
}

void *code_records_add(code_records_t *records, const u8 *address)
{
   const size_t piece = get_piece(records, address);
   const u32 number   = piece < records->pieces ? take_number(records) : 0;
   code_record_t *record;

   if (!number)
      return NULL;
   record = get_record(records, number);
   memset(record, 0, records->record_size);
   record->at             = (u32)(address - records->code);
   record->next           = records->newest[piece];
   records->newest[piece] = number;
   return record;
}

void *code_records_find(const code_records_t *records, const u8 *address)
{
   const size_t piece = get_piece(records, address);
   u32 number         = piece < records->pieces ? records->newest[piece] : 0;
   while (number)
   {
      code_record_t *const record = get_record(records, number);
      if (record->at == (u32)(address - records->code))
         return record;
      number = record->next;
   }
   return NULL;
}

void code_records_forget(code_records_t *records, const u8 *from, const u8 *to)
{
   size_t piece = get_piece(records, from);
   size_t last;

   if (from >= to)
      return;
   last = get_piece(records, to - 1);
   for (; piece <= last && piece < records->pieces; piece++)
   {
      u32 *link = &records->newest[piece];
      while (*link)
      {
         const u32 number            = *link;
         code_record_t *const record = get_record(records, number);
         if (       record->at < (size_t)(from - records->code)
               || record->at >= (size_t)(to - records->code))
         {
            link = &record->next;
            continue;
         }
         *link               = record->next;
         record->next        = records->first_free;
         records->first_free = number;
      }
   }
}
