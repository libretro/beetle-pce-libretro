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

#include <encodings/crc32.h>

#include "pce.h"
#include "huc.h"
#include "mcgenjin.h"
#include "pcecd.h"
#include "../file.h"
#include "../hw_misc/arcade_card/arcade_card.h"

#define BANK 8192

/* Those of Street Fighter II */
#define SF2_FIXED     (512 * 1024)
#define SF2_THRESHOLD (2048 * 1024)

static bool IsMCG;
static bool IsSF2;                      /* As for its cartridge */
static const uint8_t *HuCROM;           /* NULL with a McGenjin */
static uint8_t *HuCROMAlloc;            /* The copy that HuCROM points to, if one had to be made */
static struct MDFNFILE *HuCROMFile;     /* The loaded file that it points into otherwise, or NULL if the frontend lends it */
static uint8_t *ROMMap[0x100];          /* What the handlers below are about */

static uint8_t HuCSF2Latch;
static uint8_t HuCSF2BankMask;

bool IsPopulous;
bool IsTsushin;
bool PCE_IsCD;

uint8_t *TsushinRAM;
uint8_t *PopRAM;
uint8_t SaveRAM[2048];
uint8_t *CDRAM;
uint8_t *SysCardRAM;

static uint8_t MDFN_FASTCALL HuCRead(uint32_t A)
{
   return ROMMap[A >> 13][A & (BANK - 1)];
}

static void MDFN_FASTCALL HuCRAMWrite(uint32_t A, uint8_t V)
{
   ROMMap[A >> 13][A & (BANK - 1)] = V;
}

static uint8_t MDFN_FASTCALL SaveRAMRead(uint32_t A)
{
   if ((!PCE_IsCD || PCECD_IsBRAMEnabled()) && (A & (BANK - 1)) < sizeof(SaveRAM))
      return SaveRAM[A & (sizeof(SaveRAM) - 1)];
   return 0xFF;
}

static void MDFN_FASTCALL SaveRAMWrite(uint32_t A, uint8_t V)
{
   if ((!PCE_IsCD || PCECD_IsBRAMEnabled()) && (A & (BANK - 1)) < sizeof(SaveRAM))
      SaveRAM[A & (sizeof(SaveRAM) - 1)] = V;
}

static uint8_t MDFN_FASTCALL HuCSF2Read(uint32_t A)
{
   return HuCROM[(A & (SF2_FIXED - 1)) + SF2_FIXED
      + (HuCSF2Latch & HuCSF2BankMask) * SF2_FIXED];
}

static void map_sf2(void)
{
   unsigned i;
   const uint8_t *data = HuCROM + SF2_FIXED
      + (HuCSF2Latch & HuCSF2BankMask) * SF2_FIXED;

   for (i = 0x40; i < 0x80; i++, data += BANK)
      PCE_MapBank(i, data);
}

static void MDFN_FASTCALL HuCSF2Write(uint32_t A, uint8_t V)
{
   if ((A & 0x1FF0) == 0x1FF0)
   {
      if (HuCSF2Latch == (A & 0xF))
         return;
      HuCSF2Latch = A & 0xF;
      map_sf2();
      HuC6280_Remapped();
   }
}

static void map_rom(unsigned bank, const uint8_t *data)
{
   /* Nothing writes there without a handler for it */
   ROMMap[bank]         = (uint8_t*)data;
   HuCPU.FastMap[bank]  = ROMMap[bank];
   HuCPU.ReadMap[bank]  = HuCRead;
}

/* Allocates banks of RAM, filled with a value, and maps them. Returns NULL if
 * out of memory. */
static uint8_t *map_ram(unsigned bank, unsigned count, uint8_t fill)
{
   unsigned i;
   uint8_t *ram = (uint8_t*)malloc(count * BANK);

   if (!ram)
      return NULL;

   memset(ram, fill, count * BANK);

   for (i = 0; i < count; i++)
   {
      map_rom(bank + i, ram + i * BANK);
      HuCPU.FastMapW[bank + i] = ram + i * BANK;
      HuCPU.WriteMap[bank + i] = HuCRAMWrite;
   }

   return ram;
}

/* So that users do not have to initialize the file cabinet of the CD BIOS */
static void map_save_ram(void)
{
   static const uint8_t init[8] = { 'H', 'U', 'B', 'M', 0x00, 0x88, 0x10, 0x80 };

   memset(SaveRAM, 0x00, sizeof(SaveRAM));
   memcpy(SaveRAM, init, sizeof(init));

   HuCPU.ReadMap[0xF7]  = SaveRAMRead;
   HuCPU.WriteMap[0xF7] = SaveRAMWrite;
}

static bool load_mcgenjin(const uint8_t *data, size_t size,
      struct MDFNFILE *file, bool persistent)
{
   unsigned i;
   /* It runs from where the ROM already is, if nothing has to be added */
   const bool lend = (file || persistent) && round_up_pow2((uint32)size) == size;
   const bool ok   = MCGenjin_Load(data, size, lend) != 0;

   IsMCG = true;
   if (lend)
      HuCROMFile = file;
   else if (file)
      file_close(file);

   for (i = 0; i < 0x80; i++)
   {
      HuCPU.FastMap[i]  = NULL;
      HuCPU.ReadMap[i]  = MCGenjin_Read;
      HuCPU.WriteMap[i] = MCGenjin_Write;
   }

   return ok;
}

/* Banks $00 to $7F */
static void map_card(uint32_t size)
{
   unsigned i;
   const unsigned banks = size / BANK;

   for (i = 0; i < 0x80; i++)
   {
      unsigned bank;

      if (size == 0x60000)
         bank = (i < 0x40) ? (i & 0x1F) : (i & 0xF) + 32;
      else if (size == 0x80000)
         bank = (i < 0x40) ? i : (i & 0x1F) + 32;
      else
         bank = i % banks;

      map_rom(i, HuCROM + bank * BANK);
   }
}

bool HuC_Load(const uint8_t *data, size_t size, struct MDFNFILE *file,
      bool persistent, SysCardType syscard, uint32_t *crc_out)
{
   unsigned i;
   uint32_t crc, len;
   bool sf2_mapper = false;

   IsPopulous      = false;
   IsTsushin       = false;
   PCE_IsCD        = false;

   /* The header of a copier */
   if (size & 512)
   {
      size &= ~(size_t)512;
      data += 512;
   }

   if (crc_out)
      *crc_out = 0;

   if (size > 128 * 1024 * 1024)
   {
      if (file)
         file_close(file);
      return false;
   }

   if (syscard == SYSCARD_NONE && size >= BANK
         && !memcmp(data + 0x1FD0, "MCGENJIN", 8))
      return load_mcgenjin(data, size, file, persistent);

   len = ((uint32_t)size + BANK - 1) & ~(uint32_t)(BANK - 1);

   if (syscard == SYSCARD_NONE && len >= SF2_THRESHOLD)
   {
      sf2_mapper     = true;

      /* More than what the game itself has is only for those much larger */
      len            = (len < 6 * SF2_FIXED) ? 5 * SF2_FIXED
         : round_up_pow2(len - SF2_FIXED) + SF2_FIXED;
      HuCSF2BankMask = (len - SF2_FIXED) / SF2_FIXED - 1;
   }

   if (len == size && (file || persistent))
   {
      /* Runs from where it already is */
      HuCROM     = data;
      HuCROMFile = file;
   }
   else
   {
      const size_t copy_len = (len < size) ? len : size;

      if ((HuCROMAlloc = (uint8_t*)malloc(len)))
      {
         memcpy(HuCROMAlloc, data, copy_len);
         memset(HuCROMAlloc + copy_len, 0xFF, len - copy_len);
      }

      HuCROM = HuCROMAlloc;
      if (file)
         file_close(file);
      if (!HuCROM)
         return false;
   }

   crc = encoding_crc32(0, HuCROM, (len < size) ? len : size);
   if (crc_out)
      *crc_out = crc;

   map_card(len);

   if (syscard != SYSCARD_NONE)
   {
      if (     !(CDRAM      = map_ram(0x80, 8, 0))
            || !(SysCardRAM = map_ram(0x68, 24, 0)))
         return false;

      /* Without the memory for it, the game gets to see a Super System Card */
      if (syscard == SYSCARD_ARCADE && ArcadeCard_Init())
      {
         for (i = 0x40; i < 0x44; i++)
         {
            HuCPU.FastMap[i]  = NULL;
            HuCPU.ReadMap[i]  = ArcadeCard_PhysRead;
            HuCPU.WriteMap[i] = ArcadeCard_PhysWrite;
         }
      }

      map_save_ram();
      return true;
   }

   if (sf2_mapper)
   {
      for (i = 0x40; i < 0x80; i++)
         HuCPU.ReadMap[i] = HuCSF2Read;

      HuCPU.WriteMap[0]   = HuCSF2Write;
      HuCSF2Latch         = 0;
      IsSF2               = true;
      map_sf2();
   }

   if (!memcmp(HuCROM + 0x1F26, "POPULOUS", 8))
   {
      IsPopulous = true;
      return (PopRAM = map_ram(0x40, 4, 0xFF)) != NULL;
   }

   if (crc == 0x34dc65c4)
   {
      IsTsushin  = true;
      return (TsushinRAM = map_ram(0x88, 4, 0xFF)) != NULL;
   }

   map_save_ram();
   return true;
}

void HuC_Kill(void)
{
   free(HuCROMAlloc);
   free(PopRAM);
   free(TsushinRAM);
   free(CDRAM);
   free(SysCardRAM);
   if (HuCROMFile)
      file_close(HuCROMFile);

   ArcadeCard_Free();
   MCGenjin_Free();

   HuCROM      = NULL;
   HuCROMAlloc = NULL;
   HuCROMFile  = NULL;
   PopRAM      = NULL;
   TsushinRAM  = NULL;
   CDRAM       = NULL;
   SysCardRAM  = NULL;
   IsMCG       = false;
   IsSF2       = false;
}

void HuC_Power(void)
{
   if (CDRAM)
      memset(CDRAM, 0x00, 8 * BANK);

   if (SysCardRAM)
      memset(SysCardRAM, 0x00, 24 * BANK);

   if (ACRAM)
      ArcadeCard_Power();

   if (IsMCG)
      MCGenjin_Power();

   HuCSF2Latch = 0;
   if (IsSF2)
      map_sf2();
}

uint8_t *HuC_GetBatteryRAM(size_t *size)
{
   if (IsMCG)
   {
      uint8_t *ram = MCGenjin_GetNV(size);

      if (ram)
         return ram;
   }

   if (IsPopulous || IsTsushin)
   {
      *size = 4 * BANK;
      return IsPopulous ? PopRAM : TsushinRAM;
   }

   *size = sizeof(SaveRAM);
   return SaveRAM;
}

int HuC_StateAction(StateMem *sm, int load, int data_only)
{
   enum { REG_POP, REG_TSUSHIN, REG_SAVE, REG_CD, REG_SYSCARD };

   static SFORMAT StateRegs[] =
   {
      SFARRAYN(NULL, 4 * BANK, "PopRAM"),
      SFARRAYN(NULL, 4 * BANK, "TsushinRAM"),
      SFARRAYN(NULL, sizeof(SaveRAM), "SaveRAM"),
      SFARRAYN(NULL, 8 * BANK, "CDRAM"),
      SFARRAYN(NULL, 24 * BANK, "SysCardRAM"),
      SFVAR(HuCSF2Latch),
      SFEND
   };

   int ret;

   /* What there is none of is left out */
   StateRegs[REG_POP].v     = PopRAM;
   StateRegs[REG_TSUSHIN].v = TsushinRAM;
   StateRegs[REG_SAVE].v    = (IsPopulous || IsTsushin) ? NULL : SaveRAM;
   StateRegs[REG_CD].v      = CDRAM;
   StateRegs[REG_SYSCARD].v = SysCardRAM;

   ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "HuC", false);

   if (load)
   {
      HuCSF2Latch &= 0xF;
      if (IsSF2)
         map_sf2();
   }

   if (PCE_IsCD)
   {
      if (ACRAM)
         ret &= ArcadeCard_StateAction(sm, load, data_only);

      ret &= PCECD_StateAction(sm, load, data_only);
   }

   if (IsMCG)
      ret &= MCGenjin_StateAction(sm, load, data_only);

   if (load)
      HuC6280_FlushMPRCache();

   return ret;
}

size_t HuC_StateGrowth(void)
{
   return ACRAM ? ArcadeCard_StateGrowth() : 0;
}
