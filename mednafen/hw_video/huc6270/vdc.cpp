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

/* VDC emulation */

#include <mednafen/mednafen.h>
#include <mednafen/video.h>

#include <math.h>
#include "vdc.h"

#define ULE_BG		1
#define ULE_SPR		2

static const unsigned int bat_width_tab[4] = { 32, 64, 128, 128 };
static const unsigned int bat_width_shift_tab[4] = { 5, 6, 7, 7 };
static const unsigned int bat_height_tab[2] = { 32, 64 };

// The eight pixels a bitplane byte stands for, one per byte in memory order,
// left to right and mirrored. A row of pixels is the OR of its four planes.
static uint64 plane_lut[256];
static uint64 plane_lut_flip[256];

static void InitPlaneLUT(void)
{
	unsigned i, x;

	for(i = 0; i < 256; i++)
	{
		uint8 row[8];
		uint8 flip[8];

		for(x = 0; x < 8; x++)
		{
			row[7 - x] = (i >> x) & 1;
			flip[x]    = (i >> x) & 1;
		}

		memcpy(&plane_lut[i], row, 8);
		memcpy(&plane_lut_flip[i], flip, 8);
	}
}

#define PLANES_TO_ROW(lut, p0, p1, p2, p3) \
	((lut)[p0] | ((lut)[p1] << 1) | ((lut)[p2] << 2) | ((lut)[p3] << 3))

void VDC::FixTileCache(uint16 A)
{
	const uint16 *row = &VRAM[A & ~8];
	const uint32 bitplane01 = row[0];
	const uint32 bitplane23 = row[8];

	bg_tile_cache[A >> 4][A & 7] = PLANES_TO_ROW(plane_lut,
			bitplane01 & 0xFF, bitplane01 >> 8,
			bitplane23 & 0xFF, bitplane23 >> 8);
}

// Some virtual vdc macros to make code simpler to read
#define M_vdc_HSW	(HSR & 0x1F)		// Horizontal Synchro Width
#define M_vdc_HDS	((HSR >> 8) & 0x7F) // Horizontal Display Start
#define M_vdc_HDW	(HDR & 0x7F)		// Horizontal Display Width
#define M_vdc_HDE	((HDR >> 8) & 0x7F) // Horizontal Display End

#define M_vdc_VSW	(VSR & 0x1F)		// Vertical synchro width
#define M_vdc_VDS	((VSR >> 8) & 0xFF) // Vertical Display Start
#define M_vdc_VDW	(VDR & 0x1FF)		// Vertical Display Width(Height? :b)
#define M_vdc_VCR	(VCR & 0xFF)

#define M_vdc_EX	((CR >> 4) & 0x3)
#define M_vdc_TE	((CR >> 8) & 0x3)

#define VDCS_CR		0x01 // Sprite #0 collision interrupt occurred
#define VDCS_OR		0x02 // sprite overflow "" ""
#define VDCS_RR		0x04 // RCR             ""  ""
#define VDCS_DS		0x08 // VRAM to SAT DMA completion interrupt occurred
#define VDCS_DV		0x10 // VRAM to VRAM DMA completion interrupt occurred
#define VDCS_VD		0x20 // Vertical blank interrupt occurred
#define VDCS_BSY	0x40 // VDC is waiting for a CPU access slot during the active display area??

uint32 VDC::GetRegister(const unsigned int id)
{
	uint32 value = 0xDEADBEEF;

	switch(id)
	{
	case GSREG_SELECT:
		value = select;
		break;

	case GSREG_STATUS:
		value = status;
		break;

	case GSREG_MAWR:
		value = MAWR;
		break;

	case GSREG_MARR:
		value = MARR;
		break;

	case GSREG_CR:
		value = CR;
		break;

	case GSREG_RCR:
		value = RCR;
		break;

	case GSREG_BXR:
		value = BXR;
		break;

	case GSREG_BYR:
		value = BYR;
		break;

	case GSREG_MWR:
		value = MWR;
		break;

	case GSREG_HSR:
		value = HSR;
		break;

	case GSREG_HDR:
		value = HDR;
		break;


	case GSREG_VSR:
		value = VSR;
		break;

	case GSREG_VDR:
		value = VDR;
		break;

	case GSREG_VCR:
		value = VCR;
		break;

	case GSREG_DCR:
		value = DCR;
		break;

	case GSREG_SOUR:
		value = SOUR;
		break;

	case GSREG_DESR:
		value = DESR;
		break;

	case GSREG_LENR:
		value = LENR;
		break;

	case GSREG_DVSSR:
		value = DVSSR;
		break;
	}

	return(value);
}

void VDC::SetRegister(const unsigned int id, const uint32 value)
{
	switch(id)
	{
	default: break;

	case GSREG_STATUS:
		status = value & 0x3F;
		break;

	case GSREG_SELECT:
		select = value & 0x1F;
		break;

	case GSREG_MAWR:
		MAWR = value & 0xFFFF;
		break;

	case GSREG_MARR:
		MARR = value & 0xFFFF;
		break;

	case GSREG_CR:
		CR = value & 0xFFFF;
		break;

	case GSREG_RCR:
		RCR = value & 0x3FF;
		break;

	case GSREG_BXR:
		BXR = value & 0x3FF;
		break;

	case GSREG_BYR:
		BYR = value & 0x1FF;
		break;

	case GSREG_MWR:
		MWR = value & 0xFFFF;
		break;

	case GSREG_HSR:
		HSR = value & 0xFFFF;
		break;

	case GSREG_HDR:
		HDR = value & 0xFFFF;
		break;

	case GSREG_VSR:
		VSR = value & 0xFFFF;
		break;

	case GSREG_VDR:
		VDR = value & 0xFFFF;
		break;

	case GSREG_VCR:
		VCR = value & 0xFFFF;
		break;

	case GSREG_DCR:
		DCR = value & 0xFFFF;
		break;

	case GSREG_SOUR:
		SOUR = value & 0xFFFF;
		break;

	case GSREG_DESR:
		DESR = value & 0xFFFF;
		break;

	case GSREG_LENR:
		LENR = value & 0xFFFF;
		break;

	case GSREG_DVSSR:
		DVSSR = value & 0xFFFF;
		break;
	}
}

void VDC::SetLayerEnableMask(uint64 mask)
{
	userle = mask;
}

void VDC::RunSATDMA(int32 cycles, bool force_completion)
{
	assert(sat_dma_counter > 0);

	if(force_completion)
		cycles = sat_dma_counter;

	sat_dma_counter -= cycles;
	if(sat_dma_counter <= 0)
	{
		if(DCR & 0x01)
		{
			status |= VDCS_DS;
			IRQHook(true);
		}
		CheckAndCommitPending();
		burst_mode = true;
	}
}

void VDC::RunDMA(int32 cycles, bool force_completion)
{
	int num_transfers = 0;

	if(force_completion)
	{
		VDMA_CycleCounter = 0;

		num_transfers = 65536 * 2;
	}
	else
	{
		VDMA_CycleCounter += cycles;
		num_transfers = VDMA_CycleCounter >> 1;
		VDMA_CycleCounter -= num_transfers << 1;
	}

	while(num_transfers--)
	{
		if(!DMAReadWrite)
			DMAReadBuffer = VRAM[SOUR];
		else
		{
			if(DESR < VRAM_Size)
			{
				VRAM[DESR] = DMAReadBuffer;
				FixTileCache(DESR);
			}

			SOUR += (((DCR & 0x4) >> 1) ^ 2) - 1;
			DESR += (((DCR & 0x8) >> 2) ^ 2) - 1;
			LENR--;

			if(LENR == 0xFFFF)  // DMA is done.
			{
				DMARunning = 0;	// Clear this BEFORE CheckAndCommitPending()

				CheckAndCommitPending();

				if(DCR & 0x02)
				{
					status |= VDCS_DV;
					IRQHook(true);
				}
				break;
			}
		}
		DMAReadWrite ^= 1;
	}
}

/*
<RyphZomb> ChrlyMac: Was it you who determined exactly how many VDC clocks the SAT DMA took?
<RyphZomb> I know someone did, but I can't remember the results...
<ChrlyMac> 1024
<ChrlyMac> It happens at the VDW->VCR transition
*/

void VDC::IncRCR(void)
{
	if(NeedBGYInc)
	{
		NeedBGYInc = false;
		if(0 == RCRCount)
			BG_YMoo = BYR;
		else
			BG_YMoo++;
	}

	NeedBGYInc = true;
	RCRCount++;

	VPhaseCounter--;

	if(VPhaseCounter <= 0)
	{
		VPhase = (VPhase + 1) % VPHASE_COUNT;
		switch(VPhase)
		{
		case VPHASE_VDS:
			VPhaseCounter = VDS_cache + 2;
			break;

		case VPHASE_VDW:
			VPhaseCounter = VDW_cache + 1;
			//BG_YMoo = BYR - 1;
			RCRCount = 0;
			burst_mode = !(CR & 0xC0);
			NeedVBIRQTest = true;
			NeedSATDMATest = true;

			if(!burst_mode)
			{
				if(sat_dma_counter > 0)
				{
					sat_dma_counter = 0;
					CheckAndCommitPending();
				}
				if(DMARunning)
				{
					DMARunning = false;
					CheckAndCommitPending();
				}
			}
			break;

	   case VPHASE_VCR:
			VPhaseCounter = VCR_cache;
			break;

	   case VPHASE_VSW:
			VPhaseCounter = VSW_cache + 1;
			MWR_cache = MWR;
			VDS_cache = M_vdc_VDS;
			VSW_cache = M_vdc_VSW;
			VDW_cache = M_vdc_VDW;
			VCR_cache = M_vdc_VCR;
			break;
		}
	}

	if(VPhase == VPHASE_VDW && !burst_mode)
	{
		FetchSpriteData();
	}

	if((int)RCRCount == ((int)RCR - 0x40) && (CR & 0x04))
	{
		status |= VDCS_RR;
		IRQHook(true);
	}
}

void VDC::DoVBIRQTest(void)
{
	if(CR & 0x08)
	{
		status |= VDCS_VD;
		IRQHook(true);
	}
}

static const int Cycles_Between_RCRIRQ_And_HDWEnd = 4;

int VDC::TimeFromHDSStartToBYRLatch(void)
{
	int ret = 1;
	if(HDS_cache > 2)
		ret += ((HDS_cache + 1) * 8) - 24 + 2;
	return(ret);
}

int VDC::TimeFromBYRLatchToBXRLatch(void)
{
	int ret = 2;

	if(HDS_cache > 2)
		ret = 1;

	return(ret);
}

void VDC::HDS_Start(void)
{
	if(NeedRCRInc)
	{
		IncRCR();
		NeedRCRInc = false;
	}

	if(sprite_cg_fetch_counter > 0)
	{
		sprite_cg_fetch_counter = 0;
		CheckAndCommitPending();
	}

	HSW_cache = M_vdc_HSW;
	HDS_cache = M_vdc_HDS;
	HDW_cache = M_vdc_HDW;
	HDE_cache = M_vdc_HDE;

	CR_cache = CR;

	HPhase = HPHASE_HDS;
	HPhaseCounter = TimeFromHDSStartToBYRLatch();
}

int32 VDC::HSync(bool hb)
{
	if(M_vdc_EX)
	{
		in_exhsync = 0;
		return(CalcNextEvent());
	}
	in_exhsync = hb;

	if(hb) // Going into hsync
	{
		mystery_counter = 48;
		mystery_phase = false;
	}
	else // Leaving hsync
	{
		HPhase = HPHASE_HSW;
		HPhaseCounter = 8;

		//HDS_Start();
		//HPhaseCounter += 8;

		pixel_copy_count = 0;
	}


	return(CalcNextEvent());
}

int32 VDC::VSync(bool vb)
{
	if(M_vdc_EX >= 0x2)
	{
		in_exvsync = 0;
		return(CalcNextEvent());
	}
	in_exvsync = vb;

	if(vb) // Going into vsync
	{
		NeedRCRInc = false;
		NeedBGYInc = false;
		MWR_cache = MWR;

		VDS_cache = M_vdc_VDS;
		VSW_cache = M_vdc_VSW;
		VDW_cache = M_vdc_VDW;
		VCR_cache = M_vdc_VCR;

		VPhase = VPHASE_VSW;
		VPhaseCounter = VSW_cache + 1;
	}
	else	// Leaving vsync
	{
	}
	return(CalcNextEvent());
}

// Produces "clocks" pixels. When they all come from one place they are lent
// rather than copied: span->pixels points into the line buffer, valid until
// the next call, or is NULL for a run of span->fill. Otherwise they are
// gathered in "scratch". The span is not touched when skipping.
int32 VDC::Run(int32 clocks, uint16 *scratch, bool skip, VDC_Span *span)
{
	uint16 *pixels = NULL;

	while(clocks > 0)
	{
		int32 chunk_clocks = clocks;

		if(chunk_clocks > HPhaseCounter)
		{
			chunk_clocks = HPhaseCounter;
		} 

		if(sat_dma_counter > 0 && chunk_clocks > sat_dma_counter)
			chunk_clocks = sat_dma_counter;

		if(sprite_cg_fetch_counter > 0 && chunk_clocks > sprite_cg_fetch_counter)
			chunk_clocks = sprite_cg_fetch_counter;

		if(mystery_counter > 0 && chunk_clocks > mystery_counter)
			chunk_clocks = mystery_counter;

		if(mystery_counter > 0)
		{
			mystery_counter -= chunk_clocks;
			if(mystery_counter <= 0)
			{
				mystery_phase = !mystery_phase;
				if(mystery_phase)
					mystery_counter = 16;
				else
					CheckAndCommitPending();
			}
		}

		if(sprite_cg_fetch_counter > 0)
		{
			sprite_cg_fetch_counter -= chunk_clocks;
			if(sprite_cg_fetch_counter <= 0)
				CheckAndCommitPending();
		}

		if(VPhase != VPHASE_VDW)
		{
			if(NeedSATDMATest)
			{
				NeedSATDMATest = false;
				if(SATBPending || (DCR & 0x10))
				{
					SATBPending = 0;

					sat_dma_counter = 1024;

					if(DVSSR < VRAM_Size)
					{
						uint32 len = 256;
						if(DVSSR > (VRAM_Size - 0x100))
							len = VRAM_Size - DVSSR;
						memcpy(SAT, &VRAM[DVSSR], len * sizeof(uint16));
					}
				}
				else
					burst_mode = true;
			}
		}


		if(DMAPending && burst_mode)
		{
			DMAPending = false;
			DMARunning = true;
			VDMA_CycleCounter = 0;
			DMAReadWrite = 0;
		}

		if(sat_dma_counter > 0)
			RunSATDMA(chunk_clocks);
		else if(DMARunning)
			RunDMA(chunk_clocks);

		{
			const uint16 *source = NULL;
			const uint16 fill = 0x100 | ((userle & ULE_BG) ? 0 : VDC_BGDISABLE_OUT_MASK);

			if(pixel_copy_count > 0)
			{
				source = &linebuf[pixel_desu];
				pixel_desu += chunk_clocks;
				pixel_copy_count -= chunk_clocks;
			}

			if(!skip)
			{
				if(!pixels && chunk_clocks == clocks)
				{
					span->pixels = source;
					span->fill = fill;
				}
				else
				{
					if(!pixels)
					{
						pixels = scratch;
						span->pixels = scratch;
					}

					if(source)
						memcpy(pixels, source, chunk_clocks * sizeof(uint16));
					else
					{
						int i;
						for(i = 0; i < chunk_clocks; i++)
							pixels[i] = fill;
					}
					pixels += chunk_clocks;
				}
			}
		}

		HPhaseCounter -= chunk_clocks;

		assert(HPhaseCounter >= 0);

		while(HPhaseCounter <= 0)
		{
			HPhase = (HPhase + 1) % HPHASE_COUNT;
  
			switch(HPhase)
			{ 
			case HPHASE_HDS:
				HDS_Start();
				break;

			case HPHASE_HDS_PART2:
				HPhaseCounter = TimeFromBYRLatchToBXRLatch();	

				if(NeedBGYInc && !in_exhsync)
				{
					NeedBGYInc = false;

					if(0 == RCRCount)
						BG_YMoo = BYR;
					else
						BG_YMoo++;
				}
				BG_YOffset = BG_YMoo;
				break;

			case HPHASE_HDS_PART3:
				HPhaseCounter = (HDS_cache + 1) * 8 - TimeFromHDSStartToBYRLatch() - TimeFromBYRLatchToBXRLatch();

				assert(HPhaseCounter > 0);

				BG_XOffset = BXR;
				break;

			case HPHASE_HDW: 
				NeedRCRInc = true;
				if(VPhase != VPHASE_VDW && NeedVBIRQTest)
				{
					DoVBIRQTest();
					NeedVBIRQTest = false;
				}
				CheckAndCommitPending();

				HPhaseCounter = (HDW_cache + 1) * 8 - Cycles_Between_RCRIRQ_And_HDWEnd;
				if(VPhase == VPHASE_VDW)
				{
					if(!burst_mode)
					{
						pixel_desu = 0;
						pixel_copy_count = (HDW_cache + 1) * 8;

						// BG off, sprite on: fill = 0x100.  bg off, sprite off: fill = 0x000
						if(!(CR_cache & 0x80))
						{
							uint16 fill_val;

							if(!(CR_cache & 0xC0))	// Sprites and BG off
								fill_val = 0x000;			
							else	// Only BG off
								fill_val = 0x100 | ((userle & ULE_BG) ? 0 : VDC_BGDISABLE_OUT_MASK);

							if(!(userle & ULE_BG))
								fill_val |= VDC_BGDISABLE_OUT_MASK;

							for(int i = 0; i < pixel_copy_count; i++)
								linebuf[i] = fill_val;
						}

						if(!skip)
						{
							if(CR_cache & 0x80)
							{
								DrawBG(linebuf, userle & ULE_BG);
							}
						}
						if(CR_cache & 0x40)
							DrawSprites(linebuf, (userle & ULE_SPR) && !skip);
					}
				}
				break;

			case HPHASE_HDW_FINAL:
				if(NeedRCRInc)
				{
					IncRCR();
					NeedRCRInc = false;
				}
				HPhaseCounter = Cycles_Between_RCRIRQ_And_HDWEnd;
				break;

			case HPHASE_HDE:
				//if(!burst_mode) //if(VPhase == VPHASE_VDW)	//if(!burst_mode)
				//	lastats = 16;	// + 16;
				//else
				//	lastats = 16;
				HPhaseCounter = (HDE_cache + 1) * 8;
				break;

			case HPHASE_HSW:
				HPhaseCounter = (HSW_cache + 1) * 8;
				break;
			}
		}
		clocks -= chunk_clocks;
	}

	return(CalcNextEvent());
}

void VDC::CalcWidthStartEnd(uint32 &display_width, uint32 &start, uint32 &end)
{
	display_width = (M_vdc_HDW + 1) * 8;

	start = 0;
	end = start + display_width;
}

void VDC::DrawBG(uint16 *target, int enabled)
{
	uint32 width;
	uint32 start;
	uint32 end;
	int bat_width = bat_width_tab[(MWR_cache >> 4) & 3];
	int bat_width_mask = bat_width - 1;
	int bat_width_shift = bat_width_shift_tab[(MWR_cache >> 4) & 3];
	int bat_height_mask = bat_height_tab[(MWR_cache >> 6) & 1] - 1;

	CalcWidthStartEnd(width, start, end);

	if(!enabled)
	{
		for(uint32 x = start; x < end; x++)
			target[x] = 0x000 | VDC_BGDISABLE_OUT_MASK;
		return;
	}

	const uint16 *bat_line = &VRAM[((BG_YOffset >> 3) & bat_height_mask) << bat_width_shift];
	const int line_sub = BG_YOffset & 7;
	const uint32 first_len = 8 - (BG_XOffset & 7);
	uint64 row_mask = ~(uint64)0;
	int bat_x = (BG_XOffset >> 3) & bat_width_mask;
	uint32 x;
	unsigned i;

	if((MWR_cache & 0x3) == 0x3)
		row_mask = (MWR_cache & 0x80) ? 0xCCCCCCCCCCCCCCCCULL : 0x3333333333333333ULL;

	// The first tile is cut by the fine scroll. Whole tiles follow, the last of
	// which may run past the display width, but not past the line buffer.
	{
		const uint16 bat = bat_line[bat_x];
		const uint16 pal_or = (bat >> 8) & 0xF0;
		const uint64 row = bg_tile_cache[bat & 0xFFF][line_sub] & row_mask;
		uint8 pix[8];

		memcpy(pix, &row, 8);
		for(i = 0; i < first_len; i++)
			target[start + i] = pix[8 - first_len + i] | pal_or;
	}
	BG_XOffset += first_len;
	bat_x = (bat_x + 1) & bat_width_mask;

	for(x = start + first_len; x < end; x += 8)
	{
		const uint16 bat = bat_line[bat_x];
		const uint16 pal_or = (bat >> 8) & 0xF0;
		const uint64 row = bg_tile_cache[bat & 0xFFF][line_sub] & row_mask;
		uint8 pix[8];

		memcpy(pix, &row, 8);
		for(i = 0; i < 8; i++)
			target[x + i] = pix[i] | pal_or;

		bat_x = (bat_x + 1) & bat_width_mask;
		BG_XOffset++;
	}
}

#define SPRF_PRIORITY	0x00080
#define SPRF_HFLIP	0x00800
#define SPRF_VFLIP	0x08000
#define SPRF_SPRITE0	0x10000

static const unsigned int sprite_height_tab[4] = { 16, 32, 64, 64 };
static const unsigned int sprite_height_no_mask[4] = { ~0U, ~2U, ~6U, ~6U };
static const unsigned int sprite_width_tab[2] = { 16, 32 };

void VDC::FetchSpriteData(void)
{
	const int32 line = (int32)RCRCount + 0x40;

	active_sprites = 0;

	// First, grab the up to 16 sprites.
	for(int i = 0; i < 64; i++)
	{
		// Unsigned, so that it also covers the lines above the sprite.
		const uint32 line_in_sprite = line - (int32)(SAT[i * 4 + 0] & 0x3FF);

		if(line_in_sprite >= sprite_height_tab[(SAT[i * 4 + 3] >> 12) & 3])
			continue;

		uint16 x = (SAT[i * 4 + 1] & 0x3FF);
		uint16 no = (SAT[i * 4 + 2] >> 1) & 0x3FF;	// Todo, cg mode bit
		uint16 flags = (SAT[i * 4 + 3]);

		uint32 palette_index = (flags & 0xF) << 4;
		uint32 height = sprite_height_tab[(flags >> 12) & 3];
		uint32 width = sprite_width_tab[(flags >> 8) & 1];

		{
			bool second_half = 0;
			uint32 y_offset = line_in_sprite;

	breepbreep:

			if(active_sprites == 16)
			{
				if(CR & 0x2)
				{
					status |= VDCS_OR;
					IRQHook(true);
				}
				if(!unlimited_sprites)
					break;
			}


			if(flags & SPRF_VFLIP)
				y_offset = height - 1 - y_offset;

			no &= sprite_height_no_mask[(flags >> 12) & 3];
			no |= (y_offset & 0x30) >> 3;
			if(width == 32) no &= ~1;
			if(second_half)
				no |= 1;

			if((flags & SPRF_HFLIP) && width == 32)
				no ^= 1;

			{
				SPRLE *spr = &SpriteList[active_sprites];
				const uint16 *pattern = &VRAM[no * 64 + (y_offset & 15)];

				spr->x = x;
				spr->flags = flags | (i ? 0 : SPRF_SPRITE0);
				spr->palette_index = palette_index;

				if((MWR_cache & 0xC) == 4)
				{
					if(SAT[i * 4 + 2] & 1)
						pattern += 32;

					spr->pattern_data[0] = pattern[0];
					spr->pattern_data[1] = pattern[16];
					spr->pattern_data[2] = 0;
					spr->pattern_data[3] = 0;
				}
				else
				{
					spr->pattern_data[0] = pattern[0];
					spr->pattern_data[1] = pattern[16];
					spr->pattern_data[2] = pattern[32];
					spr->pattern_data[3] = pattern[48];
				}
			}

			active_sprites++;

			if(width == 32 && !second_half)
			{
				second_half = 1;
				x += 16;
				y_offset = line_in_sprite;	// Fix the y offset so that sprites that are hflipped + vflipped display properly
				goto breepbreep;
			}
		}
	}

	sprite_cg_fetch_counter = ((active_sprites < 16) ? active_sprites : 16) * 4;
}

void VDC::DrawSprites(uint16 *target, int enabled)
{
	MDFN_ALIGN(16) uint16 sprite_line_buf[1024];
	uint32 display_width, start, end;
	int32 lo, hi;
	int32 x;
	int i;
	const bool test_hit = active_sprites > 0 && (CR & 0x01) && (SpriteList[0].flags & SPRF_SPRITE0);

	// With the layer hidden, only a possible sprite 0 collision matters.
	if(active_sprites <= 0 || (!enabled && !test_hit))
	{
		active_sprites = 0;
		return;
	}

	CalcWidthStartEnd(display_width, start, end);

	// Clear and compose no more of the line than the sprites cover.
	lo = end;
	hi = start;
	for(i = 0; i < active_sprites; i++)
	{
		const int32 pos = (int32)SpriteList[i].x - 0x20 + (int32)start;

		if(lo > pos)
			lo = pos;
		if(hi < pos + 16)
			hi = pos + 16;
	}
	if(lo < (int32)start)
		lo = start;
	if(hi > (int32)end)
		hi = end;
	if(lo < hi)
		memset(&sprite_line_buf[lo], 0, (hi - lo) * sizeof(uint16));

	for(i = active_sprites - 1; i >= 0; i--)
	{
		const SPRLE *spr = &SpriteList[i];
		const int32 pos = (int32)spr->x - 0x20 + (int32)start;
		const uint16 *pd = spr->pattern_data;
		const uint16 attr = 0x100 | spr->palette_index | ((spr->flags & SPRF_PRIORITY) ? 0x200 : 0);
		uint64 rows[2];
		uint8 pix[16];
		int32 first = 0;
		int32 last = 16;
		uint16 *dest;

		if(!(pd[0] | pd[1] | pd[2] | pd[3]))
			continue;

		if(pos < (int32)start)
			first = (int32)start - pos;
		if(pos + 16 > (int32)end)
			last = (int32)end - pos;
		if(first >= last)
			continue;

		if(spr->flags & SPRF_HFLIP)
		{
			rows[0] = PLANES_TO_ROW(plane_lut_flip, pd[0] & 0xFF, pd[1] & 0xFF, pd[2] & 0xFF, pd[3] & 0xFF);
			rows[1] = PLANES_TO_ROW(plane_lut_flip, pd[0] >> 8, pd[1] >> 8, pd[2] >> 8, pd[3] >> 8);
		}
		else
		{
			rows[0] = PLANES_TO_ROW(plane_lut, pd[0] >> 8, pd[1] >> 8, pd[2] >> 8, pd[3] >> 8);
			rows[1] = PLANES_TO_ROW(plane_lut, pd[0] & 0xFF, pd[1] & 0xFF, pd[2] & 0xFF, pd[3] & 0xFF);
		}
		memcpy(pix, rows, 16);

		if((spr->flags & SPRF_SPRITE0) && (CR & 0x01))
		{
			bool hit = false;

			for(x = first; x < last; x++)
				hit |= pix[x] && (sprite_line_buf[pos + x] & 0xF);

			if(hit)
			{
				status |= VDCS_CR;
				IRQHook(true);
			}
		}

		if(first == 0 && last == 16)
		{
			dest = &sprite_line_buf[pos];
			for(x = 0; x < 16; x++)
				dest[x] = pix[x] ? (uint16)(pix[x] | attr) : dest[x];
		}
		else
		{
			for(x = first; x < last; x++)
				if(pix[x])
					sprite_line_buf[pos + x] = pix[x] | attr;
		}
	}

	if(enabled)
	{
		for(x = lo; x < hi; x++)
		{
			const uint16 spr = sprite_line_buf[x];
			const uint16 bg = target[x];

			target[x] = ((spr & 0x0F) && (!(bg & 0x0F) || (spr & 0x200))) ? (uint16)(spr & 0x1FF) : bg;
		}
	}
	active_sprites = 0;
}

/*
 Caution: If we ever add something to Write() or Read() that will affect the timing of the next event, make sure
 to set the passed-by-reference next_event BEFORE calling this function, or otherwise re-engineer this convoluted setup.
*/
void VDC::DoWaitStates(void)
{
	//bool did_wait = VDC_IS_BSY;

	while(VDC_IS_BSY)
	{
		//int32 to_wait = CalcNextEvent();
		//if(!WSHook || !WSHook(to_wait))
		if(!WSHook || !WSHook(-1))	// Event-counter-based wait-stating
		{
			if(DMARunning)
			{
				RunDMA(0, true);
			}

			if(sat_dma_counter > 0)
			{
				RunSATDMA(0, true);
			}

			if(mystery_phase)
			{
				bool backup_mystery_phase = mystery_phase;
				mystery_phase = false;
				CheckAndCommitPending();
				mystery_phase = backup_mystery_phase;
			}

			break;
		}
	}

	assert(!pending_read);
	assert(!pending_write);
}

uint8 VDC::Read(uint32 A, int32 &next_event, bool peek)
{
	uint8 ret = 0;
	int msb = A & 1;

	A &= 0x3;

	switch(A)
	{
	case 0x0:
		ret = status | (VDC_IS_BSY ? 0x40 : 0x00);

		if(!peek)
		{
			status &= ~0x3F;
			IRQHook(false);
		}
		break;

	case 0x2:
	case 0x3:
		if(!peek)
		{
			// Should we only wait on MSB reads...
			DoWaitStates(); 
		}

		ret = VDC_REGGETP(read_buffer, msb);

		if(select == 0x2) // VRR - VRAM Read Register
		{
			if(msb)
			{
				if(!peek)
				{
					pending_read = true;
					pending_read_addr = MARR;
					MARR += vram_inc_tab[(CR >> 11) & 0x3];

					CheckAndCommitPending();
				}
			}
		}
		break;
	}

	return(ret);
}

uint16 VDC::Read16(bool A, bool peek)
{
	uint16 ret = 0;

	if(!A)
	{
		ret = status | (VDC_IS_BSY ? 0x40 : 0x00);

		if(!peek)
		{
			status &= ~0x3F;
			IRQHook(false);
		}
	}
	else
	{
		if(!peek)
		{
			DoWaitStates(); 
		}

		ret = read_buffer;

		if(select == 0x2) // VRR - VRAM Read Register
		{
			if(!peek)
			{
				pending_read = true;
				pending_read_addr = MARR;
				MARR += vram_inc_tab[(CR >> 11) & 0x3];

				CheckAndCommitPending();
			}
		}
	}

	return(ret);
}


void VDC::CheckAndCommitPending(void)
{
	if(sat_dma_counter <= 0 && !DMARunning /* && sprite_cg_fetch_counter <= 0*/ && !mystery_phase)
	{
		if(pending_write)
		{
			if(pending_write_addr < VRAM_Size)
			{
				VRAM[pending_write_addr] = pending_write_latch;
				FixTileCache(pending_write_addr);
			}
			pending_write = false;
		}

		if(pending_read)
		{
			read_buffer = VRAM[pending_read_addr];
			pending_read = false;
		}
	}
}


void VDC::Write(uint32 A, uint8 V, int32 &next_event)
{
	int msb = A & 1;

	A &= 0x3;

	switch(A)
	{
	case 0x0: select = V & 0x1F; break;

	case 0x2:
	case 0x3:
		switch(select & 0x1F)
		{
			case 0x00: VDC_REGSETP(MAWR, V, msb); break;

			case 0x01: VDC_REGSETP(MARR, V, msb);
				if(msb)
				{
					DoWaitStates();

					pending_read = true;
					pending_read_addr = MARR;
					MARR += vram_inc_tab[(CR >> 11) & 0x3];

					CheckAndCommitPending();
				}
				break;

			case 0x02:
				if(!msb)
				{
					write_latch = V;
				}
				else
				{
					// We must call CommitPendingWrite at the end of SAT/VRAM DMA for this to work!
					DoWaitStates();

					pending_write = true;
					pending_write_addr = MAWR;
					pending_write_latch = write_latch | (V << 8);
					MAWR += vram_inc_tab[(CR >> 11) & 0x3];

					CheckAndCommitPending();
				}
				break;

			case 0x05: VDC_REGSETP(CR, V, msb);
				break;

			case 0x06: VDC_REGSETP(RCR, V, msb);
				RCR &= 0x3FF;
				break;

			case 0x07: VDC_REGSETP(BXR, V, msb);
				BXR &= 0x3FF;
				break;

			case 0x08: VDC_REGSETP(BYR, V, msb);
				BYR &= 0x1FF;
				BG_YMoo = BYR; // Set it on LSB and MSB writes(only changing on MSB breaks Youkai Douchuuki)
				break;

			case 0x09: VDC_REGSETP(MWR, V, msb); break;
			case 0x0a: VDC_REGSETP(HSR, V, msb); break;
			case 0x0b: VDC_REGSETP(HDR, V, msb); break;
			case 0x0c: VDC_REGSETP(VSR, V, msb); break;
			case 0x0d: VDC_REGSETP(VDR, V, msb); break;
			case 0x0e: VDC_REGSETP(VCR, V, msb); break;
			
			case 0x0f: VDC_REGSETP(DCR, V, msb);
				break;

			case 0x10: VDC_REGSETP(SOUR, V, msb); 
				break;

			case 0x11: VDC_REGSETP(DESR, V, msb);
				break;

			case 0x12: VDC_REGSETP(LENR, V, msb);
				if(msb)
					DMAPending = 1;
				break;

			case 0x13: VDC_REGSETP(DVSSR, V, msb);
				SATBPending = 1;
				break;

			default:
				break;
		}
		break;
	}
}


void VDC::Write16(bool A, uint16 V)
{
	if(!A)
		select = V & 0x1F;
	else
	{
		switch(select & 0x1F)
		{
		case 0x00: MAWR = V; break;

		case 0x01: MARR = V;
		
			DoWaitStates();

			pending_read = true;
			pending_read_addr = MARR;

			MARR += vram_inc_tab[(CR >> 11) & 0x3];

			CheckAndCommitPending();
			break;


		case 0x02: // We must call CommitPendingWrite at the end of SAT/VRAM DMA for this to work!
			DoWaitStates();

			pending_write = true;
			pending_write_addr = MAWR;
			pending_write_latch = V;
			MAWR += vram_inc_tab[(CR >> 11) & 0x3];

			CheckAndCommitPending();
			break;

		case 0x05: CR = V; break;

		case 0x06: RCR = V & 0x3FF; break;

		case 0x07: BXR = V & 0x3FF;
			break;

		case 0x08: BYR = V & 0x1FF;
			BG_YMoo = BYR;
			break;

		case 0x09: MWR = V; break;
		case 0x0a: HSR = V; break;
		case 0x0b: HDR = V; break;
		case 0x0c: VSR = V; break;
		case 0x0d: VDR = V; break;
		case 0x0e: VCR = V; break;

		case 0x0f: DCR = V;
			break;

		case 0x10: SOUR = V;
			break;

		case 0x11: DESR = V;
			break;

		case 0x12: LENR = V;
		    DMAPending = 1;
			break;

		case 0x13: DVSSR = V;
			SATBPending = 1;
			break;

		default:
			break;
		}
	}
}


int32 VDC::Reset(void)
{
	memset(VRAM, 0, sizeof(VRAM));
	memset(SAT, 0, sizeof(SAT));
	memset(SpriteList, 0, sizeof(SpriteList));

	memset(bg_tile_cache, 0, sizeof(bg_tile_cache));
	memset(linebuf, 0, sizeof(linebuf));

	pending_read = false;
	pending_read_addr = 0xFFFF;
	read_buffer = 0xFFFF;
	write_latch = 0;

	pending_write = false;
	pending_write_addr = 0xFFFF;
	pending_write_latch = 0xFFFF;

	status = 0;

	HSR = 0;
	HDR = 0;
	VSR = 0;
	VDR = 0;
	VCR = 0;

	HSW_cache = M_vdc_HSW;
	HDS_cache = M_vdc_HDS;
	HDW_cache = M_vdc_HDW;
	HDE_cache = M_vdc_HDE;

	VDS_cache = M_vdc_VDS;
	VSW_cache = M_vdc_VSW;
	VDW_cache = M_vdc_VDW;
	VCR_cache = M_vdc_VCR;

	MAWR = 0;
	MARR = 0;

	CR = CR_cache = 0;
	RCR = 0;
	BXR = 0;
	BYR = 0;
	MWR = 0;
	MWR_cache = 0;

	DCR = 0;
	SOUR = 0;
	DESR = 0;
	LENR = 0;
	DVSSR = 0;

	VDMA_CycleCounter = 0;

	RCRCount = 0;

	DMAReadBuffer = 0;
	DMAReadWrite = 0;
	DMARunning = 0;
	DMAPending = 0;
	SATBPending = 0;
	burst_mode = 0;

	BG_XOffset = 0;
	BG_YOffset = 0;
	BG_YMoo = 0;

	sat_dma_counter = 0;
	select = 0;

	pixel_copy_count = 0;

	NeedRCRInc = false;
	NeedVBIRQTest = false;
	NeedSATDMATest = false;
	NeedBGYInc = false;

	HPhase = 0;
	VPhase = 0;
	HPhaseCounter = 1;
	VPhaseCounter = 1;

	sprite_cg_fetch_counter = 0;

	mystery_counter = 0;
	mystery_phase = false;

	pixel_desu = 0;
	pixel_copy_count = 0;
	active_sprites = 0;

	return(CalcNextEvent());
}

VDC::VDC()
{
	InitPlaneLUT();

	SetUnlimitedSprites(false);
	SetVRAMSize(65536);
	userle = ~0;

	WSHook = NULL;
	IRQHook = NULL;

	in_exhsync = false;
	in_exvsync = false;
}

void VDC::SetUnlimitedSprites(const bool nospritelimit)
{
	unlimited_sprites = nospritelimit;
}

void VDC::SetVRAMSize(const uint32 par_VRAM_Size)
{
	//const uint32 old_VRAM_Size;

	assert(par_VRAM_Size == round_up_pow2(par_VRAM_Size));
	assert(par_VRAM_Size >= 16 && par_VRAM_Size <= 65536);

	VRAM_Size = par_VRAM_Size;
	VRAM_SizeMask = VRAM_Size - 1;
	VRAM_BGTileNoMask = VRAM_SizeMask / 16;

	// for(uint32 A = std::min<uint32>(old_VRAM_Size, par_VRAM_Size); A < 65536; A += 16)
	//  FixTileCache(A);
}

VDC::~VDC()
{

}

// The sprite list is saved field by field, little-endian and unpadded.
void VDC::PackSprites(void)
{
	uint8 *p = sprite_state;

	for(int i = 0; i < 64 * 2; i++)
	{
		const SPRLE *spr = &SpriteList[i];

		MDFN_en32lsb(p + 0, spr->x);
		MDFN_en32lsb(p + 4, spr->flags);
		p[8] = spr->palette_index;

		for(int pd = 0; pd < 4; pd++)
			MDFN_en16lsb(p + 9 + pd * 2, spr->pattern_data[pd]);

		p += SPRITE_STATE_SIZE;
	}
}

void VDC::UnpackSprites(void)
{
	const uint8 *p = sprite_state;

	for(int i = 0; i < 64 * 2; i++)
	{
		SPRLE *spr = &SpriteList[i];

		spr->x = MDFN_de32lsb(p + 0);
		spr->flags = MDFN_de32lsb(p + 4);
		spr->palette_index = p[8];

		for(int pd = 0; pd < 4; pd++)
			spr->pattern_data[pd] = MDFN_de16lsb(p + 9 + pd * 2);

		p += SPRITE_STATE_SIZE;
	}
}

int VDC::StateAction(StateMem *sm, const unsigned load, const bool data_only, const char *sname)
{
	PackSprites();

	SFORMAT StateRegs[] = 
	{
		SFVAR(in_exhsync),
		SFVAR(in_exvsync),

		SFVARN(sat_dma_counter, "sat_dma_counter"),

		SFVARN(select, "select"),
		SFVARN(MAWR, "MAWR"),
		SFVARN(MARR, "MARR"),
		SFVARN(CR, "CR"),
		SFVAR(CR_cache),
		SFVARN(RCR, "RCR"),
		SFVARN(BXR, "BXR"),
		SFVARN(BYR, "BYR"),
		SFVARN(MWR, "MWR"),

		SFVARN(HSR, "HSR"),
		SFVARN(HDR, "HDR"),
		SFVARN(VSR, "VSR"),
		SFVARN(VDR, "VDR"),

		SFVARN(VCR, "VCR"),
		SFVARN(DCR, "DCR"),
		SFVARN(SOUR, "SOUR"),
		SFVARN(DESR, "DESR"),
		SFVARN(LENR, "LENR"),
		SFVARN(DVSSR, "SATB"),


		SFVAR(VDMA_CycleCounter),

		SFVARN(RCRCount, "RCRCount"),

		SFVAR(pending_read),
		SFVAR(pending_read_addr),
		SFVAR(read_buffer),

		SFVAR(write_latch),

		SFVAR(pending_write),
		SFVAR(pending_write_addr),
		SFVAR(pending_write_latch),

		SFVARN(status, "status"),

		SFARRAY16N(SAT, 0x100, "SAT"),

		SFARRAY16N(VRAM, VRAM_Size, "VRAM"),

		SFVARN(DMAReadBuffer, "DMAReadBuffer"),
		SFVARN(DMAReadWrite, "DMAReadWrite"),
		SFVARN(DMARunning, "DMARunning"),
		SFVAR(DMAPending),
		SFVARN(SATBPending, "SATBPending"),
		SFVARN(burst_mode, "burst_mode"),

		SFVARN(BG_YOffset, "BG_YOffset"),
		SFVARN(BG_XOffset, "BG_XOffset"),

		SFVAR(HSW_cache),
		SFVAR(HDS_cache),
		SFVAR(HDW_cache),
		SFVAR(HDE_cache),

		SFVARN(VDS_cache, "VDS_cache"),
		SFVARN(VSW_cache, "VSW_cache"),
		SFVARN(VDW_cache, "VDW_cache"),
		SFVARN(VCR_cache, "VCR_cache"),
		SFVARN(MWR_cache, "MWR_cache"),


		SFVAR(BG_YMoo),
		SFVAR(NeedRCRInc),
		SFVAR(NeedVBIRQTest),
		SFVAR(NeedSATDMATest),
		SFVAR(NeedBGYInc),

		SFVAR(HPhase),
		SFVAR(VPhase),
		SFVAR(HPhaseCounter),
		SFVAR(VPhaseCounter),

		SFVAR(sprite_cg_fetch_counter),

		SFVAR(mystery_counter),
		SFVAR(mystery_phase),

		SFVAR(active_sprites),

		SFARRAYN(sprite_state, sizeof(sprite_state), "ExtraState"),
		//SFARRAY(SpriteListTemp, sizeof(SpriteListTemp)),

		SFEND
	};

	int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, sname, false);

	if(load)
	{
		HSW_cache &= 0x1F;
		HDS_cache &= 0x7F;
		HDW_cache &= 0x7F;
		HDE_cache &= 0x7F;

		VSW_cache &= 0x1F;
		VDS_cache &= 0xFF;
		VDW_cache &= 0x1FF;
		VCR_cache &= 0xFF;

		if(HPhaseCounter < 1)
			HPhaseCounter = 1;
		else if(HPhaseCounter > (0x7F + 1) * 8)
			HPhaseCounter = (0x7F + 1) * 8;

		VDMA_CycleCounter &= 0x1;
		//
		UnpackSprites();
		if(active_sprites < 0 || active_sprites > 64 * 2)
			active_sprites = 0;

		// Bit 3 of the address picks the plane pair of the same row
		for(int x = 0; x < VRAM_Size; x += (x & 7) == 7 ? 9 : 1)
			FixTileCache(x);
	}
  
	return ret;
}
