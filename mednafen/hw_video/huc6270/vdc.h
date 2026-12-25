#ifndef __PCE_VDC_H
#define __PCE_VDC_H

#define VDC_PIXEL_OUT_MASK	0x01FF

// This bit will be set for a non-sprite pixel if the BG layer is disabled(via ToggleLayer()),
#define VDC_BGDISABLE_OUT_MASK	0x0200

// HSync and VSync out bits are only valid when the EX bits in VDC's CR 
// are set so that the VDC will output sync signals rather than
// input them.  If it is not configured in this manner, the bit(s) shall always be 0.
#define VDC_HSYNC_OUT_MASK	0x2000
#define VDC_VSYNC_OUT_MASK	0x4000

// The DISP bit can either denote active display area(1 = active, 0 = inactive),
// colorburst insertion period(0 = insert colorburst, 1 = not in colorburst period; may not be emulated correctly),
// or "internal horizontal synchronous signal"(may not be emulated correctly), depending on the TE
// bits in the VDC's CR.
#define VDC_DISP_OUT_MASK	0x8000

#define VDC_REGSETP(_reg, _data, _msb) { _reg &= 0xFF << ((_msb) ? 0 : 8); _reg |= (_data) << ((_msb) ? 8 : 0); }
#define VDC_REGGETP(_reg, _msb) ((_reg >> ((_msb) ? 8 : 0)) & 0xFF)

static const unsigned int vram_inc_tab[4] = { 1, 32, 64, 128 };

#define VDC_IS_BSY	(pending_read || pending_write)

typedef struct
{
	uint32 x;
	uint32 flags;
	uint8 palette_index;
	uint16 pattern_data[4];
} SPRLE;

// Pixels lent by VDC::Run()
typedef struct
{
	const uint16 *pixels;
	uint16 fill;
} VDC_Span;

class VDC
{
public:

	VDC() MDFN_COLD;
	~VDC() MDFN_COLD;

	// Default false.
	void SetUnlimitedSprites(const bool nospritelimit);

	// The VRAM size is specified in 16-bit words.  Default 65536.
	// Reset() should be called after changing this setting, otherwise things may be broken.
	void SetVRAMSize(const uint32 par_VRAM_size);

	int32 Reset(void) MDFN_WARN_UNUSED_RESULT;

	int32 HSync(bool);
	int32 VSync(bool);


	void Write(uint32 A, uint8 V, int32 &next_event);
	uint8 Read(uint32 A, int32 &next_event, bool peek = false);


	int32 Run(int32 clocks, uint16 *scratch, bool skip, VDC_Span *span);


	void FixTileCache(uint16);
	void SetLayerEnableMask(uint64 mask);

	void RunDMA(int32, bool force_completion = false);
	void RunSATDMA(int32, bool force_completion = false);

	void IncRCR(void);
	void DoVBIRQTest(void);
	void HDS_Start(void);

	int StateAction(StateMem *sm, const unsigned load, const bool data_only, const char *sname);

	INLINE uint16 GetHSR(void)
	{
		return(HSR);
	}

	INLINE uint16 GetHDR(void)
	{
		return(HDR);
	}

	INLINE bool PeekIRQ(void)
	{
		return((bool)(status & 0x3F));
	}

	INLINE void SetIRQHook(void (*irqh)(bool))
	{
		IRQHook = irqh;
	}

	INLINE void SetWSHook(bool (*wsh)(int32))
	{
		WSHook = wsh;
	}

private:

	int TimeFromHDSStartToBYRLatch(void);
	int TimeFromBYRLatchToBXRLatch(void);

	enum
	{
		HPHASE_HDS = 0,
		HPHASE_HDS_PART2,
		HPHASE_HDS_PART3,
		HPHASE_HDW,
		HPHASE_HDW_FINAL,
		HPHASE_HDE,
		HPHASE_HSW,
		HPHASE_COUNT
	};

	enum
	{
		VPHASE_VDS = 0,
		VPHASE_VDW,
		VPHASE_VCR,
		VPHASE_VSW,
		VPHASE_COUNT
	};

	int VRAM_Size; // = 0x8000;

	void (*IRQHook)(bool);
	bool (*WSHook)(int32);

	void DoWaitStates(void);
	void CheckAndCommitPending(void);

	INLINE int32 CalcNextEvent(void)
	{
		int32 next_event = HPhaseCounter;

		if(sat_dma_counter > 0 && sat_dma_counter < next_event)
			next_event = sat_dma_counter;

		if(sprite_cg_fetch_counter > 0 && sprite_cg_fetch_counter < next_event)
			next_event = sprite_cg_fetch_counter;

		if(DMARunning)
		{
			assert(VDMA_CycleCounter < 2);

			int32 next_vram_dma_event = ((LENR + 1) * 4) - (DMAReadWrite * 2) - VDMA_CycleCounter;

			assert(next_vram_dma_event > 0);

			if(next_vram_dma_event > 0 && next_vram_dma_event < next_event)
				next_event = next_vram_dma_event;
		}

		assert(next_event > 0);
		return(next_event);
	}

	bool in_exhsync, in_exvsync;

	void CalcWidthStartEnd(uint32 &display_width, uint32 &start, uint32 &end);
	void DrawBG(uint16 *target, int enabled);
	void DrawSprites(uint16 *target, int enabled);
	void FindSprites(void);
	void FetchSpriteData(void);
	void PackSprites(void);
	void UnpackSprites(void);


	int32 sat_dma_counter;

	uint8 select;
	uint16 MAWR;    // Memory Address Write Register
	uint16 MARR;    // Memory Address Read Register

	uint16 CR;      // Control Register
	uint16 CR_cache;	// Cache for BG/SPR enable
	uint16 RCR;     // Raster Compare Register
	uint16 BXR;     // Background X-Scroll Register
	uint16 BYR;     // Background Y-Scroll Register
	uint16 MWR;     // Memory Width Register

	uint16 HSR;     // Horizontal Sync Register
	uint16 HDR;     // Horizontal Display Register
	uint16 VSR;
	uint16 VDR;

	uint16 VCR;
	uint16 DCR;
	uint16 SOUR;
	uint16 DESR;
	uint16 LENR;
	uint16 DVSSR;

	// Internal SAT DMA transfer variables.
	//uint16 SAT_SOUR;
	//uint16 SAT_DESR;
	//uint16 SAT_LENR;

	int32 VDMA_CycleCounter;

	uint32 RCRCount;

	bool pending_read;
	uint16 pending_read_addr;
	uint16 read_buffer;

	uint8 write_latch; // LSB

	bool pending_write;
	uint16 pending_write_addr;
	uint16 pending_write_latch;

	uint8 status;

	uint16 SAT[0x100];

	uint16 VRAM[65536]; //VRAM_Size];

	uint64 bg_tile_cache[65536 / 16][8];	// Tile, y; one pixel per byte, left to right in memory

	uint16 DMAReadBuffer;
	bool DMAReadWrite;
	bool DMARunning;
	bool DMAPending;
	bool SATBPending;
	bool burst_mode;

	uint32 BG_YOffset;      // Reloaded from BYR at start of display area?
	uint32 BG_XOffset;      // Reloaded from BXR at each scanline, methinks.

	uint32 HSW_cache, HDS_cache, HDW_cache, HDE_cache;

	uint32 VDS_cache;
	uint32 VSW_cache;
	uint32 VDW_cache;
	uint32 VCR_cache;
	uint16 MWR_cache;


	uint32 BG_YMoo;
	bool NeedRCRInc, NeedVBIRQTest, NeedSATDMATest, NeedBGYInc;
	int HPhase, VPhase;
	int32 HPhaseCounter, VPhaseCounter;

	int32 sprite_cg_fetch_counter;


	int32 mystery_counter;
	bool mystery_phase;

	uint16 linebuf[1024 + 512];
	uint32 pixel_desu;
	int32 pixel_copy_count;
	uint32 userle; // User layer enable.
	bool unlimited_sprites;

	// A bit for each sprite that is on a line, worked out from the SAT when it is first needed after a change
	enum { SPRITE_LINES = 1024 + 64 };
	uint32 sprite_lines[SPRITE_LINES][2];
	bool sprite_lines_valid;

	int active_sprites;
	enum { SPRITE_STATE_SIZE = 4 + 4 + 1 + 4 * 2 };
	uint8 sprite_state[64 * 2 * SPRITE_STATE_SIZE];

	SPRLE SpriteList[64 * 2]; // (see unlimited_sprites option, *2 to accommodate 32-pixel-width sprites ) //16];
};

#endif
