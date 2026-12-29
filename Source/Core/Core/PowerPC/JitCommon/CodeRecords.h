/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JITCOMMON_CODE_RECORDS_H
#define CORE_POWERPC_JITCOMMON_CODE_RECORDS_H

/* Records of places in code, the fastmem accesses of a JIT, that only a fault looks for. They are
 * kept in the order they are made in, which is that of the code, each in the list of those in the
 * same KiB of code. They are numbered from 1 on, 0 is none, and never move: a chunk of memory more
 * is all that more of them take. */

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

/* A record's first member */
typedef struct code_record
{
   u32 at;   /* from the start of the code */
   u32 next; /* the one made before it in the same KiB, or the next that is free */
} code_record_t;

#define CODE_RECORDS_PIECE_SHIFT 10
#define CODE_RECORDS_CHUNK_SHIFT 16
#define CODE_RECORDS_CHUNKS 64

typedef struct code_records
{
   const u8 *code;
   size_t record_size;
   size_t pieces;
   u32 *newest; /* by piece of the code */
   u8 *chunks[CODE_RECORDS_CHUNKS];
   u32 made;
   u32 first_free;
} code_records_t;

RETRO_BEGIN_DECLS

/* For the size bytes of code, less than 4 GiB, with none in it. records is zeroes the first time,
 * and has the same record_size after it. */
bool code_records_init(code_records_t *records, size_t record_size, const u8 *code, size_t size);
void code_records_free(code_records_t *records);
void code_records_clear(code_records_t *records);
/* A new one, zeroes but for the code_record_t; NULL out of memory or for an address elsewhere */
void *code_records_add(code_records_t *records, const u8 *address);
/* The newest there, NULL if there is none */
void *code_records_find(const code_records_t *records, const u8 *address);
/* Those from from to to go: that code is to be written over */
void code_records_forget(code_records_t *records, const u8 *from, const u8 *to);

RETRO_END_DECLS

#endif
