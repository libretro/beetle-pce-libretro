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


#include <stdlib.h>
#include <string.h>

#include "../mednafen.h"
#include "mcgenjin.h"
#include "pce.h"

typedef struct
{
   uint8_t *ram;
   uint32_t size;       /* A power of 2, or 0 if nothing is there */
   bool nonvolatile;
   uint8_t bank_select;
} chip_t;

static const uint8_t *rom;
static uint8_t *rom_copy;
static uint32_t rom_mask;

static uint8_t *chip_ram;       /* Of both, the nonvolatile first */
static uint32_t nv_size;
static chip_t chips[2];

/* How much of an address the registers go by */
static uint8_t addr_write_mask;

static uint8_t bank_select;
static uint8_t stmode_control;
static uint8_t dlr;             /* Whether the data lines are reversed */

static void map_chip(unsigned i)
{
   unsigned bank;
   const chip_t *chip = &chips[i];

   for (bank = 0; bank < 0x20; bank++)
   {
      const uint32_t at = ((bank << 13) | ((uint32_t)chip->bank_select << 18))
         & (chip->size - 1);
      PCE_MapBank(0x40 + i * 0x20 + bank, chip->size ? chip->ram + at : NULL);
   }
}

/* What reads the same as what is there, without anything on the lines */
static void map_rom(void)
{
   unsigned bank;
   /* One bit of this has no use. */
   const int plain = !dlr && !(stmode_control & ~1);

   for (bank = 0; bank < 0x40; bank++)
   {
      uint32_t at = (uint32_t)(bank & 0x1F) << 13;
      if (bank & 0x20)
         at      |= (uint32_t)bank_select << 18;
      PCE_MapBank(bank, (plain || (!dlr && !(bank & 0x20)))
            ? rom + (at & rom_mask) : NULL);
   }
}

static void map_all(void)
{
   map_rom();
   map_chip(0);
   map_chip(1);
}

int MCGenjin_Load(const uint8_t *data, size_t size, bool lend)
{
   unsigned i;
   uint32_t pos[2];             /* For volatile and nonvolatile */
   uint32_t total = 0;

   rom       = data;
   rom_mask  = round_up_pow2((uint32_t)size) - 1;
   nv_size   = 0;

   if (!lend)
   {
      if (!(rom_copy = (uint8_t*)calloc((size_t)rom_mask + 1, 1)))
         return 0;
      memcpy(rom_copy, data, size);
      rom    = rom_copy;
   }

   addr_write_mask = (rom[0x1FD8] >= 0x80) ? 0xF : 0x3;

   for (i = 0; i < 2; i++)
   {
      const uint8_t di     = rom[0x1FDB + i];

      chips[i].bank_select = 0;
      chips[i].nonvolatile = (di & 0x20) != 0;
      chips[i].size        = ((di >= 0x10 && di <= 0x18)
            || (di >= 0x20 && di <= 0x28)) ? (uint32_t)8192 << (di & 0xF) : 0;

      total               += chips[i].size;
      if (chips[i].nonvolatile)
         nv_size          += chips[i].size;
   }

   if (total && !(chip_ram = (uint8_t*)calloc(total, 1)))
      return 0;

   pos[0] = nv_size;
   pos[1] = 0;

   for (i = 0; i < 2; i++)
   {
      const int nv  = chips[i].nonvolatile ? 1 : 0;

      chips[i].ram  = chip_ram + pos[nv];
      pos[nv]      += chips[i].size;
   }

   return 1;
}

void MCGenjin_Free(void)
{
   free(rom_copy);
   free(chip_ram);
   rom      = NULL;
   rom_copy = NULL;
   chip_ram = NULL;
}

void MCGenjin_Power(void)
{
   unsigned i;

   bank_select    = 0;
   stmode_control = 0;
   dlr            = 0;

   for (i = 0; i < 2; i++)
   {
      chips[i].bank_select = 0;
      if (chips[i].size && !chips[i].nonvolatile)
         memset(chips[i].ram, 0xFF, chips[i].size);
   }

   map_all();
}

uint8_t *MCGenjin_GetNV(size_t *size)
{
   *size = nv_size;
   return nv_size ? chip_ram : NULL;
}

uint8_t MDFN_FASTCALL MCGenjin_Read(uint32_t A)
{
   unsigned v;
   const unsigned area = (A >> 18) & 0x3;

   A &= 0x3FFFF;

   if (area >= 2)
   {
      const chip_t *chip = &chips[area - 2];

      if (!chip->size)
         return 0xFF;

      return chip->ram[(A | ((uint32_t)chip->bank_select << 18)) & (chip->size - 1)];
   }

   if (area)
   {
      const uint32_t flip = ((stmode_control & 0x7E) << 6)
         | (stmode_control & 0x80);

      v = ((stmode_control & 0x80) && !(A & 0x1)) ? ~(uint32_t)0x1FFC : ~(uint32_t)0;
      A = ((A | ((uint32_t)bank_select << 18)) ^ flip) & v;
   }

   v = rom[A & rom_mask];

   if (dlr)
   {
      v = ((v & 0x0F) << 4) | (v >> 4);
      v = ((v & 0x33) << 2) | ((v >> 2) & 0x33);
      v = ((v & 0x55) << 1) | ((v >> 1) & 0x55);
   }

   return v;
}

void MDFN_FASTCALL MCGenjin_Write(uint32_t A, uint8_t V)
{
   const unsigned area = (A >> 18) & 0x3;

   if (area >= 2)
   {
      chip_t *chip = &chips[area - 2];

      if (!chip->size)
         return;

      A &= 0x3FFFF;
      if (!A && chip->bank_select != V)
      {
         chip->bank_select = V;
         map_chip(area - 2);
         HuC6280_Remapped();
      }

      chip->ram[(A | ((uint32_t)chip->bank_select << 18)) & (chip->size - 1)] = V;
      return;
   }

   /* $0 to $C are for shadows of addresses, which nothing reads back */
   switch ((A & addr_write_mask) | (~addr_write_mask & 0xF))
   {
      case 0xD: stmode_control = V;       break;
      case 0xE: dlr            = V & 0x1; break;
      case 0xF: bank_select    = V;       break;
      default:  return;
   }

   map_rom();
   HuC6280_Remapped();
}

int MCGenjin_StateAction(StateMem *sm, int load, int data_only)
{
   static SFORMAT StateRegs[] =
   {
      SFVAR(bank_select),
      SFVAR(dlr),
      SFVAR(stmode_control),
      SFEND
   };

   unsigned i;
   int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "MCGENJIN",
         false);

   for (i = 0; i < 2; i++)
   {
      static SFORMAT ChipRegs[] =
      {
         SFARRAYN(NULL, 0, "ram"),
         SFVARN(chips[0].bank_select, "bank_select"),
         SFEND
      };

      if (!chips[i].size)
         continue;

      ChipRegs[0].v    = chips[i].ram;
      ChipRegs[0].size = chips[i].size;
      ChipRegs[1].v    = &chips[i].bank_select;

      ret &= MDFNSS_StateAction(sm, load, data_only, ChipRegs,
            i ? "MCGENJIN_CS1" : "MCGENJIN_CS0", false);
   }

   if (load)
      map_all();

   return ret;
}
