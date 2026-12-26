/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "Common/SymbolDB.h"

void symbol_rename(symbol_t *symbol, const char *name)
{
   const size_t name_size = strlen(name) + 1;
   char *copy             = (char*)malloc(name_size);
   if (!copy)
      return;
   memcpy(copy, name, name_size);
   free(symbol->name);
   symbol->name = copy;
   /* the name before any argument list, and before any space */
   symbol->function_name_length = (uint32_t)strcspn(copy, "( ");
}

/* Whether the stripped function name, the name up to a '(' or ' ', is name's length chars */
static bool symbol_has_function_name(
      const symbol_t *symbol, const char *function_name, size_t length)
{
   return symbol->name && symbol->function_name_length == length
       && !memcmp(symbol->name, function_name, length);
}

uint32_t symbol_list_lower_bound(const symbol_list_t *list, uint32_t address)
{
   uint32_t low  = 0;
   uint32_t high = list->count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (list->symbols[mid].address < address)
         low = mid + 1;
      else
         high = mid;
   }
   return low;
}

symbol_t *symbol_list_find_or_insert(symbol_list_t *list, uint32_t address, const char *name,
      bool *inserted)
{
   const uint32_t index = symbol_list_lower_bound(list, address);
   symbol_t symbol;

   *inserted = false;
   if (index < list->count && list->symbols[index].address == address)
      return &list->symbols[index];

   if (list->count == list->capacity)
   {
      const uint32_t capacity = list->capacity ? list->capacity * 2 : 256;
      symbol_t *grown = (symbol_t*)realloc(list->symbols, capacity * sizeof(symbol_t));
      if (!grown)
         return NULL;
      list->symbols  = grown;
      list->capacity = capacity;
   }

   memset(&symbol, 0, sizeof(symbol));
   symbol.type = SYMBOL_FUNCTION;
   symbol_rename(&symbol, name);
   if (!symbol.name)
      return NULL;

   memmove(&list->symbols[index + 1], &list->symbols[index],
         (list->count - index) * sizeof(symbol_t));
   list->symbols[index] = symbol;
   list->count++;
   *inserted = true;
   return &list->symbols[index];
}

void symbol_list_free(symbol_list_t *list)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
      free(list->symbols[i].name);
   free(list->symbols);
   list->symbols  = NULL;
   list->count    = 0;
   list->capacity = 0;
}

void symbol_db_init(symbol_db_t *db)
{
   memset(db, 0, sizeof(*db));
}

void symbol_db_deinit(symbol_db_t *db)
{
   symbol_list_free(&db->functions);
   free(db->map_name);
   db->map_name = NULL;
}

bool symbol_db_is_empty(const symbol_db_t *db)
{
   return db->functions.count == 0;
}

bool symbol_db_clear(symbol_db_t *db)
{
   free(db->map_name);
   db->map_name = NULL;
   if (symbol_db_is_empty(db))
      return false;
   symbol_list_free(&db->functions);
   return true;
}

const symbol_t *symbol_db_find_function_name(const symbol_db_t *db, const char *function_name,
      size_t length, uint32_t start, uint32_t *found_index)
{
   uint32_t i;
   for (i = start; i < db->functions.count; i++)
   {
      if (symbol_has_function_name(&db->functions.symbols[i], function_name, length))
      {
         *found_index = i;
         return &db->functions.symbols[i];
      }
   }
   return NULL;
}
