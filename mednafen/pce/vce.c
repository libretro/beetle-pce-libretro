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


/* VCE and VPC emulation */

/*
<_Ki>	So here is what I found today: the /Hblank signal is not affected (at all) by VCE's dot clock selection.
  It seems to be completely fixed;  /HBlank-L-period = 237 x master clock cycles, and /HBlank-H-period = 1128, and
  that makes h-period = 1365 x master clock cycles as a whole.
*/

#include <math.h>
#include <string.h>

#include "../mednafen.h"
#include "../hw_video/huc6270/vdc.h"
#include "../hw_video/huc6270/pixels.h"

#if defined(PIXELS_SSE2) && !defined(WANT_32BPP)
#define EMIT_EIGHT
#endif
#include "huc.h"
#include "huc6280.h"
#include "pcecd.h"
#include "vce.h"

/* Of a line of the picture, with what is not visible of it */
#define LINE_CLOCKS 1365
#define LINE_PIXELS 2048

/* As far as the picture can go; twice that with high resolution scaling */
#define VISIBLE_PIXELS 608

#define FRAME_LINES 263

/* How many cycles the CPU can wait for a VDC in a frame */
#define WAIT_LIMIT (455 * 64)

vce_resolution_t vce_resolution;

static const int32_t vce_ratios[4] = { 4, 3, 2, 2 };

/* 65536 / ratio, rounded up */
static const uint32_t vce_reciprocals[4] = { 16384, 21846, 32768, 32768 };

/* When the dot clock or the width was written, at most once per line */
static struct
{
   int rate;
   int line;
} scanline_info[FRAME_LINES + 1];
static int scanline_info_count;

/* Of the lines since the last vertical blank. That can be before a frame ends,
 * if the CPU was in the middle of a long wait. */
static struct
{
   int rate;            /* The highest dot clock, and what goes with it: */
   int start;           /* In tiles, as in the registers */
   int width;
   bool seen[3];        /* Which of the widths: 256, 341 and 512 */
} resolution;

static struct
{
   int32_t last_ts;
   uint32_t vram_ts[2];         /* Until then, each VDC leaves VRAM alone */
   int32_t cd_event;
   int32_t hblank_counter;
   int32_t vblank_counter;
   int32_t clock_divider;
   int32_t dot_clock_ratio;
   int32_t scanline;
   int32_t pixel_offset;
   int32_t pitch32;
   int32_t ws_counter;          /* How many cycles the CPU has waited */
   int32_t scanline_start;      /* The settings for the frame */
   int32_t scanline_end;
   int32_t frame_line;          /* The one that ends the frame */

   bpp_t *fb;                   /* NULL while skipping */
   bpp_t *scanline_out_ptr;     /* At the left edge of the picture */

   bool sgfx;
   bool skipframe;
   bool hires;
   bool FrameDone;
   bool ShowHorizOS;
   bool hblank;
   bool vblank;
   bool NeedSLReset;
   bool waiting;                /* The CPU, for a VDC */

   uint8_t CR;                  /* Control Register */
   uint8_t dot_clock;           /* 5, 7 or 10 MHz for 0, 1 or 2 and 3 */
   bool lc263;                  /* 263 lines, or else 262 */
   bool bw;                     /* Black and white */

   /* The VPC of the SuperGrafx */
   int32_t window_counter[2];
   uint16_t winwidths[2];
   uint8_t priority[2];
   uint8_t st_mode;

   uint16_t ctaddress;
   uint16_t color_table[0x200];
   bpp_t color_table_cache[VDC_OUT_COLORS];
   bpp_t surf_clut[2][512];

   uint16_t pixel_buffer[2][LINE_PIXELS];       /* Only for pixels that a VDC could not lend */
   uint16_t mix_buffer[LINE_PIXELS];
   uint16_t blank_line[LINE_PIXELS];            /* A border */
} vce;

static int32_t calc_next_event(void)
{
   int32_t next_event = vce.hblank_counter;
   int32_t dots       = VDC_NextEvent(&VDC[0]);

   if (vce.sgfx)
   {
      const int32_t other = VDC_NextEvent(&VDC[1]);

      if (dots > other)
         dots = other;
   }

   dots = dots * vce.dot_clock_ratio - vce.clock_divider;

   if (next_event > dots)
      next_event = dots;
   if (next_event > vce.vblank_counter)
      next_event = vce.vblank_counter;
   if (next_event > vce.cd_event)
      next_event = vce.cd_event;

   return (next_event < 1) ? 1 : next_event;
}

/* From the start of the next line on, how long nothing can interrupt the CPU, in
 * whole lines, and it need not stop for the end of a frame either */
static int32_t quiet_after_line(void)
{
   const int32_t line_dots = LINE_CLOCKS / vce.dot_clock_ratio + 1;
   int32_t lines           = VDC_QuietLines(&VDC[0], line_dots);

   /* The one after the next line is that of a new frame. */
   if (vce.NeedSLReset)
      return 0;

   if (vce.sgfx)
   {
      const int32_t other = VDC_QuietLines(&VDC[1], line_dots);

      if (lines > other)
         lines = other;
   }

   /* A line of the chip can still end before the next one here starts, and one
    * can end late, in the line after it. */
   lines -= 3;

   if (vce.scanline < 123)
   {
      if (lines > 122 - vce.scanline)
         lines = 122 - vce.scanline;
   }
   else if (vce.scanline < vce.frame_line
         && lines > vce.frame_line - 1 - vce.scanline)
      lines = vce.frame_line - 1 - vce.scanline;

   return (lines > 0) ? lines * LINE_CLOCKS : 0;
}

/* The CPU has to stop for the VDCs only where that can interrupt it, and for
 * the VCE where a part of the frame ends. Any access brings them up to date
 * first. */
static int32_t calc_next_irq(void)
{
   int32_t next        = vce.hblank_counter + (vce.hblank ? 0 : 237);
   const int32_t quiet = quiet_after_line();

   if (quiet)
      next            += quiet;
   else
   {
      int32_t dots     = VDC_QuietTime(&VDC[0]);

      if (vce.sgfx)
      {
         const int32_t other = VDC_QuietTime(&VDC[1]);

         if (dots > other)
            dots = other;
      }

      dots = dots * vce.dot_clock_ratio - vce.clock_divider;

      if (next > dots)
         next = dots;
   }

   if (next > vce.vblank_counter)
      next = vce.vblank_counter;
   if (next > vce.cd_event)
      next = vce.cd_event;

   return (next < 1) ? 1 : next;
}

/* An access can go through at any change in the VDCs, so these all count while
 * the CPU waits for one. It goes on with the first cycle after that. */
int VCE_WaitState(void)
{
   int ret            = 1;
   const int32_t next = calc_next_event()
      - (int32_t)(HuCPU.timestamp - vce.last_ts);
   int32_t cycles     = HuC6280_CyclesFor(next);

   if (cycles > WAIT_LIMIT - vce.ws_counter)
   {
      cycles = WAIT_LIMIT - vce.ws_counter;
      ret    = 0;
   }

   if (cycles > 0)
   {
      HuC6280_SetEvent(next);
      vce.waiting     = true;
      HuC6280_StealCycles(cycles);
      vce.waiting     = false;
      vce.ws_counter += cycles;
   }

   return ret;
}

void VCE_IRQChanged(void)
{
   /* That of a chip that is not there is always 0 */
   if ((VDC[0].status | VDC[1].status) & VDC_STATUS_IRQ)
      HuCPU.IRQlow |= HUC6280_IRQ1;
   else
      HuCPU.IRQlow &= ~HUC6280_IRQ1;
}

/* With a change of the dot clock, and at both ends of a frame */
static void note_resolution(void)
{
   int index = scanline_info_count;

   if (vce.NeedSLReset || !index)
   {
      index = 0;
      memset(&resolution, 0, sizeof(resolution));
   }

   /* The last write on a line is the one that counts. */
   if (index > 0 && (scanline_info[index - 1].line == vce.scanline
            || index == FRAME_LINES + 1))
      index--;

   scanline_info[index].rate = vce.dot_clock;
   scanline_info[index].line = vce.scanline;
   scanline_info_count       = index + 1;

   if (vce.dot_clock > resolution.rate || !resolution.width)
   {
      resolution.seen[(vce.dot_clock > 2) ? 2 : vce.dot_clock] = true;
      resolution.rate  = vce.dot_clock;
      resolution.start = (VDC[0].HSR >> 8) & 0x7f;
      resolution.width = VDC[0].HDR & 0x7f;
   }
}

static void set_line_ptr(void)
{
   vce.scanline_out_ptr = vce.fb
      ? vce.fb + (vce.scanline % FRAME_LINES) * vce.pitch32 : NULL;
}

void VCE_StartFrame(MDFN_Surface *surface, MDFN_Rect *DisplayRect, bool skip)
{
   vce.FrameDone      = false;
   vce.hires          = setting_pce_scaling == 2;
   vce.scanline_start = setting_pce_initial_scanline;
   vce.scanline_end   = setting_pce_last_scanline;
   vce.frame_line     = 14 + ((vce.scanline_end + 1 > 240)
         ? vce.scanline_end + 1 : 240);
   vce.skipframe      = skip;
   vce.pitch32        = 0;
   vce.fb             = NULL;

   if (!skip)
   {
      DisplayRect->x  = 0;
      DisplayRect->w  = 1365;
      DisplayRect->y  = 14 + vce.scanline_start;
      DisplayRect->h  = vce.scanline_end - vce.scanline_start + 1;

      vce.pitch32     = surface->pitch;
      vce.fb          = surface->pixels;
   }

   set_line_ptr();
}

/* Writes "count" pixels, "repeat" times each */
static void emit_pixels(bpp_t *out, const uint16_t *pixels, int32_t count,
      int32_t repeat)
{
   const bpp_t *clut = vce.color_table_cache;
   int32_t i;

   if (repeat == 1)
   {
      i = 0;
#ifdef EMIT_EIGHT
#define EMIT_ONE(n) v = _mm_insert_epi16(v, clut[pixels[i + n]], n)
      for (; i < count - 7; i += 8)
      {
         __m128i v = _mm_cvtsi32_si128(clut[pixels[i]]);
         EMIT_ONE(1);
         EMIT_ONE(2);
         EMIT_ONE(3);
         EMIT_ONE(4);
         EMIT_ONE(5);
         EMIT_ONE(6);
         EMIT_ONE(7);
         _mm_storeu_si128((__m128i*)(out + i), v);
      }
#undef EMIT_ONE
#endif
      for (; i < count - 3; i += 4)
      {
         /* Volatile, or some compilers put them together in a vector register
          * first, one by one. That can take several times as long. */
         volatile bpp_t *to = out + i;
         const bpp_t a = clut[pixels[i]];
         const bpp_t b = clut[pixels[i + 1]];
         const bpp_t c = clut[pixels[i + 2]];
         const bpp_t d = clut[pixels[i + 3]];

         to[0] = a;
         to[1] = b;
         to[2] = c;
         to[3] = d;
      }
      for (; i < count; i++)
         out[i] = clut[pixels[i]];
   }
   else
   {
      for (i = 0; i < count; i++, out += repeat)
      {
         /* 2 to 4 times */
         const bpp_t pix  = clut[pixels[i]];
         out[0]           = pix;
         out[1]           = pix;
         out[repeat - 1]  = pix;
         out[repeat >> 1] = pix;
      }
   }
}

static void emit_border(bpp_t *out, int32_t count)
{
   const bpp_t pix = vce.color_table_cache[VDC_BORDER];
   int32_t i       = 0;

#ifndef WANT_32BPP
#if defined(PIXELS_SSE2)
#define EMIT_BORDER(at) _mm_storeu_si128((__m128i*)(at), \
      _mm_set1_epi16((short)pix))
#elif defined(PIXELS_NEON)
#define EMIT_BORDER(at) vst1q_u16(at, vdupq_n_u16(pix))
#endif
#endif

#ifdef EMIT_BORDER
   if (count >= 8)
   {
      /* The last ones may overlap those before. */
      for (; i < count - 8; i += 8)
         EMIT_BORDER(out + i);
      EMIT_BORDER(out + count - 8);
      return;
   }
#undef EMIT_BORDER
#endif

   for (; i < count; i++)
      out[i] = pix;
}

/* HuC6202: picks between the two VDCs for every pixel. The window setting holds
 * for whole stretches of the line, so it is resolved per stretch. */
static void mix_vdcs(uint16_t *out, const uint16_t *first,
      const uint16_t *second, int32_t count)
{
   static const uint8_t prio_select[4]       = { 1, 1, 0, 0 };
   static const uint8_t prio_shift[4]        = { 4, 0, 4, 0 };
   static const enum pixels_mix mix_modes[4] =
   {
      PIXELS_FIRST, PIXELS_SPRITES_2, PIXELS_BACKGROUND_2, PIXELS_FIRST
   };
   unsigned chip;

   while (count > 0)
   {
      int32_t run   = count;
      int in_window = 0;
      uint8_t pb;

      for (chip = 0; chip < 2; chip++)
      {
         const int32_t left = vce.window_counter[chip] - 0x40;

         if (left > 0)
         {
            in_window |= 1 << chip;
            if (run > left)
               run = left;
         }
      }

      for (chip = 0; chip < 2; chip++)
         if (in_window & (1 << chip))
            vce.window_counter[chip] -= run;

      pb = (vce.priority[prio_select[in_window]] >> prio_shift[in_window]) & 0xF;

      switch (pb & 3)
      {
         case 0:
            memset(out, 0, run * sizeof(uint16_t));
            break;

         case 1:
            /* A transparent pixel falls through to the other, disabled chip */
            pixels_single(out, first, run, 1);
            break;

         case 2:
            pixels_single(out, second, run, 0);
            break;

         case 3:
            /* Dai MakaiMura uses setting 1, and expects VDC #2 sprites in front
             * of VDC #1 background, but behind VDC #1's sprites. */
            pixels_mix(out, first, second, run, mix_modes[pb >> 2]);
            break;
      }

      out    += run;
      first  += run;
      second += run;
      count  -= run;
   }
}

/* Both have as many pixels, but not the same spans. */
static void mix_spans(VDC_Span *first, VDC_Span *second, int32_t count)
{
   uint16_t *out = vce.mix_buffer;

   while (count > 0)
   {
      const int32_t run = (first->count < second->count)
         ? first->count : second->count;

      mix_vdcs(out, first->pixels ? first->pixels : vce.blank_line,
            second->pixels ? second->pixels : vce.blank_line, run);

      out   += run;
      count -= run;

      if (first->pixels)
         first->pixels  += run;
      if (second->pixels)
         second->pixels += run;

      if (!(first->count -= run))
         first++;
      if (!(second->count -= run))
         second++;
   }
}

/* The windows end at 0x40. */
static void skip_windows(int32_t count)
{
   unsigned chip;

   for (chip = 0; chip < 2; chip++)
   {
      const int32_t left = vce.window_counter[chip] - 0x40;

      if (left > 0)
         vce.window_counter[chip] -= (left < count) ? left : count;
   }
}

static bool in_picture(void)
{
   return vce.scanline >= 14 + vce.scanline_start
      && vce.scanline <= 14 + vce.scanline_end;
}

static void run_dots(int32_t dots)
{
   VDC_Span spans[2][VDC_MAX_SPANS];
   const VDC_Span *span = spans[0];
   const int32_t repeat = vce.hires ? vce.dot_clock_ratio : 1;
   /* The part left of the picture is behind the end of the line before. */
   const int32_t x      = vce.pixel_offset - LINE_PIXELS;
   const bool on_line   = in_picture();
   bpp_t *out;
   int32_t room;

   /* A frame can start in the middle of a line, after one that was skipped. */
   if (on_line)
      vce.pixel_offset += dots * repeat;

   if (vce.skipframe || !on_line)
   {
      VDC_Run(&VDC[0], dots, NULL, NULL);
      if (vce.sgfx)
      {
         VDC_Run(&VDC[1], dots, NULL, NULL);
         if (on_line)
            skip_windows(dots);
      }
      return;
   }

   VDC_Run(&VDC[0], dots, vce.pixel_buffer[0], spans[0]);
   if (vce.sgfx)
      VDC_Run(&VDC[1], dots, vce.pixel_buffer[1], spans[1]);

   /* What is right of the picture is not needed. */
   room = (vce.hires ? 2 * VISIBLE_PIXELS : VISIBLE_PIXELS) - x;
   if (dots * repeat > room)
   {
      const int32_t shown = (room > 0) ? (room + repeat - 1) / repeat : 0;

      if (vce.sgfx)
      {
         mix_spans(spans[0], spans[1], shown);
         skip_windows(dots - shown);
      }
      dots = shown;
   }
   else if (vce.sgfx)
      mix_spans(spans[0], spans[1], dots);

   out = vce.scanline_out_ptr + x;

   if (vce.sgfx)
      emit_pixels(out, vce.mix_buffer, dots, repeat);
   else
   {
      for (; dots > 0; span++)
      {
         const int32_t run = (span->count < dots) ? span->count : dots;

         if (span->pixels)
            emit_pixels(out, span->pixels, run, repeat);
         else
            emit_border(out, run * repeat);

         out  += run * repeat;
         dots -= run;
      }
   }
}

static void start_line(void)
{
   /* How far to the left of the picture it starts */
   static const uint8_t offsets[2][2][4] =
   {
      {
         { 8 + 24,      8 + 38,      8 + 96,      8 + 96 },
         { 8 + 24 - 12, 8 + 38 - 16, 8 + 96 - 24, 8 + 96 - 24 }
      },
      {
         { 128,         136,         208,         208 },
         { 128 - 48,    136 - 48,    208 - 48,    208 - 48 }
      }
   };

   if (vce.sgfx)
   {
      const int add         = 8 + ((vce.dot_clock == 1) ? 38 : 24);
      vce.window_counter[0] = vce.winwidths[0] + add;
      vce.window_counter[1] = vce.winwidths[1] + add;
   }

   if (vce.NeedSLReset)
   {
      vce.scanline = 0;
      note_resolution();
      vce.NeedSLReset = false;
   }
   else
      vce.scanline++;

   if (vce.scanline == vce.frame_line)
      vce.FrameDone = true;

   if (vce.scanline == vce.frame_line || vce.scanline == 123)
      HuCPU.IRQlow |= HUC6280_EXIT;

   set_line_ptr();
   vce.pixel_offset = LINE_PIXELS
      - offsets[vce.hires ? 1 : 0][vce.ShowHorizOS ? 1 : 0][vce.dot_clock];
}

static void sync_to(const int32_t timestamp)
{
   int32_t clocks = timestamp - vce.last_ts;

   vce.cd_event  -= clocks;
   if (vce.cd_event <= 0)
      vce.cd_event = PCECD_Run(timestamp);

   while (clocks > 0)
   {
      int32_t dots;
      int32_t chunk = clocks;

      if (chunk > vce.hblank_counter)
         chunk = vce.hblank_counter;
      if (chunk > vce.vblank_counter)
         chunk = vce.vblank_counter;

      /* Exact for the ratios in use up to 32767, and never more than 1365 + 3 */
      vce.clock_divider  += chunk;
      dots                = ((uint32_t)vce.clock_divider
            * vce_reciprocals[vce.dot_clock]) >> 16;
      vce.clock_divider  -= dots * vce.dot_clock_ratio;

      if (dots > 0)
         run_dots(dots);

      clocks             -= chunk;
      vce.hblank_counter -= chunk;
      vce.vblank_counter -= chunk;

      if (vce.hblank_counter <= 0)
      {
         vce.hblank         = !vce.hblank;
         vce.hblank_counter = vce.hblank ? 237 : 1128;

         if (!vce.hblank)
            start_line();

         VDC_HSync(&VDC[0], vce.hblank);
         if (vce.sgfx)
            VDC_HSync(&VDC[1], vce.hblank);
      }

      if (vce.vblank_counter <= 0)
      {
         vce.vblank         = !vce.vblank;
         vce.vblank_counter = vce.vblank ? 4095
            : (vce.lc263 ? 358995 : 357630) - 4095;

         if (!vce.vblank)
            vce.NeedSLReset = true;

         VDC_VSync(&VDC[0], vce.vblank);
         if (vce.sgfx)
            VDC_VSync(&VDC[1], vce.vblank);
      }
   }

   vce.last_ts = timestamp;
}

static int32_t MDFN_FASTCALL run_event(const int32_t timestamp)
{
   sync_to(timestamp);

   return vce.waiting ? calc_next_event() : calc_next_irq();
}

bool VCE_RunPartial(void)
{
   HuCPU.EventHandler = run_event;

   if (!PCE_IsCD)
      vce.cd_event    = 0x3FFFFFFF;
   vce.ws_counter     = 0;

   HuC6280_Run();

   if (PCE_IsCD)
      VCE_SetCDEvent(PCECD_Run(HuCPU.timestamp));

   sync_to(HuCPU.timestamp);
   HuC6280_SetEvent(calc_next_event());

   return vce.FrameDone;
}

void VCE_ResetTS(int32_t ts_base)
{
   vce.last_ts    = ts_base;
   vce.vram_ts[0] = ts_base;
   vce.vram_ts[1] = ts_base;
}

/* This does not sync, so that cd_event and the event of the CPU count from
 * different times. */
void VCE_SetCDEvent(int32_t cycles)
{
   const int32_t time_behind = HuCPU.timestamp - vce.last_ts;

   vce.cd_event = cycles + time_behind;
   HuC6280_SetEvent(calc_next_irq() - time_behind);
}

/* The first color of a palette is that of the background's or the sprites'
 * first palette. */
static void fix_color(unsigned entry)
{
   const bpp_t *clut = vce.surf_clut[vce.bw ? 1 : 0];

   if (!(entry & 0xFF))
   {
      unsigned i;
      for (i = 0; i < 16; i++)
         vce.color_table_cache[entry + (i << 4)] = clut[vce.color_table[entry]];
   }
   else if (entry & 0xF)
      vce.color_table_cache[entry] = clut[vce.color_table[entry]];
}

static void fix_all_colors(void)
{
   unsigned i;

   for (i = 0; i < 0x200; i++)
      fix_color(i);
}

static void set_cr(uint8_t V)
{
   const bool bw       = (V & 0x80) != 0;

   if (bw != vce.bw)
   {
      vce.bw           = bw;
      fix_all_colors();
   }

   vce.CR              = V;
   vce.lc263           = (V & 0x04) != 0;
   vce.dot_clock       = V & 0x3;
   vce.dot_clock_ratio = vce_ratios[vce.dot_clock];

   note_resolution();
}

void VCE_SetPixelFormat(const uint8_t *CustomColorMap, uint32_t CustomColorMapLen)
{
   unsigned x;

   for (x = 0; x < 512; x++)
   {
      int r, g, b;
      int bw_r, bw_g, bw_b;

      if (CustomColorMap)
      {
         r = CustomColorMap[x * 3 + 0];
         g = CustomColorMap[x * 3 + 1];
         b = CustomColorMap[x * 3 + 2];
      }
      else
      {
         /* 7 is all of it. */
         b = ((x & 0x007) * 255 + 3) / 7;
         r = (((x & 0x038) >> 3) * 255 + 3) / 7;
         g = (((x & 0x1c0) >> 6) * 255 + 3) / 7;
      }

      if (CustomColorMap && CustomColorMapLen == 1024)
      {
         bw_r = CustomColorMap[(512 + x) * 3 + 0];
         bw_g = CustomColorMap[(512 + x) * 3 + 1];
         bw_b = CustomColorMap[(512 + x) * 3 + 2];
      }
      else
      {
         int gray = (int)floor(0.5 + 0.300 * r + 0.589 * g + 0.111 * b);
#ifndef WANT_32BPP
         /* In steps of green, so that all three are rounded the same way */
         gray     = ((gray * 63 + 127) / 255 * 255 + 31) / 63;
#endif
         bw_r = bw_g = bw_b = gray;
      }

      vce.surf_clut[0][x] = MAKECOLOR(r, g, b, 0);
      vce.surf_clut[1][x] = MAKECOLOR(bw_r, bw_g, bw_b, 0);
   }

   fix_all_colors();
}

uint8_t VCE_Read(uint32_t A)
{
   uint8_t ret = 0xFF;

   switch (A & 0x7)
   {
      case 4:
         ret = vce.color_table[vce.ctaddress] & 0xFF;
         break;

      case 5:
         ret = (vce.color_table[vce.ctaddress] >> 8) | 0xFE;
         vce.ctaddress = (vce.ctaddress + 1) & 0x1FF;
         break;
   }

   return ret;
}

/* What a write to one of its halves makes of the color at the address */
static INLINE uint16_t new_color(uint32_t A, uint8_t V)
{
   const uint16_t color = vce.color_table[vce.ctaddress];

   return (A & 1) ? (color & 0x0FF) | ((V & 1) << 8) : (color & 0x100) | V;
}

/* Whether that needs the picture brought up to date, as its pixels up to here
 * have the old one */
static INLINE bool color_needs_sync(uint16_t color)
{
   return color != vce.color_table[vce.ctaddress]
      && (HuCPU.timestamp - vce.last_ts >= (uint32_t)vce.hblank_counter
            || (!vce.skipframe && in_picture()));
}

static void write_color(uint16_t color)
{
   uint16_t *entry = &vce.color_table[vce.ctaddress];

   if (*entry == color)
      return;

   if (color_needs_sync(color))
      sync_to(HuCPU.timestamp);

   *entry = color;
   fix_color(vce.ctaddress);
}

void VCE_Write(uint32_t A, uint8_t V)
{
   switch (A & 0x7)
   {
      case 0:
         sync_to(HuCPU.timestamp);

         /* FIXME: This is wrong. A total fix requires to change what
          * clock_divider means. */
         if ((V & 0x3) != vce.dot_clock)
            vce.clock_divider = 0;
         set_cr(V);
         vce.vram_ts[0]       = vce.last_ts;
         vce.vram_ts[1]       = vce.last_ts;
         HuC6280_SetEvent(calc_next_irq());
         break;

      case 2:
         vce.ctaddress = (vce.ctaddress & 0x100) | V;
         break;

      case 3:
         vce.ctaddress = (vce.ctaddress & 0x0FF) | ((V & 1) << 8);
         break;

      case 4:
         write_color(new_color(A, V));
         break;

      case 5:
         write_color(new_color(A, V));
         vce.ctaddress = (vce.ctaddress + 1) & 0x1FF;
         break;
   }
}

static bool vram_free(unsigned chip)
{
   return (int32_t)(vce.vram_ts[chip] - HuCPU.timestamp) > 0;
}

/* It may have changed what comes next, or have waited until something ended. */
static void after_access(unsigned chip)
{
   int32_t time = VDC_VRAMTime(&VDC[chip]) * vce.dot_clock_ratio
      - vce.clock_divider;

   if (time > vce.hblank_counter)
      time = vce.hblank_counter;
   if (time > vce.vblank_counter)
      time = vce.vblank_counter;

   vce.vram_ts[chip] = vce.last_ts + time;

   /* A wait that took too long ends after the last sync. */
   HuC6280_SetEvent(calc_next_irq() - (int32_t)(HuCPU.timestamp - vce.last_ts));
}

bool VCE_ReadNow(uint32_t A, uint8_t *value)
{
   unsigned chip = 0;

   if (A & 0x400)
   {
      *value = VCE_Read(A);
      return true;
   }

   if (vce.sgfx)
   {
      if (A & 0x8)
         return false;

      chip = (A >> 4) & 1;
   }

   if (VDC_ReadNeedsSync(&VDC[chip], A, vram_free(chip)))
      return false;

   *value = VDC_Read(&VDC[chip], A);
   return true;
}

uint8_t VCE_ReadVDC(uint32_t A)
{
   uint8_t ret;
   unsigned chip = 0;

   if (vce.sgfx)
   {
      switch (A & 0x1F)
      {
         case 0x8: return vce.priority[0];
         case 0x9: return vce.priority[1];
         case 0xA: return vce.winwidths[0];
         case 0xB: return vce.winwidths[0] >> 8;
         case 0xC: return vce.winwidths[1];
         case 0xD: return vce.winwidths[1] >> 8;
      }

      if (A & 0x8)
         return 0;

      chip = (A >> 4) & 1;
   }

   if (!VDC_ReadNeedsSync(&VDC[chip], A, vram_free(chip)))
      ret = VDC_Read(&VDC[chip], A);
   else
   {
      sync_to(HuCPU.timestamp);
      ret = VDC_Read(&VDC[chip], A);
      after_access(chip);
   }

   return ret;
}

static void write_vpc(uint32_t A, uint8_t V)
{
   const unsigned window = (A >> 2) & 1;

   sync_to(HuCPU.timestamp);

   switch (A & 0x1F)
   {
      case 0x8:
      case 0x9:
         vce.priority[A & 1]   = V;
         break;

      case 0xA:
      case 0xC:
         vce.winwidths[window] = (vce.winwidths[window] & 0x300) | V;
         break;

      case 0xB:
      case 0xD:
         vce.winwidths[window] = (vce.winwidths[window] & 0x0FF)
            | ((V & 3) << 8);
         break;

      case 0xE:
         vce.st_mode           = V & 1;
         break;
   }
}

bool VCE_WriteNow(uint32_t A, uint8_t V)
{
   unsigned chip = 0;

   if (A & 0x400)
   {
      switch (A & 0x7)
      {
         case 0:
            return false;

         case 4:
         case 5:
            if (color_needs_sync(new_color(A, V)))
               return false;
            break;
      }

      VCE_Write(A, V);
      return true;
   }

   if (vce.sgfx)
   {
      if (A >> 31)
         A |= vce.st_mode << 4;

      if (A & 0x8)
         return false;

      chip = (A >> 4) & 1;
   }

   return VDC_WriteNow(&VDC[chip], A, V, vram_free(chip));
}

void VCE_WriteVDC(uint32_t A, uint8_t V)
{
   unsigned chip = 0;

   if (VCE_WriteNow(A, V))
      return;

   if (vce.sgfx)
   {
      if (A >> 31)
         A |= vce.st_mode << 4;

      if (A & 0x8)
      {
         write_vpc(A, V);
         return;
      }

      chip = (A >> 4) & 1;
   }

   sync_to(HuCPU.timestamp);
   VDC_Write(&VDC[chip], A, V);
   after_access(chip);
}

void VCE_SetVDCUnlimitedSprites(bool nospritelimit)
{
   VDC[0].unlimited_sprites = nospritelimit;
   VDC[1].unlimited_sprites = nospritelimit;
}

void VCE_SetShowHorizOS(bool show)
{
   vce.ShowHorizOS = show;
}

void VCE_Init(bool want_sgfx)
{
   unsigned i;

   memset(&vce, 0, sizeof(vce));

   vce.sgfx           = want_sgfx;
   vce.cd_event       = 1;

   VDC_Init(&VDC[0]);
   VDC_Init(&VDC[1]);

   for (i = 0; i < LINE_PIXELS; i++)
      vce.blank_line[i] = VDC_BORDER;
}

void VCE_Reset(void)
{
   unsigned i;

   vce.last_ts           = 0;
   vce.vram_ts[0]        = 0;
   vce.vram_ts[1]        = 0;
   vce.pixel_offset      = LINE_PIXELS;
   vce.clock_divider     = 0;
   vce.ws_counter        = 0;
   vce.scanline          = 0;
   vce.CR                = 0;
   vce.dot_clock         = 0;
   vce.dot_clock_ratio   = vce_ratios[0];
   vce.lc263             = false;
   vce.bw                = false;
   vce.ctaddress         = 0;
   vce.hblank            = true;
   vce.vblank            = true;
   vce.NeedSLReset       = false;
   vce.hblank_counter    = 237;
   vce.vblank_counter    = 4095 + 30;

   for (i = 0; i < 0x200; i++)
      vce.color_table[i] = ((i ^ (i >> 3)) & 1) ? 0x000 : 0x1FF;
   fix_all_colors();

   VDC_Reset(&VDC[0]);
   if (vce.sgfx)
      VDC_Reset(&VDC[1]);

   vce.priority[0]       = 0x11;
   vce.priority[1]       = 0x11;
   vce.winwidths[0]      = 0;
   vce.winwidths[1]      = 0;
   vce.window_counter[0] = 0x40;
   vce.window_counter[1] = 0x40;
   vce.st_mode           = 0;

   set_line_ptr();
}

static int32_t clamp(int32_t v, int32_t low, int32_t high)
{
   return (v < low) ? low : (v > high) ? high : v;
}

int VCE_StateAction(StateMem *sm, int load, int data_only)
{
   /* Only for versions that go by it */
   static int32_t child_event[2] = { 1, 1 };

   static SFORMAT VCE_StateRegs[] =
   {
      SFVARN(vce.CR, "VCECR"),
      SFVARN(vce.ws_counter, "ws_counter"),
      SFVARN(vce.ctaddress, "ctaddress"),
      SFVARN(vce.color_table, "color_table"),
      SFVARN(vce.clock_divider, "clock_divider"),
      SFVARN(child_event, "child_event"),
      SFVARN(vce.scanline, "scanline"),
      SFVARN(vce.pixel_offset, "pixel_offset"),
      SFVARN(vce.hblank_counter, "hblank_counter"),
      SFVARN(vce.vblank_counter, "vblank_counter"),
      SFVARBN(vce.hblank, "hblank"),
      SFVARBN(vce.vblank, "vblank"),
      SFVARBN(vce.NeedSLReset, "NeedSLReset"),
      SFEND
   };

   static SFORMAT VPC_StateRegs[] =
   {
      SFVARN(vce.priority, "priority"),
      SFVARN(vce.winwidths, "winwidths"),
      SFVARN(vce.st_mode, "st_mode"),
      SFVARN(vce.window_counter, "window_counter"),
      SFEND
   };

   int ret;

   if (!load)
   {
      child_event[0]    = VDC_NextEvent(&VDC[0]);
      child_event[1]    = vce.sgfx ? VDC_NextEvent(&VDC[1]) : 1;
   }

   ret = MDFNSS_StateAction(sm, load, data_only, VCE_StateRegs, "VCE", false);

   if (vce.sgfx)
      ret &= MDFNSS_StateAction(sm, load, data_only, VPC_StateRegs, "VPC", false);

   if (load)
   {
      unsigned i;

      for (i = 0; i < 0x200; i++)
         vce.color_table[i] &= 0x1FF;

      vce.ctaddress        &= 0x1FF;
      vce.st_mode          &= 1;
      vce.scanline          = clamp(vce.scanline, 0, FRAME_LINES);
      vce.pixel_offset      = clamp(vce.pixel_offset, LINE_PIXELS - 208,
            2 * LINE_PIXELS);
      vce.hblank_counter    = clamp(vce.hblank_counter, 1, 1365);
      vce.vblank_counter    = clamp(vce.vblank_counter, 1, 400000);
      vce.window_counter[0] = clamp(vce.window_counter[0], 0, 4096);
      vce.window_counter[1] = clamp(vce.window_counter[1], 0, 4096);
      if (vce.cd_event < 1)
         vce.cd_event       = 1;

      vce.vram_ts[0]        = vce.last_ts;
      vce.vram_ts[1]        = vce.last_ts;

      set_cr(vce.CR);
      vce.clock_divider     = (uint32_t)vce.clock_divider % vce.dot_clock_ratio;
      fix_all_colors();
   }

   ret    &= VDC_StateAction(sm, load, data_only, 0);
   if (vce.sgfx)
      ret &= VDC_StateAction(sm, load, data_only, 1);

   return ret;
}

#if defined(PIXELS_SSE2) && !defined(WANT_32BPP)
#define WIDEN_EIGHT
static void widen_eight(bpp_t *out, const bpp_t *in, int scale)
{
   const __m128i v = PIXELS_LOAD(in);

   if (scale == 3)
   {
      const __m128i a = _mm_shufflelo_epi16(v, _MM_SHUFFLE(1, 0, 0, 0));
      const __m128i b = _mm_shufflelo_epi16(v, _MM_SHUFFLE(2, 2, 1, 1));
      const __m128i c = _mm_shufflelo_epi16(v, _MM_SHUFFLE(3, 3, 3, 2));
      const __m128i d = _mm_shufflehi_epi16(v, _MM_SHUFFLE(1, 0, 0, 0));
      const __m128i e = _mm_shufflehi_epi16(v, _MM_SHUFFLE(2, 2, 1, 1));
      const __m128i f = _mm_shufflehi_epi16(v, _MM_SHUFFLE(3, 3, 3, 2));

      PIXELS_STORE(out, _mm_unpacklo_epi64(a, b));
      PIXELS_STORE(out + 8, _mm_unpacklo_epi64(c, _mm_srli_si128(d, 8)));
      PIXELS_STORE(out + 16, _mm_unpackhi_epi64(e, f));
   }
   else
   {
      const __m128i a = _mm_unpacklo_epi16(v, v);
      const __m128i b = _mm_unpackhi_epi16(v, v);

      if (scale == 2)
      {
         PIXELS_STORE(out, a);
         PIXELS_STORE(out + 8, b);
      }
      else
      {
         PIXELS_STORE(out, _mm_unpacklo_epi32(a, a));
         PIXELS_STORE(out + 8, _mm_unpackhi_epi32(a, a));
         PIXELS_STORE(out + 16, _mm_unpacklo_epi32(b, b));
         PIXELS_STORE(out + 24, _mm_unpackhi_epi32(b, b));
      }
   }
}
#elif defined(PIXELS_NEON) && !defined(WANT_32BPP)
#define WIDEN_EIGHT
static void widen_eight(bpp_t *out, const bpp_t *in, int scale)
{
   uint16x8x4_t v;

   v.val[0] = v.val[1] = v.val[2] = v.val[3] = vld1q_u16(in);

   if (scale == 4)
      vst4q_u16(out, v);
   else if (scale == 3)
   {
      uint16x8x3_t w;
      w.val[0] = w.val[1] = w.val[2] = v.val[0];
      vst3q_u16(out, w);
   }
   else
   {
      uint16x8x2_t w;
      w.val[0] = w.val[1] = v.val[0];
      vst2q_u16(out, w);
   }
}
#endif

/* Makes a line of a frame with more than one dot clock as wide as the widest.
 * That is in place, so from right to left. "scale" is 2 to 4. */
static void widen_line(bpp_t *line, int width, int scale)
{
   int i = width;

#ifdef WIDEN_EIGHT
   for (; i >= 8; i -= 8)
      widen_eight(line + (i - 8) * scale, line + i - 8, scale);
#endif

   while (i-- > 0)
   {
      const bpp_t pix  = line[i];
      bpp_t *out       = line + i * scale;
      out[0]           = pix;
      out[1]           = pix;
      out[scale - 1]   = pix;
      out[scale >> 1]  = pix;
   }
}

void VCE_EndFrame(MDFN_Rect *DisplayRect)
{
   static const int line_widths[2][4] =
   {
      { 256,      341,      512,      512 },
      { 256 + 24, 341 + 32, 512 + 48, 512 + 48 }
   };

   const int *widths = line_widths[vce.ShowHorizOS ? 1 : 0];
   bool scale_hires  = vce.hires;
   int rate, width, start;

   note_resolution();

   if (!scale_hires
         && resolution.seen[0] + resolution.seen[1] + resolution.seen[2] > 1)
   {
      int i;

      for (i = 0; i < scanline_info_count - 1; i++)
      {
         int line;
         int scale      = 0;
         int from       = scanline_info[i].line;
         int to         = scanline_info[i + 1].line;

         rate           = scanline_info[i].rate;

         if (!resolution.seen[1])
         {
            /* 512 */
            if (rate != 0)
               continue;
            scale       = 2;
         }
         else if (setting_pce_scaling == 1)
         {
            /* 341: centers those with 256 */
            if (rate != 0)
               continue;
         }
         else
         {
            /* 1024 */
            scale       = vce_ratios[rate];
            scale_hires = true;
         }

         if (vce.skipframe)
            continue;

         /* Only those in the picture have been drawn. */
         if (from < 14 + vce.scanline_start)
            from        = 14 + vce.scanline_start;
         if (to > 15 + vce.scanline_end)
            to          = 15 + vce.scanline_end;

         for (line = from; line < to; line++)
         {
            bpp_t *out = vce.fb + line * vce.pitch32;

            if (scale)
               widen_line(out, widths[rate], scale);
            else
            {
               const int adjust = (widths[1] - widths[0]) / 2;

               memmove(out + adjust, out, widths[0] * sizeof(*out));
               memset(out, 0, adjust * sizeof(*out));
               memset(out + widths[0] + adjust, 0, (adjust + 1) * sizeof(*out));
            }
         }
      }
   }

   rate  = resolution.rate;
   width = (resolution.width + 1) * 8;
   start = resolution.start * 8;

   if (setting_pce_crop_h_overscan)
   {
      static const int horiz_start[4] = { 16, 40, 80, 80 };
      static const int horiz_width[4] = { 256, 320, 512, 512 };
      static const int horiz_over[4]  = { 280, 376, 608, 608 };

      /* Mednafen overscan: 256 - 341.3 - 512, 280 - 373.3 - 560 = clean 1024 dot clock scaling math */
      static const int horiz_adjust[4] = { 32 - 24, (59 - 32) + 2, (160 - 48) + 16, (160 - 48) + 16 };

      /*
      Horizontal Overscan
      2  2 31 3 `` 16 256 16 = 288 `` 12 256 12 = 280    Bonk's Adventure
      2  2 31 4 `` 16 256 16 = 288 `` 12 256 12 = 280    240p test suite (*)
      2  3 31 4 `` 24 256  8 = 288 `` 20 256  4 = 280    Super Darius
        -----------------------------------------------    Final Blaster


      3  6 37 7 `` 48 304 48 = 400 `` 34 304 35 = 373    Wizardry
      3  5 39 6 `` 40 320 40 = 400 `` 26 320 27 = 373    240p test suite (*)
      3  4 41 6 `` 32 336 32 = 400 `` 18 336 19 = 373    R-Type I (U)
      3  3 43 6 `` 24 352 24 = 400 `` 10 352 11 = 373    Ninja Spirit
      2  3 43 3 `` 24 352 24 = 400 `` 10 352 11 = 373    TV Sports Basketball  (16px left/right crop)
      9  4 43 4 `` 32 352 16 = 400 `` xx 352 xx = 373    Addams Family         (376 + overdraw)
      2  5 43 6 `` 40 352  8 = 400 `` xx 352 xx = 373    Asuka 120% dialogue   (376 + overdraw)
      2  4 45 6 `` 32 368  0 = 400 ``  2 368  3 = 373    Asuka 120% logo       (376 + overdraw)


      5 10 63 8 `` 80 512 80 = 672 `` 24 512 24 = 560    240p test suite (*)
      2 12 63 0 `` 96 512 64 = 672 `` 40 512  8 = 560    Asuka 120% multi-res
      0  8 67 0 `` 64 544 64 = 672 ``  8 544  8 = 560    TV Sports Basketball
      */

      if (width >= horiz_width[rate] && start < horiz_over[rate])
      {
         if (width + start > horiz_over[rate])
            width = horiz_over[rate] - start;

         DisplayRect->x = start;
         DisplayRect->w = width;
      }
      else
      {
         DisplayRect->x = horiz_start[rate];
         DisplayRect->w = horiz_width[rate];
      }

      DisplayRect->x -= horiz_adjust[rate] / 2;

      /* All lines go further to the left than that at their own dot clock, but
       * not at another. */
      if (DisplayRect->x < 0
            && resolution.seen[0] + resolution.seen[1] + resolution.seen[2] > 1)
         DisplayRect->x = 0;

      if (scale_hires)
      {
         DisplayRect->x *= vce_ratios[rate];
         DisplayRect->w *= vce_ratios[rate];

         if (rate == 1)
            DisplayRect->x += 2;
      }
   }
   else
   {
      DisplayRect->x = 0;

      if (scale_hires)
         DisplayRect->w = 1024 + (vce.ShowHorizOS ? 96 : 0);
      else
         DisplayRect->w = widths[rate] + ((rate == 1) ? 2 : 0);
   }

   /* Not if there are lines at the lower dot clock, as wide as these */
   if (     setting_pce_max_width_352 && rate == 1
         && !(scale_hires && resolution.seen[0]))
   {
      const int max = setting_pce_max_width_352
         * (scale_hires ? vce_ratios[1] : 1);

      if (DisplayRect->w > max)
      {
         DisplayRect->x += (DisplayRect->w - max) / 2;
         DisplayRect->w  = max;
      }
   }

   vce_resolution.max_rate = scale_hires ? 4 : rate;
   vce_resolution.res_256  = resolution.seen[0];
   vce_resolution.res_352  = resolution.seen[1];
   vce_resolution.res_512  = resolution.seen[2];

   DisplayRect->y = 14 + vce.scanline_start;
   DisplayRect->h = vce.scanline_end - vce.scanline_start + 1;
}
