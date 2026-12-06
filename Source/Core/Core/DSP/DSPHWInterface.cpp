// Copyright 2008 Dolphin Emulator Project
// Copyright 2004 Duddie & Tratax
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPCore.h"

#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemoryUtil.h"

#include "Core/DSP/DSPAccelerator.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"

namespace DSP
{
void SDSP::InitializeIFX()
{
  memset(m_ifx_regs, 0, sizeof(m_ifx_regs));

  retro_atomic_store_release_int(GetMailbox(Mailbox::CPU), 0);
  retro_atomic_store_release_int(GetMailbox(Mailbox::DSP), 0);
}

u32 SDSP::PeekMailbox(Mailbox mailbox) const
{
  return static_cast<u32>(retro_atomic_load_acquire_int(GetMailbox(mailbox)));
}

u16 SDSP::ReadMailboxLow(Mailbox mailbox)
{
  const u32 value = static_cast<u32>(retro_atomic_load_acquire_int(GetMailbox(mailbox)));
  retro_atomic_store_release_int(GetMailbox(mailbox), static_cast<int>(value & ~0x80000000));

#if defined(_DEBUG) || defined(DEBUGFAST)
  const char* const type = mailbox == Mailbox::DSP ? "DSP" : "CPU";
  DEBUG_LOG(DSP_MAIL, "%s(RM) B:%d M:%#010x (pc=%#06x)", type, static_cast<int>(mailbox),
            static_cast<unsigned>(PeekMailbox(mailbox)), static_cast<unsigned>(pc));
#endif

  return static_cast<u16>(value);
}

u16 SDSP::ReadMailboxHigh(Mailbox mailbox)
{
  // TODO: mask away the top bit?
  return static_cast<u16>(PeekMailbox(mailbox) >> 16);
}

void SDSP::WriteMailboxLow(Mailbox mailbox, u16 value)
{
  const u32 old_value = static_cast<u32>(retro_atomic_load_acquire_int(GetMailbox(mailbox)));
  const u32 new_value = (old_value & ~0xffff) | value;

  retro_atomic_store_release_int(GetMailbox(mailbox), static_cast<int>(new_value | 0x80000000));

#if defined(_DEBUG) || defined(DEBUGFAST)
  const char* const type = mailbox == Mailbox::DSP ? "DSP" : "CPU";
  DEBUG_LOG(DSP_MAIL, "%s(WM) B:%d M:%#010x (pc=%#06x)", type, static_cast<int>(mailbox),
            static_cast<unsigned>(PeekMailbox(mailbox)), static_cast<unsigned>(pc));
#endif
}

void SDSP::WriteMailboxHigh(Mailbox mailbox, u16 value)
{
  const u32 old_value = static_cast<u32>(retro_atomic_load_acquire_int(GetMailbox(mailbox)));
  const u32 new_value = (old_value & 0xffff) | (value << 16);

  retro_atomic_store_release_int(GetMailbox(mailbox), static_cast<int>(new_value & ~0x80000000));
}

void SDSP::WriteIFX(u32 address, u16 value)
{
  m_dsp_core.LogIFXWrite(address, value);

  switch (address & 0xff)
  {
  case DSP_DIRQ:
    if ((value & 1) != 0)
    {
      Host::InterruptRequest();
    }
    else if (value != 0)
    {
      // The homebrew libasnd uCode frequently writes 0 to DIRQ with a comment
      // saying "clear the interrupt" - we don't need to log in this case.
      WARN_LOG(DSPLLE, "Unknown Interrupt Request pc=%#06x (%#06x)", (unsigned)pc, (unsigned)value);
    }
    break;

  case DSP_DMBH:
    WriteMailboxHigh(Mailbox::DSP, value);
    break;

  case DSP_DMBL:
    WriteMailboxLow(Mailbox::DSP, value);
    break;

  case DSP_CMBH:
    WriteMailboxHigh(Mailbox::CPU, value);
    break;

  case DSP_CMBL:
    WriteMailboxLow(Mailbox::CPU, value);
    break;

  case DSP_DSBL:
    m_ifx_regs[DSP_DSBL] = value;
    m_ifx_regs[DSP_DSCR] |= 4;  // Doesn't really matter since we do DMA instantly
    if (!m_ifx_regs[DSP_AMDM])
      DoDMA();
    else
      NOTICE_LOG(DSPLLE, "Masked DMA skipped");
    m_ifx_regs[DSP_DSCR] &= ~4;
    m_ifx_regs[DSP_DSBL] = 0;
    break;

  case DSP_DSPA:
  case DSP_DSMAH:
  case DSP_DSMAL:
  case DSP_DSCR:
    m_ifx_regs[address & 0xFF] = value;
    break;

  case DSP_ACSAH:
    dsp_accel_set_start_address(&m_accelerator,
                                value << 16 | static_cast<u16>(m_accelerator.start_address));
    break;
  case DSP_ACSAL:
    dsp_accel_set_start_address(&m_accelerator,
                                static_cast<u16>(m_accelerator.start_address >> 16) << 16 | value);
    break;
  case DSP_ACEAH:
    dsp_accel_set_end_address(&m_accelerator,
                              value << 16 | static_cast<u16>(m_accelerator.end_address));
    break;
  case DSP_ACEAL:
    dsp_accel_set_end_address(&m_accelerator,
                              static_cast<u16>(m_accelerator.end_address >> 16) << 16 | value);
    break;
  case DSP_ACCAH:
    dsp_accel_set_current_address(&m_accelerator,
                                  value << 16 | static_cast<u16>(m_accelerator.current_address));
    break;
  case DSP_ACCAL:
    dsp_accel_set_current_address(
        &m_accelerator, static_cast<u16>(m_accelerator.current_address >> 16) << 16 | value);
    break;
  case DSP_FORMAT:
    m_accelerator.sample_format = value;
    break;
  case DSP_GAIN:
    m_accelerator.gain = value;
    break;
  case DSP_YN1:
    m_accelerator.yn1 = value;
    break;
  case DSP_YN2:
    dsp_accel_set_yn2(&m_accelerator, value);
    break;
  case DSP_PRED_SCALE:
    dsp_accel_set_pred_scale(&m_accelerator, value);
    break;
  case DSP_ACDRAW:  // Raw accelerator write
    dsp_accel_write_raw(&m_accelerator, value);
    break;
  case DSP_ACIN:
    m_accelerator.input = value;
    break;

  default:
    if ((address & 0xff) >= 0xa0)
    {
      const u32 index = (address & 0xFF) - 0xa0;
      const auto& label = pdlabels[index];

      if (label.name && label.description)
      {
        DEBUG_LOG(DSPLLE, "%04x MW %s (%04x)", (unsigned)pc, label.name, (unsigned)value);
      }
      else
      {
        ERROR_LOG(DSPLLE, "%04x MW %04x (%04x)", (unsigned)pc, address, (unsigned)value);
      }
    }
    else
    {
      ERROR_LOG(DSPLLE, "%04x MW %04x (%04x)", (unsigned)pc, address, (unsigned)value);
    }
    m_ifx_regs[address & 0xFF] = value;
    break;
  }
}

u16 SDSP::ReadIFXImpl(u16 address)
{
  switch (address & 0xff)
  {
  case DSP_DMBH:
    return ReadMailboxHigh(Mailbox::DSP);

  case DSP_DMBL:
    return ReadMailboxLow(Mailbox::DSP);

  case DSP_CMBH:
    return ReadMailboxHigh(Mailbox::CPU);

  case DSP_CMBL:
    return ReadMailboxLow(Mailbox::CPU);

  case DSP_DSCR:
    return m_ifx_regs[address & 0xFF];

  case DSP_ACSAH:
    return static_cast<u16>(m_accelerator.start_address >> 16);
  case DSP_ACSAL:
    return static_cast<u16>(m_accelerator.start_address);
  case DSP_ACEAH:
    return static_cast<u16>(m_accelerator.end_address >> 16);
  case DSP_ACEAL:
    return static_cast<u16>(m_accelerator.end_address);
  case DSP_ACCAH:
    return static_cast<u16>(m_accelerator.current_address >> 16);
  case DSP_ACCAL:
    return static_cast<u16>(m_accelerator.current_address);
  case DSP_FORMAT:
    return m_accelerator.sample_format;
  case DSP_GAIN:
    return m_accelerator.gain;
  case DSP_YN1:
    return m_accelerator.yn1;
  case DSP_YN2:
    return m_accelerator.yn2;
  case DSP_PRED_SCALE:
    return m_accelerator.pred_scale;
  case DSP_ACDSAMP:  // Processed sample accelerator read
    return dsp_accel_read_sample(&m_accelerator,
                                 reinterpret_cast<s16*>(&m_ifx_regs[DSP_COEF_A1_0]));
  case DSP_ACDRAW:  // Raw accelerator read
    return dsp_accel_read_raw(&m_accelerator);
  case DSP_ACIN:
    return m_accelerator.input;

  default:
  {
    const u16 ifx_reg = m_ifx_regs[address & 0xFF];

    if ((address & 0xff) >= 0xa0)
    {
      const u32 index = (address & 0xFF) - 0xa0;
      const auto& label = pdlabels[index];

      if (label.name && label.description)
      {
        DEBUG_LOG(DSPLLE, "%04x MR %s (%04x)", (unsigned)pc, label.name, (unsigned)ifx_reg);
      }
      else
      {
        ERROR_LOG(DSPLLE, "%04x MR %04x (%04x)", (unsigned)pc, (unsigned)address,
                  (unsigned)ifx_reg);
      }
    }
    else
    {
      ERROR_LOG(DSPLLE, "%04x MR %04x (%04x)", (unsigned)pc, (unsigned)address, (unsigned)ifx_reg);
    }
    return ifx_reg;
  }
  }
}

u16 SDSP::ReadIFX(u16 address)
{
  const u16 retval = ReadIFXImpl(address);
  m_dsp_core.LogIFXRead(address, retval);
  return retval;
}

/* A DMA's bytes into or out of a DSP memory of words (a power of two) from the word at
 * dsp_addr / 2, wrapping at its end as the DSP's own accesses do (they mask the address), instead
 * of past it. */
static void dsp_dma_to_dsp(u16* mem, u32 words, u16 dsp_addr, u32 addr, u32 size)
{
  u32 word = (u32)(dsp_addr / 2) & (words - 1);
  while (size)
  {
    const u32 room = (words - word) * 2;
    const u32 n = size < room ? size : room;
    Host::DMAToDSP(mem + word, addr, n);
    addr += n;
    size -= n;
    word = 0;
  }
}

static void dsp_dma_from_dsp(const u16* mem, u32 words, u16 dsp_addr, u32 addr, u32 size)
{
  u32 word = (u32)(dsp_addr / 2) & (words - 1);
  while (size)
  {
    const u32 room = (words - word) * 2;
    const u32 n = size < room ? size : room;
    Host::DMAFromDSP(mem + word, addr, n);
    addr += n;
    size -= n;
    word = 0;
  }
}

/* The DMA's bytes in the DSP memory, for the capture; NULL when they wrapped. */
static const u8* dsp_dma_data(const u16* mem, u32 words, u16 dsp_addr, u32 size)
{
  if ((u32)dsp_addr + size > words * 2)
    return NULL;
  return (const u8*)mem + dsp_addr;
}

const u8* SDSP::IDMAIn(u16 dsp_addr, u32 addr, u32 size)
{
  common_unwrite_protect_memory(iram, DSP_IRAM_BYTE_SIZE, false);
  dsp_dma_to_dsp(iram, DSP_IRAM_SIZE, dsp_addr, addr, size);
  common_write_protect_memory(iram, DSP_IRAM_BYTE_SIZE, false);

  Host::CodeLoaded(m_dsp_core, addr, size);
  NOTICE_LOG(DSPLLE, "*** Copy new UCode from %#010x to %#06x (crc: %#08x)", addr,
             (unsigned)dsp_addr, m_iram_crc);

  return dsp_dma_data(iram, DSP_IRAM_SIZE, dsp_addr, size);
}

const u8* SDSP::IDMAOut(u16 dsp_addr, u32 addr, u32 size)
{
  ERROR_LOG(DSPLLE, "*** idma_out IRAM_DSP (%#06x) -> RAM (%#010x) : size (%#010x)",
            (unsigned)(dsp_addr / 2), addr, size);
  return nullptr;
}

// TODO: These should eat clock cycles.
const u8* SDSP::DDMAIn(u16 dsp_addr, u32 addr, u32 size)
{
  dsp_dma_to_dsp(dram, DSP_DRAM_SIZE, dsp_addr, addr, size);
  DEBUG_LOG(DSPLLE, "*** ddma_in RAM (%#010x) -> DRAM_DSP (%#06x) : size (%#010x)", addr,
            (unsigned)(dsp_addr / 2), size);

  return dsp_dma_data(dram, DSP_DRAM_SIZE, dsp_addr, size);
}

const u8* SDSP::DDMAOut(u16 dsp_addr, u32 addr, u32 size)
{
  dsp_dma_from_dsp(dram, DSP_DRAM_SIZE, dsp_addr, addr, size);
  DEBUG_LOG(DSPLLE, "*** ddma_out DRAM_DSP (%#06x) -> RAM (%#010x) : size (%#010x)",
            (unsigned)(dsp_addr / 2), addr, size);

  return dsp_dma_data(dram, DSP_DRAM_SIZE, dsp_addr, size);
}

void SDSP::DoDMA()
{
  const u32 addr = (m_ifx_regs[DSP_DSMAH] << 16) | m_ifx_regs[DSP_DSMAL];
  const u16 ctl = m_ifx_regs[DSP_DSCR];
  const u16 dsp_addr = m_ifx_regs[DSP_DSPA] * 2;
  const u16 len = m_ifx_regs[DSP_DSBL];

  /* larger than any DSP memory: a broken microcode's, skipped (it used to end the process) */
  if (len > 0x4000)
  {
    ERROR_LOG(DSPLLE,
              "DMA ERROR: PC: %04x, Control: %04x, Address: %08x, DSP Address: %04x, "
              "Size: %04x, skipped",
              (unsigned)pc, (unsigned)ctl, addr, (unsigned)dsp_addr, (unsigned)len);
    return;
  }
#if defined(_DEBUG) || defined(DEBUGFAST)
  DEBUG_LOG(DSPLLE, "DMA pc: %04x, Control: %04x, Address: %08x, DSP Address: %04x, Size: %04x",
            static_cast<unsigned>(pc), static_cast<unsigned>(ctl), static_cast<unsigned>(addr),
            static_cast<unsigned>(dsp_addr), static_cast<unsigned>(len));
#endif

  const u8* copied_data_ptr = nullptr;
  switch (ctl & 0x3)
  {
  case (DSP_CR_DMEM | DSP_CR_TO_CPU):
    copied_data_ptr = DDMAOut(dsp_addr, addr, len);
    break;

  case (DSP_CR_DMEM | DSP_CR_FROM_CPU):
    copied_data_ptr = DDMAIn(dsp_addr, addr, len);
    break;

  case (DSP_CR_IMEM | DSP_CR_TO_CPU):
    copied_data_ptr = IDMAOut(dsp_addr, addr, len);
    break;

  case (DSP_CR_IMEM | DSP_CR_FROM_CPU):
    copied_data_ptr = IDMAIn(dsp_addr, addr, len);
    break;
  }

  if (copied_data_ptr)
    m_dsp_core.LogDMA(ctl, addr, dsp_addr, len, copied_data_ptr);
}
}  // namespace DSP
