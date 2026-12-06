// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSPEmulator.h"

#include "Common/CommonTypes.h"

#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPLLE/DSPLLE.h"

static DSP::HLE::DSPHLE* dsp_emu_hle(dsp_emulator_t* emulator)
{
  return static_cast<DSP::HLE::DSPHLE*>(emulator);
}

/* the LLE holds its dsp_emulator_t first */
static dsp_lle_t* dsp_emu_lle(dsp_emulator_t* emulator)
{
  return reinterpret_cast<dsp_lle_t*>(emulator);
}

dsp_emulator_t* dsp_emu_create(Core::System& system, bool hle)
{
  if (hle)
    return new DSP::HLE::DSPHLE(system);
  return reinterpret_cast<dsp_emulator_t*>(dsp_lle_new());
}

void dsp_emu_destroy(dsp_emulator_t* emulator)
{
  if (!emulator)
    return;
  if (emulator->is_lle)
    dsp_lle_delete(dsp_emu_lle(emulator));
  else
    delete dsp_emu_hle(emulator);
}

/* the LLE's function, or the HLE's method */
#define DSP_EMU_CALL(lle_call, hle_call)                                                           \
  (emulator->is_lle ? lle_call : dsp_emu_hle(emulator)->hle_call)

bool dsp_emu_initialize(dsp_emulator_t* emulator, bool wii, bool dsp_thread)
{
  return DSP_EMU_CALL(dsp_lle_initialize(dsp_emu_lle(emulator), wii, dsp_thread),
                      Initialize(wii, dsp_thread));
}

void dsp_emu_shutdown(dsp_emulator_t* emulator)
{
  DSP_EMU_CALL(dsp_lle_shutdown(dsp_emu_lle(emulator)), Shutdown());
}

void dsp_emu_do_state(dsp_emulator_t* emulator, PointerWrap& p)
{
  DSP_EMU_CALL(dsp_lle_do_state(dsp_emu_lle(emulator), p), DoState(p));
}

void dsp_emu_write_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value)
{
  DSP_EMU_CALL(dsp_lle_write_mailbox_high(dsp_emu_lle(emulator), cpu_mailbox, value),
               DSP_WriteMailBoxHigh(cpu_mailbox, value));
}

void dsp_emu_write_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value)
{
  DSP_EMU_CALL(dsp_lle_write_mailbox_low(dsp_emu_lle(emulator), cpu_mailbox, value),
               DSP_WriteMailBoxLow(cpu_mailbox, value));
}

u16 dsp_emu_read_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox)
{
  return DSP_EMU_CALL(dsp_lle_read_mailbox_high(dsp_emu_lle(emulator), cpu_mailbox),
                      DSP_ReadMailBoxHigh(cpu_mailbox));
}

u16 dsp_emu_read_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox)
{
  return DSP_EMU_CALL(dsp_lle_read_mailbox_low(dsp_emu_lle(emulator), cpu_mailbox),
                      DSP_ReadMailBoxLow(cpu_mailbox));
}

u16 dsp_emu_read_control_register(dsp_emulator_t* emulator)
{
  return DSP_EMU_CALL(dsp_lle_read_control_register(dsp_emu_lle(emulator)),
                      DSP_ReadControlRegister());
}

u16 dsp_emu_write_control_register(dsp_emulator_t* emulator, u16 value)
{
  return DSP_EMU_CALL(dsp_lle_write_control_register(dsp_emu_lle(emulator), value),
                      DSP_WriteControlRegister(value));
}

void dsp_emu_update(dsp_emulator_t* emulator, int cycles)
{
  DSP_EMU_CALL(dsp_lle_update(dsp_emu_lle(emulator), cycles), DSP_Update(cycles));
}

void dsp_emu_stop_sound_stream(dsp_emulator_t* emulator)
{
  DSP_EMU_CALL(dsp_lle_stop_sound_stream(dsp_emu_lle(emulator)), DSP_StopSoundStream());
}

u32 dsp_emu_update_rate(dsp_emulator_t* emulator)
{
  return DSP_EMU_CALL(DSP_LLE_UPDATE_RATE, DSP_UpdateRate());
}
