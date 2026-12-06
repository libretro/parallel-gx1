/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DSPHLE/MailHandler.h"

#include "Common/Logging/LogC.h"
#include "Core/HW/DSPInterface.h"

void dsp_mail_init(dsp_mail_handler_t *mh, dsp_interface_t *dsp)
{
   dsp_pending_mails_init(&mh->pending_mails, 64);
   mh->last_mail = 0;
   mh->halted    = false;
   mh->dsp       = dsp;
}

void dsp_mail_deinit(dsp_mail_handler_t *mh)
{
   dsp_pending_mails_free(&mh->pending_mails);
}

void dsp_mail_push(dsp_mail_handler_t *mh, uint32_t mail, bool interrupt, int cycles_into_future)
{
   dsp_pending_mail_t pending;
   pending.mail      = mail;
   pending.interrupt = false;
   if (interrupt)
   {
      if (dsp_pending_mails_empty(&mh->pending_mails))
         dspi_generate_interrupt_from_emu(mh->dsp, DSP_INT_DSP, cycles_into_future);
      else
         dsp_pending_mails_front(&mh->pending_mails)->interrupt = true;
   }
   dsp_pending_mails_push_back_growing(&mh->pending_mails, &pending);
   if (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSP_MAIL, __FILE__, __LINE__,
            "DSP writes %#010x", (unsigned)mail);
}

uint16_t dsp_mail_read_high(dsp_mail_handler_t *mh)
{
   /* check if we have a mail for the CPU core */
   if (!mh->halted && !dsp_pending_mails_empty(&mh->pending_mails))
      mh->last_mail = dsp_pending_mails_front(&mh->pending_mails)->mail;
   return (uint16_t)(mh->last_mail >> 0x10);
}

uint16_t dsp_mail_read_low(dsp_mail_handler_t *mh)
{
   /* check if we have a mail for the CPU core */
   if (!mh->halted && !dsp_pending_mails_empty(&mh->pending_mails))
   {
      const dsp_pending_mail_t *front = dsp_pending_mails_front(&mh->pending_mails);
      const bool generate_interrupt   = front->interrupt;
      mh->last_mail                   = front->mail;

      dsp_pending_mails_pop_front(&mh->pending_mails);

      if (generate_interrupt)
         dspi_generate_interrupt_from_emu(mh->dsp, DSP_INT_DSP, 0);
   }
   /* Clear the top bit of the high mail word after the mail has been read. The remaining bits
    * read back the same as the previous mail, until new mail sent. (The CPU reads the high word
    * first, and then the low word; since this function returns the low word, this means that the
    * next read of the high word will have the top bit cleared.) */
   mh->last_mail &= ~0x80000000u;
   return (uint16_t)(mh->last_mail & 0xffff);
}
