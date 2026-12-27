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

#include <compat/strl.h>
#include <encodings/crc32.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>

#include "pce.h"
#include "cheats.h"
#include "huc.h"
#include "input.h"
#include "pcecd.h"
#include "syscard.h"
#include "vce.h"
#include "../file.h"
#include "../cdrom/scsicd.h"
#include "../hw_misc/arcade_card/arcade_card.h"
#include "../hw_sound/pce_psg/pce_psg.h"
#include "../sound/mixer.h"

bool PCE_ACEnabled;
uint8_t BaseRAM[32768];         /* 8 KiB, but all of it in a SuperGrafx */

static mixer_t *mixer;
static int resamp_quality;
static bool IsSGX;
static bool loaded;
static uint64_t PCE_TimestampBase;

/* How the banks that cheats override reads of are read otherwise */
static huc6280_read_t NonCheatPCERead[0x100];
static uint8_t *NonCheatFastRead[0x100];
static bool CheatBank[0x100];

bool PCE_IsSGX(void)
{
   return IsSGX;
}

static uint8_t MDFN_FASTCALL PCEBusRead(uint32_t A)
{
   return 0xFF;
}

static void MDFN_FASTCALL PCENullWrite(uint32_t A, uint8_t V)
{
}

static uint8_t MDFN_FASTCALL BaseRAMRead(uint32_t A)
{
   return BaseRAM[A & (IsSGX ? 0x7FFF : 0x1FFF)];
}

static void MDFN_FASTCALL BaseRAMWrite(uint32_t A, uint8_t V)
{
   BaseRAM[A & (IsSGX ? 0x7FFF : 0x1FFF)] = V;
}

static uint8_t MDFN_FASTCALL IORead(uint32_t A)
{
   A &= 0x1FFF;

   switch (A & 0x1C00)
   {
      case 0x0000:
         HuC6280_StealCycles(1);
         return VCE_ReadVDC(A);

      case 0x0400:
         HuC6280_StealCycles(1);
         return VCE_Read(A);

      case 0x0800:
         return HuCPU.in_block_move ? 0 : HuCPU.IODataBuffer;

      case 0x0C00:
         if (HuCPU.in_block_move)
            return 0;
         return HuCPU.IODataBuffer = HuC6280_TimerRead();

      case 0x1000:
         if (HuCPU.in_block_move)
            return 0;
         return HuCPU.IODataBuffer = INPUT_Read() | (PCE_IsCD ? 0 : 0x80);

      case 0x1400:
         if (HuCPU.in_block_move)
            return 0;
         return HuCPU.IODataBuffer = HuC6280_IRQStatusRead(A);

      case 0x1800:
         /* The Tsushin Booster writes to these registers, and then expects
          * %10xxxxxx from $1822, 16 times. */
         if (IsTsushin)
            return 0x80;

         if (PCE_IsCD)
         {
            uint8_t ret;
            int32_t next_cd_event;

            if ((A & 0x1E00) == 0x1A00)
               return ACRAM ? ArcadeCard_Read(A) : 0;

            ret = PCECD_Read(HuCPU.timestamp, A, &next_cd_event);
            if (next_cd_event)
               VCE_SetCDEvent(next_cd_event);
            return ret;
         }
         break;
   }

   return 0xFF;
}

static void MDFN_FASTCALL IOWrite(uint32_t A, uint8_t V)
{
   switch (A & 0x1C00)
   {
      case 0x0000:
         HuC6280_StealCycles(1);
         VCE_WriteVDC(A & 0x80001FFFU, V);
         break;

      case 0x0400:
         HuC6280_StealCycles(1);
         VCE_Write(A, V);
         break;

      case 0x0800:
         HuCPU.IODataBuffer = V;
         PSG_Write(HuCPU.timestamp / 3, A, V);
         break;

      case 0x0C00:
         HuCPU.IODataBuffer = V;
         HuC6280_TimerWrite(A, V);
         break;

      case 0x1000:
         HuCPU.IODataBuffer = V;
         INPUT_Write(HuCPU.timestamp, V);
         break;

      case 0x1400:
         HuCPU.IODataBuffer = V;
         HuC6280_IRQStatusWrite(A, V);
         break;

      case 0x1800:
         if (!PCE_IsCD)
            break;

         if ((A & 0x1E00) == 0x1A00)
         {
            if (ACRAM)
               ArcadeCard_Write(A & 0x1FFF, V);
         }
         else
            VCE_SetCDEvent(PCECD_Write(HuCPU.timestamp, A & 0x1FFF, V));
         break;
   }
}

static void PCECDIRQCB(bool asserted)
{
   if (asserted)
      HuCPU.IRQlow |= HUC6280_IRQ2;
   else
      HuCPU.IRQlow &= ~HUC6280_IRQ2;
}

static void SetCDSettings(void)
{
   PCECD_Settings settings;

   settings.CDDA_Volume          = (double)setting_pce_cddavolume / 100;
   settings.ADPCM_Volume         = (double)setting_pce_adpcmvolume / 100;
   settings.ADPCM_ExtraPrecision = setting_pce_adpcmextraprec != 0;
   settings.CD_Speed             = setting_pce_cdspeed;

   PCECD_SetSettings(&settings);
}

static void SetPSGVolume(void)
{
   PSG_SetVolume(PCE_IsCD ? 0.678 * setting_pce_cdpsgvolume / 100 : 1.0,
         setting_pce_channel_volume);
}

static void SetResampler(void)
{
   resamp_quality = setting_pce_resamp_quality;

   if (!mixer_set_rate(mixer, PCE_MASTER_CLOCK / 12,
            setting_pce_sound_resample ? PCE_SOUND_RATE_OTHER : 0,
            resamp_quality))
      log_cb(RETRO_LOG_ERROR, "Out of memory for sound.\n");
}

static bool LoadCommonPre(bool with_cd)
{
   unsigned i;

   if (!(mixer = mixer_new(with_cd)))
      return false;

   PCE_ACEnabled = setting_pce_arcadecard != 0;

   HuC6280_Init();

   for (i = 0; i < 0x100; i++)
   {
      HuCPU.ReadMap[i]  = PCEBusRead;
      HuCPU.WriteMap[i] = PCENullWrite;
      CheatBank[i]      = false;
   }

   return true;
}

static int LoadCommon(void)
{
   unsigned i;
   int psgrevision = setting_pce_psgrevision;

   /* Neither of the two: as the console has it */
   if (psgrevision != PSG_HUC6280 && psgrevision != PSG_HUC6280A)
      psgrevision  = IsSGX ? PSG_HUC6280A : PSG_HUC6280;

   for (i = 0xF8; i < 0xFC; i++)
   {
      HuCPU.ReadMap[i]  = BaseRAMRead;
      HuCPU.WriteMap[i] = BaseRAMWrite;
      HuCPU.FastMap[i]  = BaseRAM + (IsSGX ? (i & 0x3) * 8192 : 0);
      HuCPU.FastMapW[i] = HuCPU.FastMap[i];
   }

   HuCPU.ReadMap[0xFF]  = IORead;
   HuCPU.WriteMap[0xFF] = IOWrite;

   HuC6280_SetOverclock(setting_pce_overclocked);

   VCE_Init(IsSGX);
   VCE_SetVDCUnlimitedSprites(setting_pce_nospritelimit != 0);
   VCE_SetShowHorizOS(setting_pce_h_overscan != 0);

   PSG_Init(mixer, psgrevision);
   SetPSGVolume();

   SetResampler();

   if (PCE_IsCD)
      SetCDSettings();

   loaded = true;
   PCE_Power();
   PCE_CheatsChanged();

   return 1;
}

int PCE_Load(const uint8_t *data, size_t size, struct MDFNFILE *file,
      bool persistent, const char *ext)
{
   static const uint32_t sgx_crcs[] =
   {
      0xbebfe042,       /* Darius Plus */
      0x4c2126b0,       /* Aldynes */
      0x8c4588e2,       /* 1941 - Counter Attack */
      0x1f041166,       /* Madouou Granzort */
      0xb486a8ed,       /* Daimakaimura */
      0x3b13af61        /* Battle Ace */
   };

   unsigned i;
   uint32_t crc;

   /* Nothing but an optional copier header */
   if (!(size & ~(size_t)512) || !LoadCommonPre(false))
   {
      if (file)
         file_close(file);
      return 0;
   }

   if (!HuC_Load(data, size, file, persistent, SYSCARD_NONE, &crc))
      return 0;

   IsSGX = ext && string_is_equal_noncase(ext, "sgx");

   for (i = 0; i < sizeof(sgx_crcs) / sizeof(sgx_crcs[0]); i++)
      if (sgx_crcs[i] == crc)
         IsSGX = true;

   return LoadCommon();
}

/* Games Express has a system card of its own. Very half-assed, until (if) we
 * get code to read ISO-9660. */
static bool DetectGECD(cd_image_t *cd)
{
   static const uint32_t known_crcs[] =
   {
      0xd7b47c06,       /* AV Tanjou */
      0x86aec522,       /* Bishoujo Jyanshi [...] */
      0xc8d1b5ef,       /* CD Bishoujo [...] */
      0x0bdbde64        /* CD Pachisuro [...] */
   };

   unsigned i;
   uint32_t crc;
   uint8_t buf[CD_SECTOR_SIZE];
   const uint8_t *data;
   const TOC *toc = cd_image_toc(cd);

   /* That BIOS seems to always look at sector 0x10, but only if the first track
    * is a data track. */
   if (     toc->first_track != 1
         || !(toc->tracks[1].control & 0x4)
         || cd_image_read_data(cd, buf, 0x10, &data) != 1)
      return false;

   if (!memcmp(data + 0x8, "HACKER CD ROM SYSTEM", 0x14))
      return true;

   if (     memcmp(data + 0x01, "CD001", 0x5)
         || cd_image_read_data(cd, buf, 0x14, &data) != 1)
      return false;

   crc = encoding_crc32(0, data, 2048);

   for (i = 0; i < sizeof(known_crcs) / sizeof(known_crcs[0]); i++)
      if (known_crcs[i] == crc)
         return true;

   return false;
}

/* Looks at 16 bytes at offset 0x86A of all data tracks, assuming sectors in
 * mode 1. */
static bool DetectSGXCD(cd_image_t *cd)
{
   static const uint8_t magic[16] =
   {
      0x4D, 0x65, 0x64, 0x6E, 0x61, 0x66, 0x65, 0x6E,
      0x74, 0xAB, 0x90, 0x19, 0x42, 0x62, 0x7D, 0xE6
   };

   int track;
   uint8_t buf[CD_SECTOR_SIZE];
   const uint8_t *data;
   const TOC *toc = cd_image_toc(cd);

   for (track = toc->first_track; track <= toc->last_track; track++)
   {
      if (     (toc->tracks[track].control & 0x4)
            && cd_image_read_data(cd, buf, toc->tracks[track].lba + 1, &data) == 1
            && !memcmp(data + 0x6A, magic, sizeof(magic)))
         return true;
   }

   return false;
}

int PCE_LoadCD(cd_image_t *cd)
{
   static char path[PATH_MAX_LENGTH];
   const uint8_t *data;
   size_t size;
   struct MDFNFILE *fp    = NULL;
   const bool gecd        = DetectGECD(cd);
   const char *name       = gecd ? setting_pce_gecdbios : setting_pce_cdbios;

   if (!LoadCommonPre(true))
      return 0;

   if (*name)
   {
      strlcpy(path, retro_base_directory, sizeof(path));
      strlcat(path, "/", sizeof(path));
      strlcat(path, name, sizeof(path));

      if (!(fp = file_open(path)))
         MDFN_DispMessage("Firmware not found: '%s'", path);
      else if (!(fp->size & ~(int64_t)512))
      {
         MDFN_DispMessage("Firmware is empty: '%s'", path);
         file_close(fp);
         fp = NULL;
      }
   }

   if (fp)
   {
      data = fp->data;
      size = (size_t)fp->size;
   }
   /* Those discs only run with a card of their own. */
   else if (gecd)
      return 0;
   else
   {
      log_cb(RETRO_LOG_INFO, "Using the built-in system card.\n");
      data = SysCard_Init(&size);
   }

   if (!HuC_Load(data, size, fp, !fp,
            PCE_ACEnabled ? SYSCARD_ARCADE : SYSCARD_3, NULL))
      return 0;

   IsSGX    = DetectSGXCD(cd);
   PCE_IsCD = true;
   PCECD_Init(NULL, PCECDIRQCB, PCE_MASTER_CLOCK, mixer);

   SCSICD_SetDisc(true, NULL, true);
   SCSICD_SetDisc(false, cd, true);

   return LoadCommon();
}

void PCE_SetDisc(bool tray_open, cd_image_t *cd)
{
   SCSICD_SetDisc(tray_open, cd, false);
}

void PCE_CloseGame(void)
{
   HuC_Kill();
   mixer_free(mixer);
   mixer  = NULL;
   loaded = false;
}

/* RAM takes the value itself, every frame. Anything else is overridden where it
 * is read, by the last cheat for it. */
static uint8_t MDFN_FASTCALL CheatReadFunc(uint32_t A)
{
   size_t i;
   const cheat_patch_t *patches = cheats_get(&i);

   while (i--)
   {
      if (patches[i].addr == A)
         return patches[i].value;
   }

   return NonCheatPCERead[A >> 13](A);
}

static void ApplyRAMCheats(void)
{
   size_t i, count;
   const cheat_patch_t *patches = cheats_get(&count);

   for (i = 0; i < count; i++)
   {
      uint8_t *ram = HuCPU.FastMapW[patches[i].addr >> 13];

      if (ram)
         ram[patches[i].addr & 0x1FFF] = patches[i].value;
   }
}

void PCE_MapBank(unsigned bank, const uint8_t *data)
{
   /* Nothing writes there without a handler for it */
   if (CheatBank[bank])
      NonCheatFastRead[bank] = (uint8_t*)data;
   else
      HuCPU.FastMap[bank]    = (uint8_t*)data;
}

void PCE_CheatsChanged(void)
{
   size_t i, count;
   const cheat_patch_t *patches = cheats_get(&count);

   if (!loaded)
      return;

   for (i = 0; i < 0x100; i++)
   {
      if (CheatBank[i])
      {
         HuCPU.ReadMap[i] = NonCheatPCERead[i];
         HuCPU.FastMap[i] = NonCheatFastRead[i];
         CheatBank[i]     = false;
      }
   }

   for (i = 0; i < count; i++)
   {
      const unsigned bank = patches[i].addr >> 13;

      if (CheatBank[bank] || HuCPU.FastMapW[bank])
         continue;

      NonCheatPCERead[bank]  = HuCPU.ReadMap[bank];
      NonCheatFastRead[bank] = HuCPU.FastMap[bank];
      HuCPU.ReadMap[bank]    = CheatReadFunc;
      HuCPU.FastMap[bank]    = NULL;
      CheatBank[bank]        = true;
   }

   HuC6280_FlushMPRCache();
}

/* Moves every clock so that the CPU's stands at base, once all have caught up
 * with it. */
static void SetClockBase(uint32_t base)
{
   INPUT_AdjustTS((int32_t)base - (int32_t)HuCPU.timestamp);
   PSG_ResetTS(base / 3);

   if (PCE_IsCD)
      PCECD_ResetTS(base);

   VCE_ResetTS(base);
   HuC6280_SyncAndResetTimestamp(base);
}

void Emulate(EmulateSpecStruct *espec)
{
   bool done;
   bool start_frame    = true;

   espec->SoundBufSize = 0;

   ApplyRAMCheats();

   if (espec->VideoFormatChanged)
      VCE_SetPixelFormat(espec->CustomPalette, espec->CustomPaletteNumEntries);

   VCE_StartFrame(espec->surface, &espec->DisplayRect, espec->skip != 0);

   do
   {
      uint32_t samples, rest;

      INPUT_Frame(start_frame);
      start_frame = false;

      done        = VCE_RunPartial();

      samples     = HuCPU.timestamp / 12;
      rest        = HuCPU.timestamp % 12;

      PSG_Update(HuCPU.timestamp / 3);

      PCE_TimestampBase += samples * 12;
      if (samples > 65536)
         samples = 65536;

      if (espec->SoundBuf)
         espec->SoundBufSize += (int32_t)mixer_run(mixer, samples,
               espec->SoundBuf + espec->SoundBufSize * 2,
               espec->SoundBufMaxSize - espec->SoundBufSize);
      else
         mixer_skip(mixer, samples);

      SetClockBase(rest);
   } while (!done);

   VCE_EndFrame(&espec->DisplayRect);
}

static int machine_state(StateMem *sm, int load, int data_only)
{
   static uint32_t clock_base;

   static SFORMAT StateRegs[] =
   {
      SFARRAY(BaseRAM, sizeof(BaseRAM)),
      SFVAR(PCE_TimestampBase),
      SFVAR(clock_base),
      SFEND
   };

   int ret;

   StateRegs[0].size = IsSGX ? 32768 : 8192;

   /* What is left of a sound sample at the end of a frame */
   clock_base = HuCPU.timestamp;

   ret  = MDFNSS_StateAction(sm, load, data_only, StateRegs, "MAIN", false);
   ret &= HuC6280_StateAction(sm, load, data_only);
   ret &= VCE_StateAction(sm, load, data_only);
   ret &= PSG_StateAction(sm, load, data_only);
   ret &= INPUT_StateAction(sm, HuCPU.timestamp, load, data_only);
   ret &= HuC_StateAction(sm, load, data_only);
   if (HuCPU.Trap && (!load || MDFNSS_HasSection(sm, "SYSCARD")))
      ret &= SysCard_StateAction(sm, load, data_only);

   if (load)
      SetClockBase(clock_base % 12);

   return ret;
}

/* One that was saved with a real system card while this is the built-in one, or
 * the other way around. What each does in the middle of a call is its own, so
 * that this is not always possible. Then the game goes on as it was. */
static int load_from_other_card(StateMem *sm, int data_only)
{
   StateMem kept;
   int ret           = 0;
   const bool ours   = HuCPU.Trap != NULL;

   memset(&kept, 0, sizeof(kept));
   if (!MDFNSS_SaveSM(&kept) || !(kept.data = (uint8_t*)malloc(kept.len)))
      return 0;
   kept.capacity     = kept.len;
   kept.loc          = 0;
   kept.len          = 0;

   if (MDFNSS_SaveSM(&kept))
   {
      if (ours)
         SysCard_Power();
      ret            = machine_state(sm, 1, data_only)
         && (ours || SysCard_StateAction(sm, 1, data_only))
         && SysCard_ChangeCard(ours);

      if (!ret)
      {
         MDFN_DispMessage("This state needs the system card it was saved with");
         kept.loc    = 0;
         MDFNSS_LoadSM(&kept);
      }
   }

   free(kept.data);
   return ret;
}

int StateAction(StateMem *sm, int load, int data_only)
{
   if (     load && PCE_IsCD
         && MDFNSS_HasSection(sm, "SYSCARD") != (HuCPU.Trap != NULL))
      return load_from_other_card(sm, data_only);

   return machine_state(sm, load, data_only);
}

void PCE_Power(void)
{
   memset(BaseRAM, 0x00, sizeof(BaseRAM));
   PCE_TimestampBase = 0;

   HuC6280_Power();
   if (HuCPU.Trap)
      SysCard_Power();
   VCE_Reset();
   PSG_Power(HuCPU.timestamp / 3);
   HuC_Power();
   PCEINPUT_Power();

   if (PCE_IsCD)
      VCE_SetCDEvent(PCECD_Power(HuCPU.timestamp));
}

void SettingsChanged(void)
{
   if (     setting_pce_sound_resample
         && resamp_quality != setting_pce_resamp_quality)
      SetResampler();

   if (PCE_IsCD)
      SetCDSettings();
   SetPSGVolume();

   HuC6280_SetOverclock(setting_pce_overclocked);

   VCE_SetVDCUnlimitedSprites(setting_pce_nospritelimit != 0);
   VCE_SetShowHorizOS(setting_pce_h_overscan != 0);
}
