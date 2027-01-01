/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "Common/PointerWrap.h"
#include "Core/IOS/USB/Emulated/Skylanders/SkylanderPortal.h"

void sky_portal_init(sky_portal_t *portal)
{
   memset(portal, 0, sizeof(*portal));
   portal->activated = true;
}

void sky_portal_deinit(sky_portal_t *portal)
{
   unsigned i;
   for (i = 0; i < SKY_MAX_FIGURES; i++)
      sky_figure_free(portal->slots[i].figure);
   memset(portal, 0, sizeof(*portal));
}

void sky_portal_activate(sky_portal_t *portal)
{
   unsigned i;

   /* already active, no change needs advertising */
   if (portal->activated)
      return;

   /* otherwise every figure on the portal is announced again */
   for (i = 0; i < SKY_MAX_FIGURES; i++)
   {
      sky_slot_t *s = &portal->slots[i];
      if (s->status & 1)
      {
         s->queued_status[0]    = SKY_STATUS_ADDED;
         s->queued_status[1]    = SKY_STATUS_READY;
         s->queued_status_count = 2;
      }
   }

   portal->activated = true;
}

void sky_portal_deactivate(sky_portal_t *portal)
{
   unsigned i;

   for (i = 0; i < SKY_MAX_FIGURES; i++)
   {
      sky_slot_t *s = &portal->slots[i];
      /* whether, at the end of the updates, there would be a figure on the portal */
      if (s->queued_status_count)
      {
         s->status              = s->queued_status[s->queued_status_count - 1];
         s->queued_status_count = 0;
      }
      s->status &= 1;
   }

   portal->activated = false;
}

bool sky_portal_is_activated(const sky_portal_t *portal)
{
   return portal->activated;
}

static void sky_set_color(sky_led_color_t *c, uint8_t red, uint8_t green, uint8_t blue)
{
   c->red   = red;
   c->green = green;
   c->blue  = blue;
}

void sky_portal_set_leds(sky_portal_t *portal, uint8_t side, uint8_t red, uint8_t green,
      uint8_t blue)
{
   switch (side)
   {
      case 0x00:
         sky_set_color(&portal->color_right, red, green, blue);
         break;
      case 0x01:
         sky_set_color(&portal->color_right, red, green, blue);
         sky_set_color(&portal->color_left, red, green, blue);
         break;
      case 0x02:
         sky_set_color(&portal->color_left, red, green, blue);
         break;
      case 0x03:
         sky_set_color(&portal->color_trap, red, green, blue);
         break;
      default:
         break;
   }
}

void sky_portal_do_registers(sky_portal_t *portal, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, portal->color_right);
   POINTER_WRAP_DO(p, portal->color_left);
   POINTER_WRAP_DO(p, portal->color_trap);
   POINTER_WRAP_DO(p, portal->interrupt_counter);
   pointer_wrap_do_bool(p, &portal->activated);
}

void sky_portal_get_status(sky_portal_t *portal, uint8_t *out)
{
   uint32_t status = 0;
   int i;

   for (i = SKY_MAX_FIGURES - 1; i >= 0; i--)
   {
      sky_slot_t *s = &portal->slots[i];
      if (s->queued_status_count)
      {
         s->status           = s->queued_status[0];
         s->queued_status[0] = s->queued_status[1];
         s->queued_status_count--;
      }
      status <<= 2;
      status  |= s->status;
   }

   memset(out, 0, 64);
   out[0] = 0x53;
   memcpy(out + 1, &status, sizeof(status));
   out[5] = portal->interrupt_counter++;
   out[6] = portal->activated ? 0x01 : 0x00;
}

static bool sky_portal_valid(uint8_t sky_num, uint8_t block)
{
   return sky_num < SKY_MAX_FIGURES && block < 64;
}

void sky_portal_query_block(const sky_portal_t *portal, uint8_t sky_num, uint8_t block,
      uint8_t *reply)
{
   const sky_slot_t *s;

   if (!sky_portal_valid(sky_num, block))
      return;

   s        = &portal->slots[sky_num];
   reply[0] = 'Q';
   reply[2] = block;
   if (s->status & SKY_STATUS_READY)
   {
      reply[1] = (uint8_t)(0x10 | sky_num);
      sky_figure_get_block(s->figure, block, reply + 3);
   }
   else
      reply[1] = 0x01;
}

void sky_portal_write_block(sky_portal_t *portal, uint8_t sky_num, uint8_t block,
      const uint8_t *src, uint8_t *reply)
{
   sky_slot_t *s;

   if (!sky_portal_valid(sky_num, block))
      return;

   s        = &portal->slots[sky_num];
   reply[0] = 'W';
   reply[2] = block;
   if (s->status & 1)
   {
      reply[1] = (uint8_t)(0x10 | sky_num);
      sky_figure_set_block(s->figure, block, src);
      sky_figure_save(s->figure);
   }
   else
      reply[1] = 0x01;
}
