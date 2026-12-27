/* Mednafen - Multi-system Emulator
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */


#include <string.h>

#include "../mednafen.h"
#include "input.h"

#define PORTS 5

enum
{
   PCEINPUT_NONE = 0,
   PCEINPUT_GAMEPAD,
   PCEINPUT_MOUSE,
   PCEINPUT_TSUSHINKB
};

typedef struct
{
   uint16_t buttons;
   bool AVPad6Which;            /* Whether it is the turn of the other four */
} gamepad_t;

typedef struct
{
   int64_t mouse_last_meow;
   int32_t mouse_x, mouse_y;
   uint16_t mouse_shifter;
   uint8_t pce_mouse_button;
   uint8_t mouse_index;         /* Only in the states */
   uint8_t mouse_part[2];       /* Of a step for x and y, in 8ths */
} mouse_t;

typedef struct
{
   uint32_t TsuKBIndex;
   uint8_t TsuKBState[16];
   uint8_t TsuKBLatch[16 + 2 + 1];
   bool last_capslock;
} keyboard_t;

typedef struct
{
   union
   {
      gamepad_t pad;
      mouse_t mouse;
      keyboard_t kb;
   } u;
   const uint8_t *data;
   uint8_t type;
   bool SEL, CLR;
} port_t;

static port_t ports[PORTS];
static bool SEL, CLR;
static uint8_t read_index;

static void power_port(port_t *port)
{
   memset(&port->u, 0, sizeof(port->u));
   port->SEL = false;
   port->CLR = false;
}

void PCEINPUT_SetInput(unsigned i, const char *type, const uint8_t *ptr)
{
   port_t *port = &ports[i];

   if (!strcmp(type, "gamepad"))
      port->type = PCEINPUT_GAMEPAD;
   else if (!strcmp(type, "mouse"))
      port->type = PCEINPUT_MOUSE;
   else if (!strcmp(type, "tsushinkb"))
      port->type = PCEINPUT_TSUSHINKB;
   else
      port->type = PCEINPUT_NONE;

   port->data    = ptr;
   power_port(port);
}

void PCEINPUT_Power(void)
{
   unsigned i;

   read_index = 0;
   SEL        = false;
   CLR        = false;

   for (i = 0; i < PORTS; i++)
      power_port(&ports[i]);
}

/* It comes in 8ths of a step. What is not a whole one is kept for the next. */
static int32_t add_motion(uint8_t *part, const uint8_t *data)
{
   const int32_t sum  = (int16_t)MDFN_de16lsb(data) + *part;
   const int32_t rest = sum & 7;

   *part = (uint8_t)rest;
   return (sum - rest) / 8;
}

void INPUT_Frame(bool start_frame)
{
   unsigned i;

   for (i = 0; i < PORTS; i++)
   {
      port_t *port        = &ports[i];
      const uint8_t *data = port->data;

      switch (port->type)
      {
         case PCEINPUT_GAMEPAD:
            port->u.pad.buttons = MDFN_de16lsb(data);
            break;

         case PCEINPUT_MOUSE:
            if (start_frame)
            {
               port->u.mouse.mouse_x         += add_motion(
                     &port->u.mouse.mouse_part[0], data);
               port->u.mouse.mouse_y         += add_motion(
                     &port->u.mouse.mouse_part[1], data + 2);
               port->u.mouse.pce_mouse_button = data[4];
            }
            break;

         case PCEINPUT_TSUSHINKB:
            {
               /* Caps lock is a switch: it changes when it is pressed */
               keyboard_t *kb         = &port->u.kb;
               const bool now         = (data[0xE] & 0x10) != 0;
               const uint8_t capslock = (kb->TsuKBState[0xE] & 0x10)
                  ^ ((now && !kb->last_capslock) ? 0x10 : 0);

               memcpy(kb->TsuKBState, data, 16);
               kb->TsuKBState[0xE]    = (data[0xE] & ~0x10) | capslock;
               kb->last_capslock      = now;
            }
            break;
      }
   }
}

void INPUT_AdjustTS(int32_t delta_timestamp)
{
   unsigned i;

   for (i = 0; i < PORTS; i++)
      if (ports[i].type == PCEINPUT_MOUSE)
         ports[i].u.mouse.mouse_last_meow += delta_timestamp;
}

static unsigned read_port(const port_t *port)
{
   switch (port->type)
   {
      case PCEINPUT_GAMEPAD:
         {
            const unsigned buttons = port->u.pad.buttons;

            if (port->u.pad.AVPad6Which && (buttons & 0x1000))
               return port->SEL ? 0 : (~(buttons >> 8) & 0xF);
            return ~(buttons >> (port->SEL ? 4 : 0)) & 0xF;
         }

      case PCEINPUT_MOUSE:
         if (port->SEL)
            return port->u.mouse.mouse_shifter & 0xF;
         return ~port->u.mouse.pce_mouse_button & 0xF;

      case PCEINPUT_TSUSHINKB:
         return (port->u.kb.TsuKBLatch[port->u.kb.TsuKBIndex]
               >> (port->SEL ? 4 : 0)) & 0xF;
   }

   return 0xF;
}

/* Takes at most 127 off of what is left to report, and gives it as the program
 * gets to see it: negated, and with the upper four bits first. */
static unsigned take_motion(int32_t *left)
{
   const int32_t v = (*left > 127) ? 127 : (*left < -127) ? -127 : *left;
   const unsigned r = (unsigned)-v & 0xFF;

   *left -= v;
   return (r >> 4) | ((r & 0xF) << 4);
}

static void latch_keys(keyboard_t *kb)
{
   unsigned i;

   for (i = 0; i < 16; i++)
      kb->TsuKBLatch[i + 1] = kb->TsuKBState[i] ^ 0xFF;
}

static void write_port(port_t *port, int32_t timestamp, bool new_SEL,
      bool new_CLR)
{
   switch (port->type)
   {
      case PCEINPUT_GAMEPAD:
         if (SEL && new_SEL && CLR && !new_CLR)
            port->u.pad.AVPad6Which = !port->u.pad.AVPad6Which;
         break;

      case PCEINPUT_MOUSE:
         if (!CLR && new_CLR)
         {
            mouse_t *mouse = &port->u.mouse;

            if ((int64_t)timestamp - mouse->mouse_last_meow > 10000 * 3)
            {
               mouse->mouse_last_meow = timestamp;
               mouse->mouse_shifter   = take_motion(&mouse->mouse_x);
               mouse->mouse_shifter  |= take_motion(&mouse->mouse_y) << 8;
            }
            else
               mouse->mouse_shifter >>= 4;
         }
         break;

      case PCEINPUT_TSUSHINKB:
         {
            keyboard_t *kb = &port->u.kb;

            if (!CLR && new_CLR)
            {
               latch_keys(kb);
               kb->TsuKBLatch[0]  = 0x02;
               kb->TsuKBLatch[17] = 0x02;
               kb->TsuKBIndex     = 0;
            }
            else if (!SEL && new_SEL)
            {
               kb->TsuKBIndex     = (kb->TsuKBIndex + 1) % 18;
               if (!kb->TsuKBIndex)
                  latch_keys(kb);
            }
         }
         break;
   }

   port->SEL = new_SEL;
   port->CLR = new_CLR;
}

uint8_t INPUT_Read(void)
{
   unsigned ret;

   if (!setting_pce_multitap || ports[0].type == PCEINPUT_TSUSHINKB)
      ret = read_port(&ports[0]);
   else if (read_index < PORTS)
      ret = read_port(&ports[read_index]);
   else
      ret = 0;

   /* Bit 6 would be set on a PC Engine and is clear on a TurboGrafx-16. The
    * games of the former do not mind, but those of the latter do. */
   return ret | 0x30;
}

void INPUT_Write(int32_t timestamp, uint8_t V)
{
   const bool new_SEL = (V & 0x1) != 0;
   const bool new_CLR = (V & 0x2) != 0;

   if (setting_pce_multitap)
   {
      unsigned i;

      for (i = 0; i < PORTS; i++)
         write_port(&ports[i], timestamp, new_SEL, new_CLR);

      /* SEL only has to be high in the write that raises CLR, and not before,
       * for "Strip Fighter". */
      if (new_SEL && !CLR && new_CLR)
         read_index = 0;
      else if (!CLR && !new_CLR && !SEL && new_SEL && read_index < 255)
         read_index++;
   }
   else
      write_port(&ports[0], timestamp, new_SEL, new_CLR);

   SEL = new_SEL;
   CLR = new_CLR;
}

int INPUT_StateAction(StateMem *sm, int32_t timestamp, int load, int data_only)
{
   static port_t cur;           /* What the lists below are about */

   static SFORMAT StateRegs[] =
   {
      SFVARB(SEL),
      SFVARB(CLR),
      SFVAR(read_index),
      SFEND
   };

   static SFORMAT PadRegs[] =
   {
      SFVARBN(cur.SEL, "SEL"),
      SFVARBN(cur.CLR, "CLR"),
      SFVARN(cur.u.pad.buttons, "buttons"),
      SFVARBN(cur.u.pad.AVPad6Which, "AVPad6Which"),
      SFEND
   };

   static SFORMAT MouseRegs[] =
   {
      SFVARBN(cur.SEL, "SEL"),
      SFVARBN(cur.CLR, "CLR"),
      SFVARN(cur.u.mouse.mouse_last_meow, "mouse_last_meow"),
      SFVARN(cur.u.mouse.mouse_x, "mouse_x"),
      SFVARN(cur.u.mouse.mouse_y, "mouse_y"),
      SFVARN(cur.u.mouse.pce_mouse_button, "pce_mouse_button"),
      SFVARN(cur.u.mouse.mouse_index, "mouse_index"),
      SFARRAYN(cur.u.mouse.mouse_part, 2, "mouse_part"),
      SFVARN(cur.u.mouse.mouse_shifter, "mouse_shifter"),
      SFEND
   };

   static SFORMAT KeyboardRegs[] =
   {
      SFVARBN(cur.SEL, "SEL"),
      SFVARBN(cur.CLR, "CLR"),
      SFVARN(cur.u.kb.TsuKBState, "TsuKBState"),
      SFVARN(cur.u.kb.TsuKBLatch, "TsuKBLatch"),
      SFVARN(cur.u.kb.TsuKBIndex, "TsuKBIndex"),
      SFVARBN(cur.u.kb.last_capslock, "last_capslock"),
      SFEND
   };

   static SFORMAT *const regs[] = { NULL, PadRegs, MouseRegs, KeyboardRegs };

   unsigned i;
   int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "JOY", false);

   for (i = 0; i < PORTS; i++)
   {
      char name[5] = "JOY0";

      if (ports[i].type == PCEINPUT_NONE)
         continue;

      name[3] += i;
      cur      = ports[i];

      /* Relative to now, as the clock need not stand where it did when the
       * state is loaded */
      if (cur.type == PCEINPUT_MOUSE)
      {
         cur.u.mouse.mouse_last_meow -= timestamp;
         /* Not in older ones */
         if (load)
            memset(cur.u.mouse.mouse_part, 0, sizeof(cur.u.mouse.mouse_part));
      }

      ret &= MDFNSS_StateAction(sm, load, data_only, regs[cur.type], name,
            false);

      if (!load)
         continue;

      if (cur.type == PCEINPUT_MOUSE)
      {
         cur.u.mouse.mouse_last_meow += timestamp;
         cur.u.mouse.mouse_part[0]   &= 7;
         cur.u.mouse.mouse_part[1]   &= 7;
      }
      else if (cur.type == PCEINPUT_TSUSHINKB)
         cur.u.kb.TsuKBIndex %= 18;

      ports[i] = cur;
   }

   return ret;
}
