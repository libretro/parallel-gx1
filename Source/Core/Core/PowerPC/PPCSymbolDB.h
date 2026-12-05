// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/SymbolDB.h"

/* The CPU's symbols, a symbol_db_t: what boot, the map files and the ELF symbols add */

/* A function is analyzed for its size where it is new */
void ppc_symbols_add_known(symbol_db_t* db, u32 start_addr, u32 size, const char* name,
                           enum symbol_type type);

/* The symbol starting at addr, or else the one addr lies in, or NULL */
const symbol_t* ppc_symbols_from_addr(const symbol_db_t* db, u32 addr);

/* The active title's map file, where there is one; whether the symbols changed */
bool ppc_symbols_load_map_on_boot(symbol_db_t* db);
/* The symbols of a map file; with bad, every one taken as outside RAM */
bool ppc_symbols_load_map(symbol_db_t* db, const char* filename, bool bad);
