/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DSPHLE/DSPHLE.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"

dsp_hle_t *dsp_hle_new(void *system, dsp_interface_t *dspi)
{
   dsp_hle_t *hle = (dsp_hle_t*)calloc(1, sizeof(*hle));
   if (!hle)
      return NULL;
   hle->base.is_lle      = false;
   hle->base.wii         = false;
   hle->system           = system;
   hle->ucode_slot_size  = dsp_ucode_storage_size();
   /* as aligned as any ucode needs, as operator new aligns */
   hle->ucode_storage    = (uint8_t*)malloc(2 * hle->ucode_slot_size);
   if (!hle->ucode_storage)
   {
      free(hle);
      return NULL;
   }
   dsp_mail_init(&hle->mail_handler, dspi);
   return hle;
}

void dsp_hle_delete(dsp_hle_t *hle)
{
   if (!hle)
      return;
   dsp_hle_destroy_ucode(&hle->ucode);
   dsp_hle_destroy_ucode(&hle->last_ucode);
   free(hle->ucode_storage);
   dsp_mail_deinit(&hle->mail_handler);
   free(hle);
}

dsp_ucode_t *dsp_hle_build_ucode(dsp_hle_t *hle, uint32_t crc)
{
   uint8_t *slot = hle->ucode_storage;
   if ((uint8_t*)hle->ucode == slot || (uint8_t*)hle->last_ucode == slot)
      slot += hle->ucode_slot_size;
   return dsp_ucode_build(slot, crc, hle, hle->base.wii);
}

void dsp_hle_destroy_ucode(dsp_ucode_t **ucode)
{
   if (*ucode)
      dsp_ucode_destroy(*ucode);
   *ucode = NULL;
}

bool dsp_hle_initialize(dsp_hle_t *hle, bool is_wii, bool dsp_thread)
{
   (void)dsp_thread;
   hle->base.wii = is_wii;
   dsp_hle_destroy_ucode(&hle->ucode);
   dsp_hle_destroy_ucode(&hle->last_ucode);

   dsp_hle_set_ucode(hle, UCODE_ROM);

   hle->dsp_control = DSP_HLE_CONTROL_HALT | DSP_HLE_CONTROL_INIT;
   dsp_mail_set_halted(&hle->mail_handler, true);

   hle->dsp_state.cpu_mailbox = 0;
   hle->dsp_state.dsp_mailbox = 0;

   return true;
}

void dsp_hle_shutdown(dsp_hle_t *hle)
{
   dsp_hle_destroy_ucode(&hle->ucode);
}

void dsp_hle_update(dsp_hle_t *hle, int cycles)
{
   (void)cycles;
   if (hle->ucode)
      dsp_ucode_update(hle->ucode);
}

uint32_t dsp_hle_update_rate(dsp_hle_t *hle)
{
   return dsp_hle_host_ticks_per_second(hle->system) / 1000;
}

static void dsp_hle_send_mail_to_dsp(dsp_hle_t *hle, uint32_t mail)
{
   if (hle->ucode)
   {
      if (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
         common_log(COMMON_LOG_LDEBUG, COMMON_LOG_DSP_MAIL, __FILE__, __LINE__,
               "CPU writes %#010x", (unsigned)mail);
      dsp_ucode_handle_mail(hle->ucode, mail);
   }
}

void dsp_hle_set_ucode(dsp_hle_t *hle, uint32_t crc)
{
   dsp_mail_clear_pending(&hle->mail_handler);
   dsp_hle_destroy_ucode(&hle->ucode);
   hle->ucode = dsp_hle_build_ucode(hle, crc);
   dsp_ucode_initialize(hle->ucode);
}

void dsp_hle_swap_ucode(dsp_hle_t *hle, uint32_t crc)
{
   dsp_mail_clear_pending(&hle->mail_handler);

   if (hle->last_ucode && dsp_ucode_crc(hle->last_ucode) == crc)
   {
      dsp_hle_destroy_ucode(&hle->ucode);
      hle->ucode      = hle->last_ucode;
      hle->last_ucode = NULL;
   }
   else
   {
      if (!hle->last_ucode)
      {
         hle->last_ucode = hle->ucode;
         hle->ucode      = NULL;
      }
      dsp_hle_destroy_ucode(&hle->ucode);
      hle->ucode = dsp_hle_build_ucode(hle, crc);
      dsp_ucode_initialize(hle->ucode);
   }
}

/* Mailbox functions */
uint16_t dsp_hle_read_mailbox_high(dsp_hle_t *hle, bool cpu_mailbox)
{
   if (cpu_mailbox)
      return (uint16_t)((hle->dsp_state.cpu_mailbox >> 16) & 0xFFFF);
   return dsp_mail_read_high(&hle->mail_handler);
}

uint16_t dsp_hle_read_mailbox_low(dsp_hle_t *hle, bool cpu_mailbox)
{
   if (cpu_mailbox)
      return (uint16_t)(hle->dsp_state.cpu_mailbox & 0xFFFF);
   return dsp_mail_read_low(&hle->mail_handler);
}

void dsp_hle_write_mailbox_high(dsp_hle_t *hle, bool cpu_mailbox, uint16_t value)
{
   if (cpu_mailbox)
      hle->dsp_state.cpu_mailbox = (hle->dsp_state.cpu_mailbox & 0xFFFF)
         | ((uint32_t)value << 16);
   else
      dsp_hle_host_alert_dsp_mailbox_write(value);
}

void dsp_hle_write_mailbox_low(dsp_hle_t *hle, bool cpu_mailbox, uint16_t value)
{
   if (cpu_mailbox)
   {
      hle->dsp_state.cpu_mailbox = (hle->dsp_state.cpu_mailbox & 0xFFFF0000) | value;
      dsp_hle_send_mail_to_dsp(hle, hle->dsp_state.cpu_mailbox);
      /* Mail sent so clear MSB to show that it is progressed */
      hle->dsp_state.cpu_mailbox &= 0x7FFFFFFF;
   }
   else
      dsp_hle_host_alert_dsp_mailbox_write(value);
}

/* Other DSP functions */
uint16_t dsp_hle_write_control_register(dsp_hle_t *hle, uint16_t value)
{
   uint16_t temp = value;

   if ((hle->dsp_control ^ temp) & DSP_HLE_CONTROL_HALT)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_DSPHLE, __FILE__, __LINE__,
            "DSP_CONTROL halt bit changed: %04x -> %04x", (unsigned)hle->dsp_control,
            (unsigned)value);
      dsp_mail_set_halted(&hle->mail_handler, (temp & DSP_HLE_CONTROL_HALT) != 0);
   }

   if (temp & DSP_HLE_CONTROL_RESET)
   {
      dsp_hle_set_ucode(hle, UCODE_ROM);
      temp &= (uint16_t)~DSP_HLE_CONTROL_RESET;
   }

   /* init - unclear if writing DSPInitCode does something. Clearing DSPInit immediately sets
    * DSPInitCode, which gets unset a bit later... */
   if ((hle->dsp_control & DSP_HLE_CONTROL_INIT) && !(temp & DSP_HLE_CONTROL_INIT))
   {
      /* Copy 1024(?) bytes of uCode from main memory 0x81000000 (or is it ARAM 00000000?)
       * to IMEM 0000 and jump to that code
       * TODO: Determine exactly how this initialization works
       * We could hash the input data, but this is only used for initialization purposes on
       * licensed games and by devkitpro, so there's no real point in doing so.
       * Datel has similar logic to retail games, but they clear bit 0x80 (DSP) instead of bit
       * 0x800 (DSPInit) so they end up not using the init uCode. */
      dsp_hle_set_ucode(hle, UCODE_INIT_AUDIO_SYSTEM);
      temp |= DSP_HLE_CONTROL_INIT_CODE;
      /* Number obtained from real hardware on a Wii, but it's not perfectly consistent */
      hle->control_reg_init_code_clear_time = dsp_hle_host_fake_time_base(hle->system) + 130;
   }

   hle->dsp_control = temp;
   return hle->dsp_control;
}

uint16_t dsp_hle_read_control_register(dsp_hle_t *hle)
{
   if (hle->dsp_control & DSP_HLE_CONTROL_INIT_CODE)
   {
      if (dsp_hle_host_fake_time_base(hle->system) >= hle->control_reg_init_code_clear_time)
         hle->dsp_control &= (uint16_t)~DSP_HLE_CONTROL_INIT_CODE;
      else
         dsp_hle_host_force_exception_check(hle->system, 50); /* Keep checking */
   }
   return hle->dsp_control;
}
