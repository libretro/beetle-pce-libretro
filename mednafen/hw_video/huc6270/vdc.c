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

#include <string.h>

#include <compat/intrinsics.h>

#include "../../mednafen.h"
#include "vdc.h"
#include "pixels.h"

#define VRAM_SIZE 32768         /* In words */

#define STATUS_CR 0x01          /* Collision with sprite 0 */
#define STATUS_OR 0x02          /* Too many sprites on a line */
#define STATUS_RR 0x04          /* The line in RCR */
#define STATUS_DS 0x08          /* The transfer from VRAM to the SAT is done */
#define STATUS_DV 0x10          /* The transfer from VRAM to VRAM is done */
#define STATUS_VD 0x20          /* Vertical blank */
#define STATUS_BSY 0x40         /* Waiting for a slot to access VRAM */

#define SPRF_PRIORITY 0x00080
#define SPRF_HFLIP    0x00800
#define SPRF_VFLIP    0x08000
#define SPRF_SPRITE0  0x10000

/* From the interrupt of RCR to the end of the display */
#define CYCLES_RCR_TO_END 4

/* What a sprite takes in a state, little-endian and unpadded */
#define SPRITE_STATE_SIZE (4 + 4 + 1 + 4 * 2)

/* These numbers are in states */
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

vdc_t VDC[2];

static const uint8_t vram_inc_tab[4] = { 1, 32, 64, 128 };

/* The eight pixels a bitplane byte stands for, one per byte in memory order,
 * left to right and mirrored. A row of pixels is the OR of its four planes. */
static uint64_t plane_lut[256];
static uint64_t plane_lut_flip[256];

#define PLANES_TO_ROW(lut, p0, p1, p2, p3) \
   ((lut)[p0] | ((lut)[p1] << 1) | ((lut)[p2] << 2) | ((lut)[p3] << 3))

static void init_plane_lut(void)
{
   unsigned i, x;

   for (i = 0; i < 256; i++)
   {
      uint8_t row[8], flip[8];

      for (x = 0; x < 8; x++)
      {
         row[7 - x] = (i >> x) & 1;
         flip[x]    = (i >> x) & 1;
      }

      memcpy(&plane_lut[i], row, 8);
      memcpy(&plane_lut_flip[i], flip, 8);
   }
}

static INLINE void fix_tile_cache(vdc_t *vdc, uint32_t A)
{
   const uint16_t *row  = &vdc->VRAM[A & ~8];
   const uint32_t low   = row[0];
   const uint32_t high  = row[8];

   vdc->bg_tile_cache[A >> 4][A & 7] = PLANES_TO_ROW(plane_lut,
         low & 0xFF, low >> 8, high & 0xFF, high >> 8);
}

static INLINE void write_vram(vdc_t *vdc, uint32_t A, uint16_t V)
{
   if (A < VRAM_SIZE)
   {
      vdc->VRAM[A] = V;
      fix_tile_cache(vdc, A);
   }
}

static void raise_irq(vdc_t *vdc, uint8_t which)
{
   vdc->status |= which;
   VCE_IRQChanged();
}

/* Whether a transfer from VRAM to VRAM starts with the next dot */
static bool dma_starts(const vdc_t *vdc)
{
   if (!vdc->DMAPending)
      return false;

   /* See test_sat_dma() */
   if (vdc->NeedSATDMATest && vdc->VPhase != VPHASE_VDW)
      return !vdc->SATBPending && !(vdc->DCR & 0x10);

   return vdc->burst_mode;
}

int32_t VDC_NextEvent(const vdc_t *vdc)
{
   int32_t next_event = vdc->HPhaseCounter;

   if (vdc->sat_dma_counter > 0 && vdc->sat_dma_counter < next_event)
      next_event = vdc->sat_dma_counter;

   if (vdc->sprite_cg_fetch_counter > 0 && vdc->sprite_cg_fetch_counter < next_event)
      next_event = vdc->sprite_cg_fetch_counter;

   if (vdc->DMARunning)
   {
      const int32_t done = (vdc->LENR + 1) * 4 - vdc->DMAReadWrite * 2
         - vdc->VDMA_CycleCounter;

      if (done < next_event)
         next_event = done;
   }
   else if (dma_starts(vdc) && (vdc->LENR + 1) * 4 < next_event)
      next_event = (vdc->LENR + 1) * 4;

   return next_event;
}

static void commit_pending(vdc_t *vdc)
{
   if (vdc->sat_dma_counter > 0 || vdc->DMARunning || vdc->mystery_phase)
      return;

   if (vdc->pending_write)
   {
      write_vram(vdc, vdc->pending_write_addr, vdc->pending_write_latch);
      vdc->pending_write = false;
   }

   if (vdc->pending_read)
   {
      vdc->read_buffer  = vdc->VRAM[vdc->pending_read_addr];
      vdc->pending_read = false;
   }
}

static void run_sat_dma(vdc_t *vdc, int32_t cycles)
{
   vdc->sat_dma_counter -= cycles;

   if (vdc->sat_dma_counter <= 0)
   {
      if (vdc->DCR & 0x01)
         raise_irq(vdc, STATUS_DS);
      commit_pending(vdc);
      vdc->burst_mode = true;
   }
}

/* A read and a write take turns, with two cycles each. */
static void run_dma(vdc_t *vdc, int32_t transfers)
{
   const int src_step = (vdc->DCR & 0x4) ? -1 : 1;
   const int dst_step = (vdc->DCR & 0x8) ? -1 : 1;

   while (transfers--)
   {
      if (!vdc->DMAReadWrite)
         vdc->DMAReadBuffer = vdc->VRAM[vdc->SOUR];
      else
      {
         write_vram(vdc, vdc->DESR, vdc->DMAReadBuffer);

         vdc->SOUR += src_step;
         vdc->DESR += dst_step;

         if (!vdc->LENR--)
         {
            /* In this order, so that what is pending goes through */
            vdc->DMARunning = false;
            commit_pending(vdc);

            if (vdc->DCR & 0x02)
               raise_irq(vdc, STATUS_DV);
            return;
         }
      }

      vdc->DMAReadWrite = !vdc->DMAReadWrite;
   }
}

static void find_sprites(vdc_t *vdc)
{
   static const uint8_t heights[4] = { 16, 32, 64, 64 };
   unsigned i, y;

   vdc->busy_lines_valid = false;
   memset(vdc->sprite_lines, 0, sizeof(vdc->sprite_lines));

   for (i = 0; i < 64; i++)
   {
      const uint16_t *sat   = &vdc->SAT[i * 4];
      vdc_sat_t *spr        = &vdc->sprites[i];
      const unsigned word   = i >> 5;
      const uint32_t bit    = (uint32_t)1 << (i & 31);
      const unsigned flags  = sat[3];
      const unsigned top    = sat[0] & 0x3FF;
      const unsigned height = heights[(flags >> 12) & 3];
      const unsigned bottom = top + height;
      unsigned no           = (sat[2] >> 1) & 0x3FF;

      for (y = top; y < bottom; y++)
         vdc->sprite_lines[y][word] |= bit;

      /* A larger one has the lines from bit 1 on, and the half in bit 0. */
      no                   &= ~((height - 16) >> 3);
      spr->other            = 0;
      if (flags & 0x100)
      {
         no                &= ~1u;
         spr->other         = 64;
         if (flags & SPRF_HFLIP)
         {
            no             |= 1;
            spr->other      = -64;
         }
      }

      spr->top              = (uint16_t)top;
      spr->x                = sat[1] & 0x3FF;
      spr->flags            = (uint16_t)flags;
      spr->pattern          = (uint16_t)(no * 64);
      spr->flip             = (uint8_t)((flags & SPRF_VFLIP) ? height - 1 : 0);
      spr->second_planes    = (sat[2] & 1) ? 32 : 0;
      spr->palette_index    = (uint8_t)((flags & 0xF) << 4);
   }

   vdc->sprite_lines_valid = true;
}

static void find_busy_lines(vdc_t *vdc)
{
   unsigned i;
   int y;
   uint32_t wide[2]  = { 0, 0 };
   uint16_t next     = VDC_SPRITE_LINES;

   /* These count twice. */
   for (i = 0; i < 64; i++)
      if (vdc->SAT[i * 4 + 3] & 0x100)
         wide[i >> 5] |= (uint32_t)1 << (i & 31);

   for (y = VDC_SPRITE_LINES - 1; y >= 0; y--)
   {
      const uint32_t *on = vdc->sprite_lines[y];

      if (on[0] | on[1])
      {
         unsigned count = 0;

         for (i = 0; i < 2; i++)
         {
            uint32_t left;
            for (left = on[i]; left; left &= left - 1)
               count++;
            for (left = on[i] & wide[i]; left; left &= left - 1)
               count++;
         }

         if ((on[0] & 1) || count > 16)
            next = (uint16_t)y;
      }

      vdc->busy_lines[y] = next;
   }

   vdc->busy_lines_valid = true;
}

/* In halves of 16 pixels */
static void fetch_sprites(vdc_t *vdc)
{
   unsigned word;
   const uint32_t line   = vdc->RCRCount + 0x40;
   const bool two_planes = (vdc->MWR_cache & 0xC) == 4;
   int count             = 0;

   if (!vdc->sprite_lines_valid)
      find_sprites(vdc);

   if (line < VDC_SPRITE_LINES)
   {
      for (word = 0; word < 2; word++)
      {
         uint32_t found = vdc->sprite_lines[line][word];

         for (; found; found &= found - 1)
         {
            const unsigned i       = word * 32 + compat_ctz(found);
            const vdc_sat_t *sat   = &vdc->sprites[i];
            const uint32_t y       = (line - sat->top) ^ sat->flip;
            const uint16_t *from   = &vdc->VRAM[sat->pattern
               + ((y & 0x30) << 3) + (y & 15)];
            const uint32_t flags   = sat->flags | (i ? 0 : SPRF_SPRITE0);
            uint32_t x             = sat->x;
            int other              = sat->other;

            for (;;)
            {
               vdc_sprite_t *spr;

               if (count == 16)
               {
                  if (vdc->CR & 0x2)
                     raise_irq(vdc, STATUS_OR);
                  if (!vdc->unlimited_sprites)
                     goto full;
               }

               spr                = &vdc->SpriteList[count++];
               spr->x             = x;
               spr->flags         = flags;
               spr->palette_index = sat->palette_index;

               if (two_planes)
               {
                  spr->pattern_data[0] = from[sat->second_planes];
                  spr->pattern_data[1] = from[sat->second_planes + 16];
                  spr->pattern_data[2] = 0;
                  spr->pattern_data[3] = 0;
               }
               else
               {
                  spr->pattern_data[0] = from[0];
                  spr->pattern_data[1] = from[16];
                  spr->pattern_data[2] = from[32];
                  spr->pattern_data[3] = from[48];
               }

               if (!other)
                  break;

               x    += 16;
               from += other;
               other = 0;
            }
         }
      }
   }

full:
   vdc->active_sprites          = count;
   vdc->sprite_cg_fetch_counter = ((count < 16) ? count : 16) * 4;
}

static void next_bg_line(vdc_t *vdc)
{
   vdc->NeedBGYInc = false;

   if (!vdc->RCRCount)
      vdc->BG_YMoo = vdc->BYR;
   else
      vdc->BG_YMoo++;
}

static void latch_vertical(vdc_t *vdc)
{
   vdc->MWR_cache = vdc->MWR;
   vdc->VDS_cache = (vdc->VSR >> 8) & 0xFF;
   vdc->VSW_cache = vdc->VSR & 0x1F;
   vdc->VDW_cache = vdc->VDR & 0x1FF;
   vdc->VCR_cache = vdc->VCR & 0xFF;
}

static void next_line(vdc_t *vdc)
{
   if (vdc->NeedBGYInc)
      next_bg_line(vdc);

   vdc->NeedBGYInc = true;
   vdc->RCRCount++;

   if (--vdc->VPhaseCounter <= 0)
   {
      vdc->VPhase = (vdc->VPhase + 1) % VPHASE_COUNT;

      switch (vdc->VPhase)
      {
         case VPHASE_VDS:
            vdc->VPhaseCounter = vdc->VDS_cache + 2;
            break;

         case VPHASE_VDW:
            vdc->VPhaseCounter  = vdc->VDW_cache + 1;
            vdc->RCRCount       = 0;
            vdc->burst_mode     = !(vdc->CR & 0xC0);
            vdc->NeedVBIRQTest  = true;
            vdc->NeedSATDMATest = true;

            if (!vdc->burst_mode)
            {
               if (vdc->sat_dma_counter > 0)
               {
                  vdc->sat_dma_counter = 0;
                  commit_pending(vdc);
               }
               if (vdc->DMARunning)
               {
                  vdc->DMARunning      = false;
                  commit_pending(vdc);
               }
            }
            break;

         case VPHASE_VCR:
            vdc->VPhaseCounter = vdc->VCR_cache;
            break;

         case VPHASE_VSW:
            vdc->VPhaseCounter = vdc->VSW_cache + 1;
            latch_vertical(vdc);
            break;
      }
   }

   if (vdc->VPhase == VPHASE_VDW && !vdc->burst_mode)
      fetch_sprites(vdc);

   if ((vdc->CR & 0x04) && vdc->RCRCount + 0x40 == vdc->RCR)
      raise_irq(vdc, STATUS_RR);
}

/* The Y scroll is latched some time after the start of HDS, and X after that. */
static int32_t time_to_byr_latch(const vdc_t *vdc)
{
   return (vdc->HDS_cache > 2) ? 1 + ((vdc->HDS_cache + 1) * 8) - 24 + 2 : 1;
}

static int32_t time_to_bxr_latch(const vdc_t *vdc)
{
   return (vdc->HDS_cache > 2) ? 1 : 2;
}

static void start_hds(vdc_t *vdc)
{
   if (vdc->NeedRCRInc)
   {
      next_line(vdc);
      vdc->NeedRCRInc = false;
   }

   if (vdc->sprite_cg_fetch_counter > 0)
   {
      vdc->sprite_cg_fetch_counter = 0;
      commit_pending(vdc);
   }

   vdc->HSW_cache     = vdc->HSR & 0x1F;
   vdc->HDS_cache     = (vdc->HSR >> 8) & 0x7F;
   vdc->HDW_cache     = vdc->HDR & 0x7F;
   vdc->HDE_cache     = (vdc->HDR >> 8) & 0x7F;
   vdc->CR_cache      = vdc->CR;

   vdc->HPhaseCounter = time_to_byr_latch(vdc);
}

void VDC_HSync(vdc_t *vdc, bool hb)
{
   /* The chip makes its own */
   if (vdc->CR & 0x30)
   {
      vdc->in_exhsync = false;
      return;
   }

   vdc->in_exhsync = hb;

   if (hb)
   {
      vdc->mystery_counter  = 48;
      vdc->mystery_phase    = false;
   }
   else
   {
      vdc->HPhase           = HPHASE_HSW;
      vdc->HPhaseCounter    = 8;
      vdc->pixel_copy_count = 0;
   }
}

void VDC_VSync(vdc_t *vdc, bool vb)
{
   if (vdc->CR & 0x20)
   {
      vdc->in_exvsync = false;
      return;
   }

   vdc->in_exvsync = vb;

   if (vb)
   {
      vdc->NeedRCRInc    = false;
      vdc->NeedBGYInc    = false;
      latch_vertical(vdc);
      vdc->VPhase        = VPHASE_VSW;
      vdc->VPhaseCounter = vdc->VSW_cache + 1;
   }
}

/* The dots there are at least until the next line starts in the chip, or until
 * the line is shown */
static int32_t time_to_line(const vdc_t *vdc, bool shown)
{
   int32_t time = vdc->HPhaseCounter;
   int32_t hdw  = vdc->HDW_cache;

   switch (vdc->HPhase)
   {
      case HPHASE_HDW_FINAL:
         time += (vdc->HDE_cache + 1) * 8;
         /* fall through */
      case HPHASE_HDE:
         time += (vdc->HSW_cache + 1) * 8;
         /* fall through */
      case HPHASE_HSW:
         /* A new line can start there, if that did not happen before. */
         if (vdc->NeedRCRInc)
            return vdc->HPhaseCounter;
         hdw   = vdc->HDR & 0x7F;
         time += (((vdc->HSR >> 8) & 0x7F) + 1) * 8;
         break;

      case HPHASE_HDS:
         time += time_to_bxr_latch(vdc);
         /* fall through */
      case HPHASE_HDS_PART2:
         time += (vdc->HDS_cache + 1) * 8 - time_to_byr_latch(vdc)
            - time_to_bxr_latch(vdc);
         break;

      case HPHASE_HDS_PART3:
         break;

      default:
         return time;
   }

   if (shown)
      return time;

   hdw = (hdw + 1) * 8 - CYCLES_RCR_TO_END;
   return (hdw > 0) ? time + hdw : time;
}

/* Whether there is a transfer, or one may be about to start */
static bool in_transfer(const vdc_t *vdc)
{
   return vdc->DMARunning
      || vdc->sat_dma_counter > 0
      || (vdc->NeedSATDMATest && vdc->VPhase != VPHASE_VDW)
      || dma_starts(vdc);
}

int32_t VDC_QuietTime(const vdc_t *vdc)
{
   /* The end of it can interrupt. */
   if (in_transfer(vdc))
      return VDC_NextEvent(vdc);

   /* So can the start of the vertical blank, and the sprites as they are drawn */
   return time_to_line(vdc, (vdc->VPhase == VPHASE_VDW)
         ? (!vdc->burst_mode && (vdc->CR & 0x01))
         : (vdc->NeedVBIRQTest && (vdc->CR & 0x08)));
}

int32_t VDC_QuietLines(vdc_t *vdc, int32_t line_dots)
{
   int32_t lines;
   const int32_t own_dots = ((vdc->HSR & 0x1F) + ((vdc->HSR >> 8) & 0x7F)
         + (vdc->HDR & 0x7F) + ((vdc->HDR >> 8) & 0x7F) + 4) * 8;

   /* Only while the VCE says where a line starts, and as long as no second one
    * of the chip's lines can get as far as to its pixels in one of those */
   if (     (vdc->CR & 0x30)
         || own_dots + (((vdc->HSR >> 8) & 0x7F) + 1) * 8 < line_dots)
      return 0;

   if (vdc->DMAPending || in_transfer(vdc))
      return 0;

   lines = vdc->VPhaseCounter;

   if (vdc->VPhase != VPHASE_VDW)
   {
      if (vdc->NeedVBIRQTest)
         return 0;
   }
   else if (!vdc->burst_mode && (vdc->CR & 0x03))
   {
      const uint32_t line = vdc->RCRCount + 0x40;

      if (!vdc->sprite_lines_valid)
         find_sprites(vdc);
      if (!vdc->busy_lines_valid)
         find_busy_lines(vdc);

      /* Those of the line that is there have yet to be drawn. */
      if (line < VDC_SPRITE_LINES
            && (int32_t)(vdc->busy_lines[line] - line) < lines)
         lines = (int32_t)(vdc->busy_lines[line] - line);
   }

   if (vdc->CR & 0x04)
   {
      const int32_t match = (int32_t)vdc->RCR - 0x40
         - (int32_t)vdc->RCRCount;

      if (match > 0 && match < lines)
         lines = match;
   }

   return lines;
}

int32_t VDC_VRAMTime(const vdc_t *vdc)
{
   if (vdc->mystery_counter > 0 || vdc->mystery_phase || in_transfer(vdc))
      return 0;

   return time_to_line(vdc, vdc->VPhase == VPHASE_VDW && !vdc->burst_mode);
}

static void draw_bg(vdc_t *vdc, uint16_t *target)
{
   static const uint8_t width_shifts[4] = { 5, 6, 7, 7 };

   const uint32_t mwr       = vdc->MWR_cache;
   const unsigned shift     = width_shifts[(mwr >> 4) & 3];
   const uint32_t bat_mask  = (1 << shift) - 1;
   const uint32_t rows_mask = (mwr & 0x40) ? 63 : 31;
   const uint16_t *bat_line = &vdc->VRAM[((vdc->BG_YOffset >> 3) & rows_mask) << shift];
   const uint64_t *cache    = &vdc->bg_tile_cache[0][vdc->BG_YOffset & 7];
   const uint32_t first     = 8 - (vdc->BG_XOffset & 7);
   const uint32_t end       = ((vdc->HDR & 0x7F) + 1) * 8;
   uint32_t bat_x           = (vdc->BG_XOffset >> 3) & bat_mask;
   uint64_t row_mask        = ~(uint64_t)0;
   uint64_t row;
   uint16_t bat;
   uint32_t x;
   uint8_t pix[8];

   if ((mwr & 0x3) == 0x3)
   {
      const uint32_t planes = (mwr & 0x80) ? 0xCCCCCCCCU : 0x33333333U;
      row_mask              = ((uint64_t)planes << 32) | planes;
   }

   /* The first tile is cut by the fine scroll. Whole tiles follow, the last of
    * which may run past the display width, but not past the line buffer. */
   bat   = bat_line[bat_x];
   row   = cache[(bat & 0xFFF) * 8] & row_mask;
   memcpy(pix, &row, 8);
   for (x = 0; x < first; x++)
      target[x] = pix[8 - first + x] | ((bat >> 8) & 0xF0);

   for (; x < end; x += 8)
   {
      bat_x = (bat_x + 1) & bat_mask;
      bat   = bat_line[bat_x];
      pixels_tile(&target[x], &cache[(bat & 0xFFF) * 8], &row_mask,
            (bat >> 8) & 0xF0);
   }

   /* One for the first as it is cut, and one for each that is whole */
   vdc->BG_XOffset += first + (x - first) / 8;
}

static void draw_sprites(vdc_t *vdc, uint16_t *target, int enabled)
{
   /* With room for the sprites that are partly off the line */
   enum { MARGIN = 32 };
   uint16_t line_buf[MARGIN + 1024 + MARGIN];
   uint16_t *const sprites = &line_buf[MARGIN];
   const vdc_sprite_t *spr = vdc->SpriteList;
   const int32_t end       = ((vdc->HDR & 0x7F) + 1) * 8;
   int32_t lo              = end;
   int32_t hi              = 0;
   int count               = vdc->active_sprites;
   int i;

   vdc->active_sprites     = 0;

   /* With the layer hidden, only a possible collision with sprite 0 matters. */
   if (count <= 0 || (!enabled
            && !((vdc->CR & 0x01) && (spr[0].flags & SPRF_SPRITE0))))
      return;

   /* Clear and compose no more of the line than the sprites cover. */
   for (i = 0; i < count; i++)
   {
      const int32_t pos = (int32_t)spr[i].x - 0x20;

      if (pos >= end)
         continue;
      if (lo > pos)
         lo = pos;
      if (hi < pos + 16)
         hi = pos + 16;
   }

   /* The loops take 8 pixels at a time, and so do the ends of the line. */
   lo &= ~7;
   hi  = (hi + 7) & ~7;
   if (lo < hi)
      memset(&sprites[lo], 0, (hi - lo) * sizeof(uint16_t));
   if (lo < 0)
      lo = 0;
   if (hi > end)
      hi = end;

   for (i = count - 1; i >= 0; i--)
   {
      const int32_t pos  = (int32_t)spr[i].x - 0x20;
      const uint16_t *pd = spr[i].pattern_data;
      const uint16_t attr = 0x100 | spr[i].palette_index
         | ((spr[i].flags & SPRF_PRIORITY) ? 0x200 : 0);
      uint64_t left, right;

      if (pos <= -16 || pos >= end || !(pd[0] | pd[1] | pd[2] | pd[3]))
         continue;

      if (spr[i].flags & SPRF_HFLIP)
      {
         left  = PLANES_TO_ROW(plane_lut_flip,
               pd[0] & 0xFF, pd[1] & 0xFF, pd[2] & 0xFF, pd[3] & 0xFF);
         right = PLANES_TO_ROW(plane_lut_flip,
               pd[0] >> 8, pd[1] >> 8, pd[2] >> 8, pd[3] >> 8);
      }
      else
      {
         left  = PLANES_TO_ROW(plane_lut,
               pd[0] >> 8, pd[1] >> 8, pd[2] >> 8, pd[3] >> 8);
         right = PLANES_TO_ROW(plane_lut,
               pd[0] & 0xFF, pd[1] & 0xFF, pd[2] & 0xFF, pd[3] & 0xFF);
      }

      if ((spr[i].flags & SPRF_SPRITE0) && (vdc->CR & 0x01))
      {
         const int32_t last = (pos + 16 > end) ? end - pos : 16;
         int32_t x;
         uint8_t pix[16];

         memcpy(pix, &left, 8);
         memcpy(pix + 8, &right, 8);

         for (x = (pos < 0) ? -pos : 0; x < last; x++)
         {
            if (pix[x] && (sprites[pos + x] & 0xF))
            {
               raise_irq(vdc, STATUS_CR);
               break;
            }
         }
      }

      pixels_sprite(&sprites[pos], left, right, attr);
   }

   if (enabled && lo < hi)
      pixels_overlay(&target[lo], &sprites[lo], hi - lo);
}

static void draw_line(vdc_t *vdc, bool skip)
{
   int32_t i;

   vdc->pixel_desu       = 0;
   vdc->pixel_copy_count = (vdc->HDW_cache + 1) * 8;

   if (!(vdc->CR_cache & 0x80))
   {
      const uint16_t fill = (vdc->CR_cache & 0x40) ? 0x100 : 0x000;

      for (i = 0; i < vdc->pixel_copy_count; i++)
         vdc->linebuf[i] = fill;
   }
   else if (!skip)
      draw_bg(vdc, vdc->linebuf);

   if (vdc->CR_cache & 0x40)
      draw_sprites(vdc, vdc->linebuf, !skip);
}

/* The phases of a line, as they start. Each sets how long it takes. */
static INLINE void start_hds_part2(vdc_t *vdc)
{
   vdc->HPhaseCounter = time_to_bxr_latch(vdc);

   if (vdc->NeedBGYInc && !vdc->in_exhsync)
      next_bg_line(vdc);
   vdc->BG_YOffset = vdc->BG_YMoo;
}

static INLINE void start_hds_part3(vdc_t *vdc)
{
   vdc->HPhaseCounter = (vdc->HDS_cache + 1) * 8 - time_to_byr_latch(vdc)
      - time_to_bxr_latch(vdc);
   vdc->BG_XOffset    = vdc->BXR;
}

static INLINE void start_hdw(vdc_t *vdc, bool skip)
{
   vdc->NeedRCRInc = true;
   if (vdc->VPhase != VPHASE_VDW && vdc->NeedVBIRQTest)
   {
      if (vdc->CR & 0x08)
         raise_irq(vdc, STATUS_VD);
      vdc->NeedVBIRQTest = false;
   }
   commit_pending(vdc);

   vdc->HPhaseCounter = (vdc->HDW_cache + 1) * 8 - CYCLES_RCR_TO_END;
   if (vdc->VPhase == VPHASE_VDW && !vdc->burst_mode)
      draw_line(vdc, skip);
}

static INLINE void start_hdw_final(vdc_t *vdc)
{
   if (vdc->NeedRCRInc)
   {
      next_line(vdc);
      vdc->NeedRCRInc = false;
   }
   vdc->HPhaseCounter = CYCLES_RCR_TO_END;
}

static INLINE void start_hde(vdc_t *vdc)
{
   vdc->HPhaseCounter = (vdc->HDE_cache + 1) * 8;
}

static INLINE void start_hsw(vdc_t *vdc)
{
   vdc->HPhaseCounter = (vdc->HSW_cache + 1) * 8;
}

static void next_hphase(vdc_t *vdc, bool skip)
{
   if (++vdc->HPhase == HPHASE_COUNT)
      vdc->HPhase = 0;

   switch (vdc->HPhase)
   {
      case HPHASE_HDS:
         start_hds(vdc);
         break;

      case HPHASE_HDS_PART2:
         start_hds_part2(vdc);
         break;

      case HPHASE_HDS_PART3:
         start_hds_part3(vdc);
         break;

      case HPHASE_HDW:
         start_hdw(vdc, skip);
         break;

      case HPHASE_HDW_FINAL:
         start_hdw_final(vdc);
         break;

      case HPHASE_HDE:
         start_hde(vdc);
         break;

      case HPHASE_HSW:
         start_hsw(vdc);
         break;
   }
}

static void test_sat_dma(vdc_t *vdc)
{
   vdc->NeedSATDMATest = false;

   if (!vdc->SATBPending && !(vdc->DCR & 0x10))
   {
      vdc->burst_mode = true;
      return;
   }

   vdc->SATBPending     = false;
   vdc->sat_dma_counter = 1024;

   if (vdc->DVSSR < VRAM_SIZE)
   {
      const uint32_t left = VRAM_SIZE - vdc->DVSSR;

      memcpy(vdc->SAT, &vdc->VRAM[vdc->DVSSR],
            ((left < 256) ? left : 256) * sizeof(uint16_t));
      vdc->sprite_lines_valid = false;
   }
}

/* What has to do with the time that VRAM is in use. Runs for as long as nothing
 * changes, at most for "clocks", and returns that. */
static int32_t run_accesses(vdc_t *vdc, int32_t clocks)
{
   int32_t chunk = VDC_NextEvent(vdc);

   if (chunk > clocks)
      chunk = clocks;

   /* First, as these hold back whatever waits for VRAM. */
   if (vdc->NeedSATDMATest && vdc->VPhase != VPHASE_VDW)
      test_sat_dma(vdc);

   if (vdc->DMAPending && vdc->burst_mode)
   {
      vdc->DMAPending        = false;
      vdc->DMARunning        = true;
      vdc->DMAReadWrite      = false;
      vdc->VDMA_CycleCounter = 0;
   }

   if (vdc->mystery_counter > 0)
   {
      if (chunk > vdc->mystery_counter)
         chunk = vdc->mystery_counter;

      vdc->mystery_counter -= chunk;
      if (vdc->mystery_counter <= 0)
      {
         vdc->mystery_phase = !vdc->mystery_phase;
         if (vdc->mystery_phase)
            vdc->mystery_counter = 16;
         else
            commit_pending(vdc);
      }
   }

   if (vdc->sprite_cg_fetch_counter > 0)
   {
      vdc->sprite_cg_fetch_counter -= chunk;
      if (vdc->sprite_cg_fetch_counter <= 0)
         commit_pending(vdc);
   }

   if (vdc->sat_dma_counter > 0)
      run_sat_dma(vdc, chunk);
   else if (vdc->DMARunning)
   {
      const int32_t cycles   = vdc->VDMA_CycleCounter + chunk;
      vdc->VDMA_CycleCounter = cycles & 1;
      run_dma(vdc, cycles >> 1);
   }

   return chunk;
}

/* Whether VRAM is in use for more than the display, or an access waits */
static INLINE bool has_accesses(const vdc_t *vdc)
{
   return vdc->pending_read || vdc->pending_write
      || vdc->DMARunning
      || vdc->sat_dma_counter > 0
      || (vdc->DMAPending && vdc->burst_mode)
      || (vdc->NeedSATDMATest && vdc->VPhase != VPHASE_VDW);
}

/* The time that has to do with accesses. While there are none, it only counts. */
static INLINE void pass_accesses(vdc_t *vdc, int32_t clocks)
{
   while (vdc->mystery_counter > 0 && clocks > 0)
   {
      const int32_t chunk   = (clocks < vdc->mystery_counter)
         ? clocks : vdc->mystery_counter;

      clocks               -= chunk;
      vdc->mystery_counter -= chunk;
      if (!vdc->mystery_counter)
      {
         vdc->mystery_phase = !vdc->mystery_phase;
         if (vdc->mystery_phase)
            vdc->mystery_counter = 16;
      }
   }
}

static INLINE void pass_sprite_fetch(vdc_t *vdc, int32_t clocks)
{
   vdc->sprite_cg_fetch_counter = (vdc->sprite_cg_fetch_counter > clocks)
      ? vdc->sprite_cg_fetch_counter - clocks : 0;
}

/* Where the pixels of a run go */
typedef struct
{
   VDC_Span *spans;             /* NULL if they are not needed */
   VDC_Span *lent;              /* The one that is in the line buffer */
   uint16_t *scratch;
   unsigned count;
} vdc_out_t;

static INLINE void put_dots(vdc_t *vdc, vdc_out_t *out, int32_t dots)
{
   if (vdc->pixel_copy_count > 0)
   {
      if (out->lent)
         out->lent->count   += dots;
      else if (out->spans)
      {
         out->lent           = &out->spans[out->count++];
         out->lent->pixels   = &vdc->linebuf[vdc->pixel_desu];
         out->lent->count    = dots;
      }
      vdc->pixel_desu       += dots;
      vdc->pixel_copy_count -= dots;
   }
   else if (out->spans)
   {
      VDC_Span *span = &out->spans[out->count];

      if (out->count && !span[-1].pixels)
         span[-1].count += dots;
      else
      {
         span->pixels    = NULL;
         span->count     = dots;
         out->count++;
      }
   }
}

/* The next line is about to be drawn. Only one of its own that is shorter than
 * that of the VCE gets here with pixels. */
static INLINE void keep_pixels(vdc_out_t *out)
{
   if (out->lent)
   {
      memcpy(out->scratch, out->lent->pixels,
            out->lent->count * sizeof(uint16_t));
      out->lent->pixels = out->scratch;
      out->scratch     += out->lent->count;
      out->lent         = NULL;
   }
}

/* Goes through the phases of a line, for as long as there are no accesses, and
 * returns what is left of "clocks" then. */
static int32_t run_phases(vdc_t *vdc, vdc_out_t *out, int32_t clocks)
{
   const int32_t start = clocks;
   int32_t fetching    = clocks;        /* Up to where the sprites are done */

/* Ends one, or else the run ends in it */
#define END_PHASE(phase) \
   if (vdc->HPhaseCounter > clocks) \
   { \
      vdc->HPhase = phase; \
      break; \
   } \
   if (vdc->HPhaseCounter > 0) \
   { \
      put_dots(vdc, out, vdc->HPhaseCounter); \
      clocks -= vdc->HPhaseCounter; \
   }

/* With what may start a line, and with that a transfer */
#define START_LINE(phase, function) \
   function(vdc); \
   fetching = clocks; \
   if (has_accesses(vdc)) \
   { \
      vdc->HPhase = phase; \
      pass_accesses(vdc, start - clocks); \
      return clocks; \
   }

   switch (vdc->HPhase)
   {
      for (;;)
      {
         START_LINE(HPHASE_HDS, start_hds)
      case HPHASE_HDS:
         END_PHASE(HPHASE_HDS)
         start_hds_part2(vdc);
      case HPHASE_HDS_PART2:
         END_PHASE(HPHASE_HDS_PART2)
         start_hds_part3(vdc);
      case HPHASE_HDS_PART3:
         END_PHASE(HPHASE_HDS_PART3)
         keep_pixels(out);
         start_hdw(vdc, !out->spans);
      case HPHASE_HDW:
         END_PHASE(HPHASE_HDW)
         START_LINE(HPHASE_HDW_FINAL, start_hdw_final)
      case HPHASE_HDW_FINAL:
         END_PHASE(HPHASE_HDW_FINAL)
         start_hde(vdc);
      case HPHASE_HDE:
         END_PHASE(HPHASE_HDE)
         start_hsw(vdc);
      case HPHASE_HSW:
         END_PHASE(HPHASE_HSW)
      }
   }

#undef END_PHASE
#undef START_LINE

   if (clocks > 0)
   {
      put_dots(vdc, out, clocks);
      vdc->HPhaseCounter -= clocks;
   }
   pass_sprite_fetch(vdc, fetching);
   pass_accesses(vdc, start);
   return 0;
}

unsigned VDC_Run(vdc_t *vdc, int32_t clocks, uint16_t *scratch,
      VDC_Span *spans)
{
   vdc_out_t out;

   out.spans   = spans;
   out.lent    = NULL;
   out.scratch = scratch;
   out.count   = 0;

   while (clocks > 0)
   {
      int32_t chunk;

      if (!has_accesses(vdc))
      {
         clocks = run_phases(vdc, &out, clocks);
         continue;
      }

      chunk               = run_accesses(vdc, (clocks < vdc->HPhaseCounter)
            ? clocks : vdc->HPhaseCounter);
      put_dots(vdc, &out, chunk);
      clocks             -= chunk;
      vdc->HPhaseCounter -= chunk;

      while (vdc->HPhaseCounter <= 0)
      {
         if (vdc->HPhase == HPHASE_HDS_PART3)
            keep_pixels(&out);
         next_hphase(vdc, !spans);
      }
   }

   return out.count;
}

/* Until the last access to VRAM has gone through */
static void wait_for_access(vdc_t *vdc)
{
   while (vdc->pending_read || vdc->pending_write)
   {
      if (!VCE_WaitState())
      {
         /* It takes too long: whatever is in the way ends now. */
         if (vdc->DMARunning)
         {
            vdc->VDMA_CycleCounter = 0;
            run_dma(vdc, 65536 * 2);
         }

         if (vdc->sat_dma_counter > 0)
            run_sat_dma(vdc, vdc->sat_dma_counter);

         if (vdc->mystery_phase)
         {
            vdc->mystery_phase = false;
            commit_pending(vdc);
            vdc->mystery_phase = true;
         }
         return;
      }
   }
}

static void start_read(vdc_t *vdc)
{
   vdc->pending_read      = true;
   vdc->pending_read_addr = vdc->MARR;
   vdc->MARR             += vram_inc_tab[(vdc->CR >> 11) & 0x3];
   commit_pending(vdc);
}

bool VDC_ReadNeedsSync(const vdc_t *vdc, uint32_t A, bool vram_free)
{
   /* The status only changes where the CPU stops, but for STATUS_BSY. */
   if (vdc->pending_read || vdc->pending_write)
      return true;

   return (A & 0x3) == 0x3 && vdc->select == 0x02 && !vram_free;
}


uint8_t VDC_Read(vdc_t *vdc, uint32_t A)
{
   uint8_t ret = 0;

   switch (A & 0x3)
   {
      case 0x0:
         ret = vdc->status
            | ((vdc->pending_read || vdc->pending_write) ? STATUS_BSY : 0);
         vdc->status &= ~VDC_STATUS_IRQ;
         VCE_IRQChanged();
         break;

      case 0x2:
         wait_for_access(vdc);
         ret = vdc->read_buffer & 0xFF;
         break;

      case 0x3:
         wait_for_access(vdc);
         ret = vdc->read_buffer >> 8;
         if (vdc->select == 0x2)
            start_read(vdc);
         break;
   }

   return ret;
}

void VDC_Write(vdc_t *vdc, uint32_t A, uint8_t V)
{
   const int msb = A & 1;

#define SET_HALF(reg) \
   reg = msb ? ((reg & 0x00FF) | (V << 8)) : ((reg & 0xFF00) | V)

   switch (A & 0x3)
   {
      case 0x0:
         vdc->select = V & 0x1F;
         return;

      case 0x1:
         return;
   }

   switch (vdc->select)
   {
      case 0x00:
         SET_HALF(vdc->MAWR);
         break;

      case 0x01:
         SET_HALF(vdc->MARR);
         if (msb)
         {
            wait_for_access(vdc);
            start_read(vdc);
         }
         break;

      case 0x02:
         if (!msb)
            vdc->write_latch = V;
         else
         {
            wait_for_access(vdc);

            vdc->pending_write       = true;
            vdc->pending_write_addr  = vdc->MAWR;
            vdc->pending_write_latch = vdc->write_latch | (V << 8);
            vdc->MAWR               += vram_inc_tab[(vdc->CR >> 11) & 0x3];

            /* If it cannot go through now, whatever is in the way does it as
             * it ends. */
            commit_pending(vdc);
         }
         break;

      case 0x05: SET_HALF(vdc->CR);  break;

      case 0x06:
         SET_HALF(vdc->RCR);
         vdc->RCR &= 0x3FF;
         break;

      case 0x07:
         SET_HALF(vdc->BXR);
         vdc->BXR &= 0x3FF;
         break;

      case 0x08:
         /* Only for the upper half would break Youkai Douchuuki. */
         SET_HALF(vdc->BYR);
         vdc->BYR    &= 0x1FF;
         vdc->BG_YMoo = vdc->BYR;
         break;

      case 0x09: SET_HALF(vdc->MWR);  break;
      case 0x0a: SET_HALF(vdc->HSR);  break;
      case 0x0b: SET_HALF(vdc->HDR);  break;
      case 0x0c: SET_HALF(vdc->VSR);  break;
      case 0x0d: SET_HALF(vdc->VDR);  break;
      case 0x0e: SET_HALF(vdc->VCR);  break;
      case 0x0f: SET_HALF(vdc->DCR);  break;
      case 0x10: SET_HALF(vdc->SOUR); break;
      case 0x11: SET_HALF(vdc->DESR); break;

      case 0x12:
         SET_HALF(vdc->LENR);
         if (msb)
            vdc->DMAPending = true;
         break;

      case 0x13:
         SET_HALF(vdc->DVSSR);
         vdc->SATBPending = true;
         break;
   }

#undef SET_HALF
}

bool VDC_WriteNow(vdc_t *vdc, uint32_t A, uint8_t V, bool vram_free)
{
   const unsigned msb = A & 1;
   uint16_t now;

   if (!(A & 0x2))
   {
      if (!msb)
         vdc->select = V & 0x1F;
      return true;
   }

   vram_free = vram_free && !vdc->pending_read && !vdc->pending_write;

   switch (vdc->select)
   {
      /* What goes to VRAM, with its address. The lower half waits for the upper
       * one. */
      case 0x02:
         if (!msb)
            vdc->write_latch = V;
         else
         {
            if (!vram_free)
               return false;

            vdc->pending_write_addr  = vdc->MAWR;
            vdc->pending_write_latch = vdc->write_latch | (V << 8);
            vdc->MAWR               += vram_inc_tab[(vdc->CR >> 11) & 0x3];
            write_vram(vdc, vdc->pending_write_addr,
                  vdc->pending_write_latch);
         }
         return true;

      case 0x01:
         if (msb && !vram_free)
            return false;
         /* Fall through */
      case 0x00:
         VDC_Write(vdc, A, V);
         return true;

      /* These do nothing if they stay the same, and that is what often goes to
       * the upper half. */
      case 0x05: now = vdc->CR;  break;
      case 0x06: now = vdc->RCR; break;
      case 0x07: now = vdc->BXR; break;
      case 0x09: now = vdc->MWR; break;
      case 0x0a: now = vdc->HSR; break;
      case 0x0b: now = vdc->HDR; break;
      case 0x0c: now = vdc->VSR; break;
      case 0x0d: now = vdc->VDR; break;
      case 0x0e: now = vdc->VCR; break;
      case 0x0f: now = vdc->DCR; break;

      default:
         return false;
   }

   return (msb ? now >> 8 : now & 0xFF) == V;
}

void VDC_Init(vdc_t *vdc)
{
   init_plane_lut();
   memset(vdc, 0, sizeof(*vdc));
}

void VDC_Reset(vdc_t *vdc)
{
   /* What a reset leaves alone */
   const bool unlimited_sprites = vdc->unlimited_sprites;
   const bool in_exhsync        = vdc->in_exhsync;
   const bool in_exvsync        = vdc->in_exvsync;

   memset(vdc, 0, sizeof(*vdc));

   vdc->unlimited_sprites   = unlimited_sprites;
   vdc->in_exhsync          = in_exhsync;
   vdc->in_exvsync          = in_exvsync;

   vdc->pending_read_addr   = 0xFFFF;
   vdc->read_buffer         = 0xFFFF;
   vdc->pending_write_addr  = 0xFFFF;
   vdc->pending_write_latch = 0xFFFF;
   vdc->HPhaseCounter       = 1;
   vdc->VPhaseCounter       = 1;
}

static void pack_sprites(const vdc_t *vdc, uint8_t *p)
{
   unsigned i, plane;

   for (i = 0; i < 64 * 2; i++, p += SPRITE_STATE_SIZE)
   {
      const vdc_sprite_t *spr = &vdc->SpriteList[i];

      MDFN_en32lsb(p, spr->x);
      MDFN_en32lsb(p + 4, spr->flags);
      p[8] = spr->palette_index;
      for (plane = 0; plane < 4; plane++)
         MDFN_en16lsb(p + 9 + plane * 2, spr->pattern_data[plane]);
   }
}

static void unpack_sprites(vdc_t *vdc, const uint8_t *p)
{
   unsigned i, plane;

   for (i = 0; i < 64 * 2; i++, p += SPRITE_STATE_SIZE)
   {
      vdc_sprite_t *spr  = &vdc->SpriteList[i];

      spr->x             = MDFN_de32lsb(p) & 0x7FF;
      spr->flags         = MDFN_de32lsb(p + 4);
      spr->palette_index = p[8] & 0xF0;
      for (plane = 0; plane < 4; plane++)
         spr->pattern_data[plane] = MDFN_de16lsb(p + 9 + plane * 2);
   }
}

/* Only takes the tiles that differ, which are few when a frontend rewinds or
 * runs ahead */
static void load_vram(vdc_t *vdc, const uint8_t *lent)
{
   uint32_t A, i;

   for (A = 0; A < VRAM_SIZE; A += 16, lent += 32)
   {
#ifdef MSB_FIRST
      uint16_t tile[16];
      for (i = 0; i < 16; i++)
         tile[i] = MDFN_de16lsb(lent + i * 2);
#else
      const uint8_t *tile = lent;
#endif

      if (!memcmp(&vdc->VRAM[A], tile, 32))
         continue;

      memcpy(&vdc->VRAM[A], tile, 32);
      for (i = 0; i < 8; i++)
         fix_tile_cache(vdc, A + i);
   }
}

int VDC_StateAction(StateMem *sm, int load, int data_only, unsigned chip)
{
   static state_lend_t vram[2] = {
      { VDC[0].VRAM, NULL }, { VDC[1].VRAM, NULL }
   };
   static uint8_t packed[64 * 2 * SPRITE_STATE_SIZE];
   static state_lend_t sprites = { packed, NULL };

#define REG(n, field)        SFVARN(VDC[n].field, #field)
#define FLAG(n, field)       SFVARBN(VDC[n].field, #field)
#define REGS(n) \
   { \
      FLAG(n, in_exhsync), \
      FLAG(n, in_exvsync), \
      REG(n, sat_dma_counter), \
      REG(n, select), \
      REG(n, MAWR), \
      REG(n, MARR), \
      REG(n, CR), \
      REG(n, CR_cache), \
      REG(n, RCR), \
      REG(n, BXR), \
      REG(n, BYR), \
      REG(n, MWR), \
      REG(n, HSR), \
      REG(n, HDR), \
      REG(n, VSR), \
      REG(n, VDR), \
      REG(n, VCR), \
      REG(n, DCR), \
      REG(n, SOUR), \
      REG(n, DESR), \
      REG(n, LENR), \
      SFVARN(VDC[n].DVSSR, "SATB"), \
      REG(n, VDMA_CycleCounter), \
      REG(n, RCRCount), \
      FLAG(n, pending_read), \
      REG(n, pending_read_addr), \
      REG(n, read_buffer), \
      REG(n, write_latch), \
      FLAG(n, pending_write), \
      REG(n, pending_write_addr), \
      REG(n, pending_write_latch), \
      REG(n, status), \
      SFARRAY16N(VDC[n].SAT, 0x100, "SAT"), \
      SFLEND16N(vram[n], VRAM_SIZE, "VRAM"), \
      REG(n, DMAReadBuffer), \
      FLAG(n, DMAReadWrite), \
      FLAG(n, DMARunning), \
      FLAG(n, DMAPending), \
      FLAG(n, SATBPending), \
      FLAG(n, burst_mode), \
      REG(n, BG_YOffset), \
      REG(n, BG_XOffset), \
      REG(n, HSW_cache), \
      REG(n, HDS_cache), \
      REG(n, HDW_cache), \
      REG(n, HDE_cache), \
      REG(n, VDS_cache), \
      REG(n, VSW_cache), \
      REG(n, VDW_cache), \
      REG(n, VCR_cache), \
      REG(n, MWR_cache), \
      REG(n, BG_YMoo), \
      FLAG(n, NeedRCRInc), \
      FLAG(n, NeedVBIRQTest), \
      FLAG(n, NeedSATDMATest), \
      FLAG(n, NeedBGYInc), \
      REG(n, HPhase), \
      REG(n, VPhase), \
      REG(n, HPhaseCounter), \
      REG(n, VPhaseCounter), \
      REG(n, sprite_cg_fetch_counter), \
      REG(n, mystery_counter), \
      FLAG(n, mystery_phase), \
      REG(n, active_sprites), \
      SFLENDN(sprites, sizeof(packed), "ExtraState"), \
      SFEND \
   }

   static SFORMAT StateRegs[2][72] = { REGS(0), REGS(1) };

   vdc_t *vdc = &VDC[chip];
   int ret;

   vram[chip].lent = NULL;
   sprites.lent    = NULL;
   if (!load)
      pack_sprites(vdc, packed);

   ret = MDFNSS_StateAction(sm, load, data_only, StateRegs[chip],
         chip ? "VDCB" : "VDC", false);

   if (load)
   {
      vdc->HSW_cache         &= 0x1F;
      vdc->HDS_cache         &= 0x7F;
      vdc->HDW_cache         &= 0x7F;
      vdc->HDE_cache         &= 0x7F;
      vdc->VSW_cache         &= 0x1F;
      vdc->VDS_cache         &= 0xFF;
      vdc->VDW_cache         &= 0x1FF;
      vdc->VCR_cache         &= 0xFF;
      vdc->VDMA_CycleCounter &= 0x1;
      vdc->select            &= 0x1F;
      vdc->HPhase            %= HPHASE_COUNT;
      vdc->VPhase            %= VPHASE_COUNT;

      /* The line buffer is not in the state. */
      vdc->pixel_copy_count   = 0;

      if (vdc->HPhaseCounter < 1)
         vdc->HPhaseCounter = 1;
      else if (vdc->HPhaseCounter > (0x7F + 1) * 8)
         vdc->HPhaseCounter = (0x7F + 1) * 8;

      if (vdc->active_sprites < 0 || vdc->active_sprites > 64 * 2)
         vdc->active_sprites = 0;

      if (sprites.lent)
         unpack_sprites(vdc, sprites.lent);
      vdc->sprite_lines_valid = false;

      if (vram[chip].lent)
         load_vram(vdc, vram[chip].lent);
   }

   return ret;
}
