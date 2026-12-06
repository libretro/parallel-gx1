// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}
class PointerWrap;

/* The DSP is emulated by one of two classes made on this, DSP::HLE::DSPHLE and DSP::LLE::DSPLLE.
 * Which one is noted when it is made, and each call goes to it through a branch on that. One is
 * made by dsp_emu_create and destroyed by dsp_emu_destroy, which deletes it as what it is. */
typedef struct dsp_emulator
{
  bool is_lle;
  bool wii;
} dsp_emulator_t;

dsp_emulator_t* dsp_emu_create(Core::System& system, bool hle);
void dsp_emu_destroy(dsp_emulator_t* emulator);

bool dsp_emu_initialize(dsp_emulator_t* emulator, bool wii, bool dsp_thread);
void dsp_emu_shutdown(dsp_emulator_t* emulator);
void dsp_emu_do_state(dsp_emulator_t* emulator, PointerWrap& p);

void dsp_emu_write_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value);
void dsp_emu_write_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value);
u16 dsp_emu_read_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox);
u16 dsp_emu_read_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox);
u16 dsp_emu_read_control_register(dsp_emulator_t* emulator);
u16 dsp_emu_write_control_register(dsp_emulator_t* emulator, u16 value);
void dsp_emu_update(dsp_emulator_t* emulator, int cycles);
void dsp_emu_stop_sound_stream(dsp_emulator_t* emulator);
u32 dsp_emu_update_rate(dsp_emulator_t* emulator);
