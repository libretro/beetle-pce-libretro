#ifndef __PCE_VDC_H
#define __PCE_VDC_H

#include "../../mednafen-types.h"
#include "../../state.h"

/* Any of the interrupts, in status */
#define VDC_STATUS_IRQ 0x3F

/* What a chip puts out is a color, of which bit 8 is set for sprites. */
#define VDC_OUT_COLORS 0x200

/* More than the 10 bits of a position and the largest sprite have */
#define VDC_SPRITE_LINES (1024 + 64)

typedef struct
{
   uint32_t x;
   uint32_t flags;
   uint8_t palette_index;
   uint16_t pattern_data[4];
} vdc_sprite_t;

/* What an entry of the SAT comes to. The pattern of a line in it is at that of
 * its first one, plus 512 words for each 16 lines and one for each. */
typedef struct
{
   uint16_t top;
   uint16_t x;
   uint16_t flags;
   uint16_t pattern;            /* In VRAM */
   uint8_t flip;                /* For the line, if it is upside down */
   uint8_t second_planes;       /* What two planes are taken from, in words */
   int8_t other;                /* To the pattern of the other half, or 0 */
   uint8_t palette_index;
} vdc_sat_t;

/* What a chip puts out outside of its display */
#define VDC_BORDER 0x100

/* At least 32 pixels pass from one display to the next, and a line of the VCE
 * has no more than 684. */
#define VDC_MAX_SPANS 64

/* Pixels lent by VDC_Run() */
typedef struct
{
   const uint16_t *pixels;      /* NULL if all of them are VDC_BORDER */
   int32_t count;
} VDC_Span;

typedef struct
{
   /* What a run always looks at */
   int32_t HPhaseCounter;
   int32_t VPhaseCounter;
   int32_t sat_dma_counter;
   int32_t sprite_cg_fetch_counter;
   int32_t mystery_counter;
   int32_t pixel_copy_count;
   uint32_t pixel_desu;
   uint32_t HPhase;
   uint32_t VPhase;
   int32_t VDMA_CycleCounter;

   uint32_t RCRCount;
   uint32_t BG_YOffset;         /* Taken from BG_YMoo on each line */
   uint32_t BG_XOffset;         /* Taken from BXR on each line */
   uint32_t BG_YMoo;

   uint32_t HSW_cache, HDS_cache, HDW_cache, HDE_cache;
   uint32_t VDS_cache, VSW_cache, VDW_cache, VCR_cache;

   int32_t active_sprites;

   uint16_t MAWR;               /* Memory Address Write Register */
   uint16_t MARR;               /* Memory Address Read Register */
   uint16_t CR;                 /* Control Register */
   uint16_t CR_cache;           /* For whether the layers are on */
   uint16_t RCR;                /* Raster Compare Register */
   uint16_t BXR;                /* Background X-Scroll Register */
   uint16_t BYR;                /* Background Y-Scroll Register */
   uint16_t MWR;                /* Memory Width Register */
   uint16_t MWR_cache;

   uint16_t HSR;                /* Horizontal Sync Register */
   uint16_t HDR;                /* Horizontal Display Register */
   uint16_t VSR;
   uint16_t VDR;
   uint16_t VCR;

   uint16_t DCR;                /* For DMA */
   uint16_t SOUR;
   uint16_t DESR;
   uint16_t LENR;
   uint16_t DVSSR;
   uint16_t DMAReadBuffer;

   uint16_t pending_read_addr;
   uint16_t read_buffer;
   uint16_t pending_write_addr;
   uint16_t pending_write_latch;
   uint8_t write_latch;
   uint8_t select;
   uint8_t status;

   bool pending_read;
   bool pending_write;
   bool in_exhsync, in_exvsync;
   bool DMAReadWrite;
   bool DMARunning;
   bool DMAPending;
   bool SATBPending;
   bool burst_mode;
   bool NeedRCRInc, NeedVBIRQTest, NeedSATDMATest, NeedBGYInc;
   bool mystery_phase;
   bool unlimited_sprites;
   bool sprite_lines_valid;
   bool busy_lines_valid;

   uint16_t SAT[0x100];
   uint16_t linebuf[1024 + 512];

   /* With room for the halves of all sprites, without a limit */
   vdc_sprite_t SpriteList[64 * 2];

   /* These are worked out from the SAT when they are first needed after a
    * change. The first has a bit for each sprite that is on a line. */
   uint32_t sprite_lines[VDC_SPRITE_LINES][2];
   vdc_sat_t sprites[64];

   /* The first line from each one on with sprite 0 or more sprites than fit, as
    * those can interrupt */
   uint16_t busy_lines[VDC_SPRITE_LINES];

   /* Only the first half is there. The rest cannot be written to, and reads 0. */
   uint16_t VRAM[65536];

   /* Tile, line; one pixel per byte, left to right in memory */
   uint64_t bg_tile_cache[65536 / 16][8];
} vdc_t;

/* The second is only there in a SuperGrafx */
extern vdc_t VDC[2];

void VDC_Init(vdc_t *vdc);

void VDC_Reset(vdc_t *vdc);
void VDC_HSync(vdc_t *vdc, bool hb);
void VDC_VSync(vdc_t *vdc, bool vb);

/* Produces "clocks" pixels, no more than there are on a line of the VCE, and
 * returns how many spans they are in. These are lent: they point into the line
 * buffer or, if that is needed for more, into "scratch", and hold until the next
 * call. Without spans no pixels are made. */
unsigned VDC_Run(vdc_t *vdc, int32_t clocks, uint16_t *scratch,
      VDC_Span *spans);

/* How many dots there are at least until it may raise an interrupt, unless a
 * register is written or it gets a sync signal */
int32_t VDC_QuietTime(const vdc_t *vdc);

/* How many lines the chip has to go on for before it could interrupt the CPU,
 * or 0 if that cannot be told. line_dots are those of a line of the VCE. */
int32_t VDC_QuietLines(vdc_t *vdc, int32_t line_dots);

/* As above, until it uses VRAM; 0 if that is in use */
int32_t VDC_VRAMTime(const vdc_t *vdc);

/* Whether it has to be brought up to date for an access. vram_free is for when
 * the time above is not over yet. */
bool VDC_ReadNeedsSync(const vdc_t *vdc, uint32_t A, bool vram_free);
bool VDC_WriteNeedsSync(const vdc_t *vdc, uint32_t A, uint8_t V,
      bool vram_free);

/* How many dots there are until anything changes that an access can wait for */
int32_t VDC_NextEvent(const vdc_t *vdc);

void VDC_Write(vdc_t *vdc, uint32_t A, uint8_t V);
/* The short way for data that goes to VRAM, while that is free. Returns false
 * for any other write, or if an access waits. */
bool VDC_WriteVRAM(vdc_t *vdc, uint32_t A, uint8_t V);

uint8_t VDC_Read(vdc_t *vdc, uint32_t A);

int VDC_StateAction(StateMem *sm, int load, int data_only, unsigned chip);

/* For whoever owns the chips to provide. The interrupts in status changed: */
void VCE_IRQChanged(void);

/* Lets the CPU wait up to the next event, and runs it. Returns 0 if it has
 * waited for too long. */
int VCE_WaitState(void);

#endif
