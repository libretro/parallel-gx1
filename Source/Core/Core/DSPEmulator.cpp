// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSPEmulator.h"

#include "Core/HW/DSPHLE/DSPHLE.h"
#include "Core/HW/DSPLLE/DSPLLE.h"

static DSP::HLE::DSPHLE* dsp_emu_hle(dsp_emulator_t* emulator)
{
  return static_cast<DSP::HLE::DSPHLE*>(emulator);
}

static DSP::LLE::DSPLLE* dsp_emu_lle(dsp_emulator_t* emulator)
{
  return static_cast<DSP::LLE::DSPLLE*>(emulator);
}

dsp_emulator_t* dsp_emu_create(Core::System& system, bool hle)
{
  if (hle)
    return new DSP::HLE::DSPHLE(system);
  return new DSP::LLE::DSPLLE();
}

void dsp_emu_destroy(dsp_emulator_t* emulator)
{
  if (!emulator)
    return;
  if (emulator->is_lle)
    delete dsp_emu_lle(emulator);
  else
    delete dsp_emu_hle(emulator);
}

#define DSP_EMU_CALL(call)                                                                         \
  (emulator->is_lle ? dsp_emu_lle(emulator)->call : dsp_emu_hle(emulator)->call)

bool dsp_emu_initialize(dsp_emulator_t* emulator, bool wii, bool dsp_thread)
{
  return DSP_EMU_CALL(Initialize(wii, dsp_thread));
}

void dsp_emu_shutdown(dsp_emulator_t* emulator)
{
  DSP_EMU_CALL(Shutdown());
}

void dsp_emu_do_state(dsp_emulator_t* emulator, PointerWrap& p)
{
  DSP_EMU_CALL(DoState(p));
}

void dsp_emu_write_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value)
{
  DSP_EMU_CALL(DSP_WriteMailBoxHigh(cpu_mailbox, value));
}

void dsp_emu_write_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox, u16 value)
{
  DSP_EMU_CALL(DSP_WriteMailBoxLow(cpu_mailbox, value));
}

u16 dsp_emu_read_mailbox_high(dsp_emulator_t* emulator, bool cpu_mailbox)
{
  return DSP_EMU_CALL(DSP_ReadMailBoxHigh(cpu_mailbox));
}

u16 dsp_emu_read_mailbox_low(dsp_emulator_t* emulator, bool cpu_mailbox)
{
  return DSP_EMU_CALL(DSP_ReadMailBoxLow(cpu_mailbox));
}

u16 dsp_emu_read_control_register(dsp_emulator_t* emulator)
{
  return DSP_EMU_CALL(DSP_ReadControlRegister());
}

u16 dsp_emu_write_control_register(dsp_emulator_t* emulator, u16 value)
{
  return DSP_EMU_CALL(DSP_WriteControlRegister(value));
}

void dsp_emu_update(dsp_emulator_t* emulator, int cycles)
{
  DSP_EMU_CALL(DSP_Update(cycles));
}

void dsp_emu_stop_sound_stream(dsp_emulator_t* emulator)
{
  DSP_EMU_CALL(DSP_StopSoundStream());
}

u32 dsp_emu_update_rate(dsp_emulator_t* emulator)
{
  return DSP_EMU_CALL(DSP_UpdateRate());
}
