// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/DSPHLE/MailHandler.h"

#include "Common/ChunkFile.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/HW/DSP.h"

void dsp_mail_init(dsp_mail_handler_t* mh, dsp_interface_t* dsp)
{
  dsp_pending_mails_init(&mh->pending_mails, 64);
  mh->last_mail = 0;
  mh->halted = false;
  mh->dsp = dsp;
}

void dsp_mail_deinit(dsp_mail_handler_t* mh)
{
  dsp_pending_mails_free(&mh->pending_mails);
}

void dsp_mail_push(dsp_mail_handler_t* mh, u32 mail, bool interrupt, int cycles_into_future)
{
  dsp_pending_mail_t pending;
  pending.mail = mail;
  pending.interrupt = false;
  if (interrupt)
  {
    if (dsp_pending_mails_empty(&mh->pending_mails))
      dspi_generate_interrupt_from_emu(mh->dsp, DSP::INT_DSP, cycles_into_future);
    else
      dsp_pending_mails_front(&mh->pending_mails)->interrupt = true;
  }
  dsp_pending_mails_push_back_growing(&mh->pending_mails, &pending);
  DEBUG_LOG(DSP_MAIL, "DSP writes %#010x", mail);
}

u16 dsp_mail_read_high(dsp_mail_handler_t* mh)
{
  /* check if we have a mail for the CPU core */
  if (!mh->halted && !dsp_pending_mails_empty(&mh->pending_mails))
    mh->last_mail = dsp_pending_mails_front(&mh->pending_mails)->mail;
  return (u16)(mh->last_mail >> 0x10);
}

u16 dsp_mail_read_low(dsp_mail_handler_t* mh)
{
  /* check if we have a mail for the CPU core */
  if (!mh->halted && !dsp_pending_mails_empty(&mh->pending_mails))
  {
    const dsp_pending_mail_t* const front = dsp_pending_mails_front(&mh->pending_mails);
    const bool generate_interrupt = front->interrupt;
    mh->last_mail = front->mail;

    dsp_pending_mails_pop_front(&mh->pending_mails);

    if (generate_interrupt)
      dspi_generate_interrupt_from_emu(mh->dsp, DSP::INT_DSP, 0);
  }
  /* Clear the top bit of the high mail word after the mail has been read. The remaining bits read
   * back the same as the previous mail, until new mail sent. (The CPU reads the high word first,
   * and then the low word; since this function returns the low word, this means that the next read
   * of the high word will have the top bit cleared.) */
  mh->last_mail &= ~0x80000000u;
  return (u16)(mh->last_mail & 0xffff);
}

void dsp_mail_do_state(dsp_mail_handler_t* mh, PointerWrap& p)
{
  /* As a std::deque of pairs was: the count, then each mail and its interrupt flag. */
  u32 size = (u32)dsp_pending_mails_count(&mh->pending_mails);
  u32 i;
  p.Do(size);
  if (p.IsReadMode())
  {
    dsp_pending_mails_clear(&mh->pending_mails);
    for (i = 0; i < size; i++)
    {
      dsp_pending_mail_t pending;
      pending.mail = 0;
      pending.interrupt = false;
      p.Do(pending.mail);
      p.Do(pending.interrupt);
      dsp_pending_mails_push_back_growing(&mh->pending_mails, &pending);
    }
  }
  else
  {
    for (i = 0; i < size; i++)
    {
      dsp_pending_mail_t* const pending = dsp_pending_mails_at(&mh->pending_mails, i);
      p.Do(pending->mail);
      p.Do(pending->interrupt);
    }
  }
  p.Do(mh->last_mail);
  p.Do(mh->halted);
}
