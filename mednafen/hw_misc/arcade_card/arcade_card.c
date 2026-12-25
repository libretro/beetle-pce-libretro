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
/*
 Arcade Card emulation based on information provided by Ki and David Shadoff
*/

#include <stdlib.h>
#include <string.h>

#include "arcade_card.h"

#define ACRAM_SIZE 0x200000

typedef struct
{
   uint32_t base;       /* 24 bits */
   uint16_t offset;
   uint16_t increment;
   uint8_t control;     /* 7 bits */
} ACPort_t;

typedef struct
{
   ACPort_t ports[4];
   uint32_t shift_latch;
   uint8_t shift_bits;  /* Signed, 4 bits */
   uint8_t rotate_bits; /* As above */
} ArcadeCard_t;

uint8_t *ACRAM;

static ArcadeCard_t AC;
static bool ACRAMUsed;          /* Or it is all zero */

/* The RAM at a port, which then moves on */
static INLINE uint8_t *port_data(ACPort_t *port)
{
   uint32_t aci = port->base;

   if (port->control & 0x2)
   {
      aci += port->offset;
      if (port->control & 0x8)
         aci += 0xFF0000;
   }

   if (port->control & 0x1)
   {
      if (port->control & 0x10)
         port->base   = (port->base + port->increment) & 0xFFFFFF;
      else
         port->offset = port->offset + port->increment;
   }

   return ACRAM + (aci & (ACRAM_SIZE - 1));
}

static void add_offset(ACPort_t *port)
{
   if (port->control & 0x08)
      port->base += 0xFF0000;

   port->base = (port->base + port->offset) & 0xFFFFFF;
}

uint8_t MDFN_FASTCALL ArcadeCard_PhysRead(uint32_t A)
{
   return *port_data(&AC.ports[(A >> 13) & 0x3]);
}

void MDFN_FASTCALL ArcadeCard_PhysWrite(uint32_t A, uint8_t V)
{
   ACRAMUsed = true;
   *port_data(&AC.ports[(A >> 13) & 0x3]) = V;
}

uint8_t ArcadeCard_Read(uint32_t A)
{
   if ((A & 0x1F00) != 0x1A00)
      return 0xFF;

   if (A < 0x1A80)
   {
      ACPort_t *port = &AC.ports[(A >> 4) & 0x3];

      switch (A & 0xF)
      {
         case 0x00:
         case 0x01: return *port_data(port);
         case 0x02: return port->base;
         case 0x03: return port->base >> 8;
         case 0x04: return port->base >> 16;
         case 0x05: return port->offset;
         case 0x06: return port->offset >> 8;
         case 0x07: return port->increment;
         case 0x08: return port->increment >> 8;
         case 0x09: return port->control;
      }
   }
   else if (A >= 0x1AE0)
   {
      switch (A & 0x1F)
      {
         case 0x00:
         case 0x01:
         case 0x02:
         case 0x03: return AC.shift_latch >> ((A & 3) * 8);
         case 0x04: return AC.shift_bits;
         case 0x05: return AC.rotate_bits;
         case 0x1C:
         case 0x1D: return 0x00;
         case 0x1E: return 0x10;        /* The version, not verified */
         case 0x1F: return 0x51;        /* The ID of the card */
      }
   }

   return 0xFF;
}

void ArcadeCard_Write(uint32_t A, uint8_t V)
{
   if ((A & 0x1F00) != 0x1A00)
      return;

   if (A < 0x1A80)
   {
      ACPort_t *port = &AC.ports[(A >> 4) & 0x3];

      switch (A & 0xF)
      {
         case 0x00:
         case 0x01:
            ACRAMUsed = true;
            *port_data(port) = V;
            break;

         case 0x02:
            port->base = (port->base & ~(uint32_t)0xFF) | V;
            break;

         case 0x03:
            port->base = (port->base & ~(uint32_t)0xFF00) | ((uint32_t)V << 8);
            break;

         case 0x04:
            port->base = (port->base & ~(uint32_t)0xFF0000) | ((uint32_t)V << 16);
            break;

         case 0x05:
            port->offset = (port->offset & 0xFF00) | V;
            if ((port->control & 0x60) == 0x20)
               add_offset(port);
            break;

         case 0x06:
            port->offset = (port->offset & 0x00FF) | (V << 8);
            if ((port->control & 0x60) == 0x40)
               add_offset(port);
            break;

         case 0x07:
            port->increment = (port->increment & 0xFF00) | V;
            break;

         case 0x08:
            port->increment = (port->increment & 0x00FF) | (V << 8);
            break;

         case 0x09:
            port->control = V & 0x7F;
            break;

         case 0x0A:
            if ((port->control & 0x60) == 0x60)
               add_offset(port);
            break;
      }
   }
   else if (A >= 0x1AE0)
   {
      const unsigned shift = (A & 3) * 8;

      switch (A & 0x1F)
      {
         case 0x00:
         case 0x01:
         case 0x02:
         case 0x03:
            AC.shift_latch = (AC.shift_latch & ~((uint32_t)0xFF << shift))
               | ((uint32_t)V << shift);
            break;

         /* 1 to 7 are to the left, and 8 to 15 for 8 to 1 to the right */
         case 0x04:
            AC.shift_bits = V & 0xF;
            if (V & 0x8)
               AC.shift_latch >>= 16 - (V & 0xF);
            else
               AC.shift_latch <<= V & 0xF;
            break;

         case 0x05: /* Untested */
            AC.rotate_bits = V & 0xF;
            if (V & 0x8)
               AC.shift_latch = (AC.shift_latch >> (16 - (V & 0xF)))
                  | (AC.shift_latch << (16 + (V & 0xF)));
            else if (V & 0x7)
               AC.shift_latch = (AC.shift_latch << (V & 0xF))
                  | (AC.shift_latch >> (32 - (V & 0xF)));
            break;
      }
   }
}

int ArcadeCard_Init(void)
{
   memset(&AC, 0, sizeof(AC));
   ACRAMUsed = false;
   ACRAM     = (uint8_t*)calloc(1, ACRAM_SIZE);
   return ACRAM != NULL;
}

void ArcadeCard_Free(void)
{
   free(ACRAM);
   ACRAM = NULL;
}

void ArcadeCard_Power(void)
{
   if (ACRAMUsed)
      memset(ACRAM, 0, ACRAM_SIZE);
   ACRAMUsed = false;
}

int ArcadeCard_StateAction(StateMem *sm, int load, int data_only)
{
#define PORT(n) \
      SFVARN(AC.ports[n].base, "AC[" #n "].base"), \
      SFVARN(AC.ports[n].offset, "AC[" #n "].offset"), \
      SFVARN(AC.ports[n].increment, "AC[" #n "].increment"), \
      SFVARN(AC.ports[n].control, "AC[" #n "].control")

   static SFORMAT UsedRegs[] =
   {
      SFVARB(ACRAMUsed),
      SFEND
   };

   static SFORMAT StateRegs[] =
   {
      PORT(0),
      PORT(1),
      PORT(2),
      PORT(3),
      SFVARN(AC.shift_bits, "ACShiftBits"),
      SFVARN(AC.shift_latch, "ACShift"),
      SFVARN(AC.rotate_bits, "ACRotateBits"),
#define REG_RAM (4 * 4 + 3)
      SFARRAYN(NULL, 0, "ACRAM"),
      SFEND
   };

   const bool was_used = ACRAMUsed;

   if (!MDFNSS_StateAction(sm, load, data_only, UsedRegs, "ArcadeCardUsed",
            false))
      return 0;

   if (load && was_used && !ACRAMUsed)
      memset(ACRAM, 0, ACRAM_SIZE);

   StateRegs[REG_RAM].v    = ACRAM;
   StateRegs[REG_RAM].size = ACRAMUsed ? ACRAM_SIZE : 0;

   return MDFNSS_StateAction(sm, load, data_only, StateRegs, "ArcadeCard",
         false);
}

size_t ArcadeCard_StateGrowth(void)
{
   return ACRAMUsed ? 0 : MDFNSS_FieldSize("ACRAM", ACRAM_SIZE);
}
