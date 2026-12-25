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

#include "pce.h"
#include "vce.h"
#include <encodings/crc32.h>
#include "input.h"
#include "huc.h"
#include "pcecd.h"
#include "../hw_sound/pce_psg/pce_psg.h"
#include "../cdrom/scsicd.h"
#include "tsushin.h"
#include "../hw_misc/arcade_card/arcade_card.h"
#include "cheats.h"
#include "../cdrom/cdromif.h"
#include "../FileStream.h"
#include "../sound/OwlResampler.h"

extern std::string retro_base_directory;

static std::vector<CDIF*> *cdifs = NULL;

HuC6280 HuCPU;

VCE *vce = NULL;

static PCE_PSG *psg = NULL;

extern ArcadeCard *arcade_card;	// Bah, lousy globals.

static OwlBuffer* HRBufs[2] = { NULL, NULL };
static RavenBuffer* ADPCMBuf = NULL;
static RavenBuffer* CDDABufs[2] = { NULL, NULL };
static OwlResampler* HRRes = NULL;

static bool SetSoundRate(double rate);

static void Cleanup(void);

bool PCE_ACEnabled;
uint64 PCE_TimestampBase;	// Only used with the debugger for the time being.

static bool IsSGX;

bool PCE_IsSGX(void)
{
	return(IsSGX);
}

uint8 BaseRAM[32768]; // 8KB for PCE, 32KB for Super Grafx

// How the banks that cheats override reads of are read otherwise
static HuC6280::readfunc NonCheatPCERead[0x100];
static uint8 *NonCheatFastRead[0x100];
static bool CheatBank[0x100];

static DECLFR(PCEBusRead)
{
	return(0xFF);
}

static DECLFW(PCENullWrite)
{
}

static DECLFR(BaseRAMReadSGX)
{
	return(BaseRAM[A & 0x7FFF]);
}

static DECLFW(BaseRAMWriteSGX)
{
	BaseRAM[A & 0x7FFF] = V;
}

static DECLFR(BaseRAMRead)
{
	return(BaseRAM[A & 0x1FFF]);
}

static DECLFW(BaseRAMWrite)
{
	BaseRAM[A & 0x1FFF] = V;
}

static DECLFR(IORead)
{
	A &= 0x1FFF;

	switch(A & 0x1c00)
	{
		case 0x0000:
			HuCPU.StealCycle(); 
			return(vce->ReadVDC(A));

		case 0x0400:
			HuCPU.StealCycle(); 
			return(vce->Read(A));

		case 0x0800:
			if(HuCPU.InBlockMove())
				return(0);
			return(HuCPU.GetIODataBuffer());

		case 0x0c00:
			if(HuCPU.InBlockMove())
				return(0);
			{
				uint8 ret = HuCPU.TimerRead(A, 0);
				HuCPU.SetIODataBuffer(ret);
				return(ret);
			}

		case 0x1000:
			if(HuCPU.InBlockMove())
				return(0);
			{
				uint8 ret = INPUT_Read(HuCPU.Timestamp(), A);
				HuCPU.SetIODataBuffer(ret);
				return(ret);
			}

		case 0x1400:
			if(HuCPU.InBlockMove())
				return(0);
			{
				uint8 ret = HuCPU.IRQStatusRead(A, 0);
				HuCPU.SetIODataBuffer(ret);
				return(ret);
			}

		case 0x1800:
			if(IsTsushin)
				return(PCE_TsushinRead(A));
	
			if(!PCE_IsCD)
				break;
			if((A & 0x1E00) == 0x1A00)
			{
				if(arcade_card)
					return(arcade_card->Read(A, 0));
				else
					return(0);
			}
			else
			{
				int32 next_cd_event;
				uint8 ret;

				ret = PCECD_Read(HuCPU.Timestamp(), A, next_cd_event, 0);

				vce->SetCDEvent(next_cd_event);

				return(ret);
			}

		case 0x1C00:
			break; // Expansion
	}

	return(0xFF);
}

static DECLFW(IOWrite)
{
	switch(A & 0x1c00)
	{
		case 0x0000:
			HuCPU.StealCycle();
			vce->WriteVDC(A & 0x80001FFF, V);
			break;

		case 0x0400:
			HuCPU.StealCycle(); 
			vce->Write(A & 0x1FFF, V);
			break;

		case 0x0800:
			HuCPU.SetIODataBuffer(V); 
			psg->Write(HuCPU.Timestamp() / 3, A & 0x1FFF, V);
			break;

		case 0x0c00:
			HuCPU.SetIODataBuffer(V);
			HuCPU.TimerWrite(A & 0x1FFF, V);
			break;

		case 0x1000:
			HuCPU.SetIODataBuffer(V);
			INPUT_Write(HuCPU.Timestamp(), A & 0x1FFF, V);
			break;

		case 0x1400:
			HuCPU.SetIODataBuffer(V);
			HuCPU.IRQStatusWrite(A & 0x1FFF, V);
			break;

		case 0x1800:
			if(IsTsushin)
					PCE_TsushinWrite(A & 0x1FFF, V);
	
			if(!PCE_IsCD)
				break;

			if((A & 0x1E00) == 0x1A00)
			{
				if(arcade_card)
					arcade_card->Write(A& 0x1FFF, V);
			}
			else
			{
				int32 next_cd_event = PCECD_Write(HuCPU.Timestamp(), A & 0x1FFF, V);

				vce->SetCDEvent(next_cd_event);
			}

			break;

		case 0x1C00:
			break;
	}
}

static void PCECDIRQCB(bool asserted)
{
	if(asserted)
		HuCPU.IRQBegin(HuC6280::IQIRQ2);
	else
		HuCPU.IRQEnd(HuC6280::IQIRQ2);
}

static int LoadCommon(void);
static void LoadCommonPre(void);

static void SetCDSettings(void)
{
	double cdpsgvolume;
	PCECD_Settings cd_settings;
	memset(&cd_settings, 0, sizeof(PCECD_Settings));

	cdpsgvolume = (double)setting_pce_cdpsgvolume / 100;
	cd_settings.CDDA_Volume = (double)setting_pce_cddavolume / 100;
	cd_settings.ADPCM_Volume = (double)setting_pce_adpcmvolume / 100;
	cd_settings.ADPCM_ExtraPrecision = setting_pce_adpcmextraprec;
	cd_settings.CD_Speed = setting_pce_cdspeed;

	PCECD_SetSettings(&cd_settings);
	psg->SetVolume(0.678 * cdpsgvolume);
}

static const struct
{
	uint32 crc;
	const char* name;
} sgx_table[] = 
{
	{ 0xbebfe042, "Darius Plus", },
	{ 0x4c2126b0, "Aldynes" },
	{ 0x8c4588e2, "1941 - Counter Attack" },
	{ 0x1f041166, "Madouou Granzort" },
	{ 0xb486a8ed, "Daimakaimura" },
	{ 0x3b13af61, "Battle Ace" },
	{ 0, "" }
};

MDFN_COLD int PCE_Load(const uint8_t *data, size_t size, struct MDFNFILE *file, bool persistent, const char *ext)
{
	uint32 crc;

	// Nothing but an optional copier header
	if(!(size & ~(size_t)512))
	{
		if(file)
			file_close(file);
		return 0;
	}

	IsSGX = false;

	LoadCommonPre();

	crc = HuC_Load(data, size, file, persistent);

	if(ext && !strcasecmp(ext, "sgx"))
		IsSGX = true;
	else
	{
		unsigned lcv;
		for(lcv = 0; sgx_table[lcv].crc; lcv++)
		{
			if(sgx_table[lcv].crc == crc)
			{
				IsSGX = true;
				break;
			}
		}
	}

	return LoadCommon();
}

static MDFN_COLD void LoadCommonPre(void)
{
	// Initialize sound buffers
	for(unsigned ch = 0; ch < 2; ch++)
		HRBufs[ch] = new OwlBuffer();

	// FIXME:  Make these globals less global!
	PCE_ACEnabled = setting_pce_arcadecard;

	HuCPU.Init(0);

	for(int x = 0; x < 0x100; x++)
	{
		HuCPU.SetFastRead(x, NULL);
		HuCPU.SetFastWrite(x, NULL);
		HuCPU.SetReadHandler(x, PCEBusRead);
		HuCPU.SetWriteHandler(x, PCENullWrite);
	}

	memset(CheatBank, 0, sizeof(CheatBank));
}

static MDFN_COLD int LoadCommon(void)
{ 
	int i;
	const uint32 vram_size = 32768;

	vce = new VCE(IsSGX, vram_size);
	vce->SetVDCUnlimitedSprites(setting_pce_nospritelimit);

	for(i = 0xF8; i < 0xFC; i++)
	{
		HuCPU.SetReadHandler(i, IsSGX ? BaseRAMReadSGX : BaseRAMRead);
		HuCPU.SetWriteHandler(i, IsSGX ? BaseRAMWriteSGX : BaseRAMWrite);

		HuCPU.SetFastRead(i, BaseRAM + (IsSGX ? (i & 0x3) * 8192 : 0));
		HuCPU.SetFastWrite(i, BaseRAM + (IsSGX ? (i & 0x3) * 8192 : 0));
	}

	HuCPU.SetReadHandler(0xFF, IORead);
	HuCPU.SetWriteHandler(0xFF, IOWrite);
	
	HuCPU.SetOverclock(setting_pce_overclocked);

	int psgrevision = setting_pce_psgrevision;

	if(psgrevision == PCE_PSG::_REVISION_COUNT)
	{
		psgrevision = IsSGX ? PCE_PSG::REVISION_HUC6280A : PCE_PSG::REVISION_HUC6280;
	}

	psg = new PCE_PSG(HRBufs[0]->Buf(), HRBufs[1]->Buf(), psgrevision);

	psg->SetVolume(1.0);

	if(PCE_IsCD)
		SetCDSettings();

	PCEINPUT_Init();

	PCE_Power();

	PCE_CheatsChanged();

	vce->SetShowHorizOS(setting_pce_h_overscan); 

	return(1);
}

static bool DetectGECD(CDIF *cdiface)	// Very half-assed detection until(if) we get ISO-9660 reading code.
{
	uint8 raw_sector[2352 + 96];
	const uint8 *sector_buffer = raw_sector + CDIF::DataOffset(1);
	TOC toc;

	cdiface->ReadTOC(&toc);

	// Now, test for the Games Express CD games.  The GE BIOS seems to always look at sector 0x10, but only if the first track is a
	// data track.
	if(toc.first_track == 1 && (toc.tracks[1].control & 0x4))
	{
		if(cdiface->ReadDataSector(raw_sector, 0x10) == 1)
		{
			if(!memcmp((char *)sector_buffer + 0x8, "HACKER CD ROM SYSTEM", 0x14))
				return(true);

			if(!memcmp((char *)sector_buffer + 0x01, "CD001", 0x5))
			{
				if(cdiface->ReadDataSector(raw_sector, 0x14) == 1)
				{
					static const uint32 known_crcs[] =
					{
						0xd7b47c06,	// AV Tanjou
						0x86aec522,	// Bishoujo Jyanshi [...]
						0xc8d1b5ef,	// CD Bishoujo [...]
						0x0bdbde64,	// CD Pachisuro [...]
					};
					uint32 zecrc = encoding_crc32(0, sector_buffer, 2048);

					for(unsigned int i = 0; i < sizeof(known_crcs) / sizeof(uint32); i++)
						if(known_crcs[i] == zecrc)
							return(true);
				}
			}
		}
	}

	return(false);
}

static MDFN_COLD bool DetectSGXCD(std::vector<CDIF*>* CDInterfaces)
{
	CDIF *cdiface = (*CDInterfaces)[0];
	TOC toc;
	uint8 raw_sector[2352 + 96];
	const uint8 *sector_buffer = raw_sector + CDIF::DataOffset(1);
	bool ret = false;

	cdiface->ReadTOC(&toc);

	// Check all data tracks for the 16-byte magic(4D 65 64 6E 61 66 65 6E 74 AB 90 19 42 62 7D E6) at offset 0x86A(assuming mode 1 sectors).
	for(int32 track = toc.first_track; track <= toc.last_track; track++)
	{
		if(toc.tracks[track].control & 0x4)
		{
			if(cdiface->ReadDataSector(raw_sector, toc.tracks[track].lba + 1) != 1)
				continue;

			if(MDFN_de64msb(&sector_buffer[0x6A]) == 0x4D65646E6166656EULL && MDFN_de64msb(&sector_buffer[0x6A + 8]) == 0x74AB901942627DE6ULL)
				ret = true;
		}
	}

	return ret;
}

MDFN_COLD int PCE_LoadCD(std::vector<CDIF *> *CDInterfaces)
{
	IsSGX = DetectSGXCD(CDInterfaces);

	LoadCommonPre();

	std::string bios_path = retro_base_directory + "/" + (DetectGECD((*CDInterfaces)[0]) ? setting_pce_gecdbios : setting_pce_cdbios);

	MDFNFILE *fp = file_open(bios_path.c_str());
	if (!fp)
	{
		MDFN_DispMessage("Firmware not found: '%s'", bios_path.c_str());
		return 0;
	}

	if(!(fp->size & ~(int64)512))
	{
		MDFN_DispMessage("Firmware is empty: '%s'", bios_path.c_str());
		file_close(fp);
		return 0;
	}

	HuC_Load(fp->data, fp->size, fp, false, false, PCE_ACEnabled ? SYSCARD_ARCADE : SYSCARD_3);

	ADPCMBuf = new RavenBuffer();
	for(unsigned lr = 0; lr < 2; lr++)
		CDDABufs[lr] = new RavenBuffer();

	PCE_IsCD = 1;
	PCECD_Init(NULL, PCECDIRQCB, PCE_MASTER_CLOCK, ADPCMBuf->Buf(), CDDABufs[0]->Buf(), CDDABufs[1]->Buf());

	cdifs = CDInterfaces;

	SCSICD_SetDisc(true, NULL, true);
	SCSICD_SetDisc(false, (*cdifs)[0], true);

	return LoadCommon();
}

static MDFN_COLD void Cleanup(void)
{
	if(PCE_IsCD)
		PCECD_Close();

	HuC_Kill();

	if(vce)
	{
		delete vce;
		vce = NULL;
	}

	if(psg)
	{
		delete psg;
		psg = NULL;
	}

	for(unsigned ch = 0; ch < 2; ch++)
	{
		if(HRBufs[ch])
		{
			delete HRBufs[ch];
			HRBufs[ch] = NULL;
		}

		if(CDDABufs[ch])
		{
			delete CDDABufs[ch];
			CDDABufs[ch] = NULL;
		}
	}

	if(ADPCMBuf)
	{
		delete ADPCMBuf;
		ADPCMBuf = NULL;
	}

	if(HRRes)
	{
		delete HRRes;
		HRRes = NULL;
	}
}

MDFN_COLD void PCE_CloseGame(void)
{
	Cleanup();
}

// RAM takes the value itself, every frame. Anything else is overridden where it is read, by the last cheat for it.
static DECLFR(CheatReadFunc)
{
	size_t i;
	const cheat_patch_t *patches = cheats_get(&i);

	while(i--)
	{
		if(patches[i].addr == A)
			return(patches[i].value);
	}

	return(NonCheatPCERead[A >> 13](A));
}

static void ApplyRAMCheats(void)
{
	size_t i, count;
	const cheat_patch_t *patches = cheats_get(&count);

	for(i = 0; i < count; i++)
	{
		uint8 *ram = HuCPU.GetFastWrite(patches[i].addr >> 13);

		if(ram)
			ram[patches[i].addr & 0x1FFF] = patches[i].value;
	}
}

void PCE_CheatsChanged(void)
{
	size_t i, count;
	const cheat_patch_t *patches = cheats_get(&count);

	// No game
	if(!vce)
		return;

	for(i = 0; i < 0x100; i++)
	{
		if(CheatBank[i])
		{
			HuCPU.SetReadHandler(i, NonCheatPCERead[i]);
			HuCPU.SetFastRead(i, NonCheatFastRead[i]);
			CheatBank[i] = false;
		}
	}

	for(i = 0; i < count; i++)
	{
		const unsigned bank = patches[i].addr >> 13;

		if(CheatBank[bank] || HuCPU.GetFastWrite(bank))
			continue;

		NonCheatPCERead[bank] = HuCPU.GetReadHandler(bank);
		NonCheatFastRead[bank] = HuCPU.GetFastRead(bank);
		HuCPU.SetReadHandler(bank, CheatReadFunc);
		HuCPU.SetFastRead(bank, NULL);
		CheatBank[bank] = true;
	}

	HuCPU.FlushMPRCache();
}

static EmulateSpecStruct *es;
void Emulate(EmulateSpecStruct *espec)
{
	es = espec;

	espec->SoundBufSize = 0;

	ApplyRAMCheats();

	if(espec->VideoFormatChanged)
		vce->SetPixelFormat(espec->CustomPalette, espec->CustomPaletteNumEntries);

	if(espec->SoundFormatChanged)
		SetSoundRate(espec->SoundRate);

	vce->StartFrame(espec->surface, &espec->DisplayRect, espec->skip);

	bool rp_rv;
	bool start_frame = true;

	do
	{
		assert(HuCPU.Timestamp() < 12);

		INPUT_Frame(start_frame);

		do
		{
			rp_rv = vce->RunPartial();
		} while(espec->NeedSoundReverse && !rp_rv);

		const uint32 end_timestamp = HuCPU.Timestamp();
		const uint32 end_timestamp_div12 = end_timestamp / 12;
		const uint32 end_timestamp_mod12 = end_timestamp % 12;

		INPUT_AdjustTS((int32)end_timestamp_mod12 - (int32)end_timestamp);	// Careful with this!

		psg->Update(end_timestamp / 3);
		psg->ResetTS(end_timestamp_mod12 / 3);

		HuC_Update(end_timestamp);
		HuC_ResetTS(end_timestamp_mod12);

		const unsigned rsc = min_T<unsigned>(65536, end_timestamp_div12);
		int32 new_sc;

		if(ADPCMBuf)
			PCECD_ProcessADPCMBuffer(rsc);

		for(unsigned ch = 0; ch < 2; ch++)
		{
			if(HRRes)
			{
				//
				// These filter parameters cause much less of a lowpass and much much less of a highpass filter effect than what I've tested on my Turbo Duo,
				// but I think it's probably broken(in need of capacitor replacements).
				// 
				HRBufs[ch]->Integrate(rsc, ADPCMBuf, CDDABufs[ch]);
			}

			if(espec->SoundBuf && HRRes)
			{
				new_sc = HRRes->Resample(HRBufs[ch], rsc, espec->SoundBuf + (espec->SoundBufSize * 2) + ch, espec->SoundBufMaxSize - espec->SoundBufSize, espec->NeedSoundReverse);
			}
			else
			{
				HRBufs[ch]->ResampleSkipped(rsc);
				new_sc = 0;
			}
		}

		espec->NeedSoundReverse = false;

		if(ADPCMBuf)
			ADPCMBuf->Finish(rsc);

		if(CDDABufs[0])
		{
			CDDABufs[0]->Finish(rsc);
			CDDABufs[1]->Finish(rsc);
		}

		espec->SoundBufSize += new_sc;

		if(PCE_IsCD)
			PCECD_ResetTS(end_timestamp_mod12);

		vce->ResetTS(end_timestamp_mod12);

		HuCPU.SyncAndResetTimestamp(end_timestamp_mod12);

		//
		//
		//
		PCE_TimestampBase += end_timestamp - end_timestamp_mod12;

		if(!rp_rv)
			MDFN_MidSync(espec);
		
		
		start_frame = false;
	} while(!rp_rv);

	vce->EndFrame(&espec->DisplayRect);
}

int StateAction(StateMem *sm, int load, int data_only)
{
	SFORMAT StateRegs[] =
	{
		SFARRAY(BaseRAM, IsSGX ? 32768 : 8192),
		SFVAR(PCE_TimestampBase),

		SFEND
	};

	int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "MAIN", false);

	ret &= HuCPU.StateAction(sm, load, data_only);
	ret &= vce->StateAction(sm, load, data_only);
	ret &= psg->StateAction(sm, load, data_only);
	ret &= INPUT_StateAction(sm, load, data_only);
	ret &= HuC_StateAction(sm, load, data_only);
	
	return ret;
}

void PCE_Power(void)
{
	memset(BaseRAM, 0x00, sizeof(BaseRAM));

	HuCPU.Power();
	PCE_TimestampBase = 0;	// FIXME, move to init.
	const int32 timestamp = HuCPU.Timestamp();

	vce->Reset(timestamp);
	psg->Power(timestamp / 3);

	HuC_Power();

	PCEINPUT_Power(timestamp);

	if(PCE_IsCD)
		vce->SetCDEvent(PCECD_Power(timestamp));
}

void DoSimpleCommand(int cmd)
{
	switch(cmd)
	{
		case MDFN_MSC_RESET: PCE_Power(); break;
		case MDFN_MSC_POWER: PCE_Power(); break;
	}
}

static void SetLayerEnableMask(uint64 mask)
{
	vce->SetLayerEnableMask(mask);
}

static bool SetSoundRate(double rate)
{
	if(HRRes)
	{
		delete HRRes;
		HRRes = NULL;
	}

	if(rate > 0)
	{
		uint8_t i;
		HRRes = new OwlResampler(PCE_MASTER_CLOCK / 12, rate, 0.0000009, 20, setting_pce_resamp_quality);
		for(i = 0; i < 2; i++)
			HRRes->ResetBufResampState(HRBufs[i]);
	}

	return(true);
}

void SettingsChanged(void)
{
	if(PCE_IsCD)
		SetCDSettings();

	PCEINPUT_SettingChanged("input");

	HuCPU.SetOverclock(setting_pce_overclocked);

	vce->SetVDCUnlimitedSprites(setting_pce_nospritelimit);
	vce->SetShowHorizOS(setting_pce_h_overscan);
}
