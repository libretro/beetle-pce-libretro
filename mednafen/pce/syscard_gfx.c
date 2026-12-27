/* This program is free software; you can redistribute it and/or modify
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


/* GRP_BIOS, written from the manual, and from what it was seen to draw. All of
 * it is on an area of 256x256 dots in VRAM: the patterns of 32x32 characters
 * one after the other, with 16 colors.
 *
 * That of the original goes on forever if it fills something with a slanted
 * border. This one stops there. */

#include <stdlib.h>
#include <string.h>

#include "../hw_video/huc6270/vdc.h"
#include "syscard.h"
#include "syscard_gfx.h"

#define SIZE       256
#define ROW_BYTES  (SIZE / 8)
#define AREA_WORDS 0x4000

/* Its variables. A program that does not call it can use them for its own. */
#define STACK_ADR  0x20E4       /* For fills, which need none here */
#define POINT      0x20ED       /* What VI_POINT found */
#define AREA_ADR   0x2616
#define FONT_TYPE  0x2618

#define AL 0x20F8
#define AH 0x20F9
#define BL 0x20FA
#define BH 0x20FB
#define CL 0x20FC
#define CH 0x20FD
#define DL 0x20FE
#define DH 0x20FF

/* The type of the font */
#define FONT_SIZE  0x03         /* 16 dots with none of these, or else 12 */
#define FONT_USER  0x04         /* BX has the address of it */

#define KEEP_BACK  0x40         /* These dots stay what they are */
#define KEEP_FORE  0x80

/* The cycles that it takes for a dot of a line, one that is painted, and for a
 * byte of a row */
#define DOT_TIME   500
#define PAINT_TIME 1000
#define BYTE_TIME  430

/* A bit for each dot, with the left one on top */
typedef uint8_t dots_t[SIZE][ROW_BYTES];

static uint32_t area;

/* A write can still be on its way when the next word is read. */
static uint32_t written_at;
static uint16_t written;

static uint32_t rd16(uint32_t address)
{
   return SysCard_Read(address) | (SysCard_Read(address + 1) << 8);
}

static void wr16(uint32_t address, uint32_t value)
{
   SysCard_Write(address, (uint8_t)value);
   SysCard_Write(address + 1, (uint8_t)(value >> 8));
}

static void vdc(uint8_t reg, uint32_t value)
{
   SysCard_Out(0x0000, reg);
   SysCard_Out(0x0002, (uint8_t)value);
   SysCard_Out(0x0003, (uint8_t)(value >> 8));
}

static void write_word(uint32_t address, uint32_t value)
{
   vdc(0x00, address);
   vdc(0x02, value);
   written_at = address & 0xFFFF;
   written    = (uint16_t)value;
}

static uint32_t read_word(uint32_t address)
{
   address &= 0xFFFF;
   if (address == written_at)
      return written;
   return (address < 0x8000) ? VDC[0].VRAM[address] : 0;
}

/* Where the 8 dots from x * 8 on are. The planes 2 and 3 come 8 words later. */
static uint32_t word_at(unsigned x, unsigned y)
{
   return area + (y >> 3) * (ROW_BYTES * 16) + x * 16 + (y & 7);
}

static void set_dots(unsigned x, unsigned y, unsigned fore, unsigned back,
      unsigned fore_color, unsigned back_color)
{
   unsigned i;
   const uint32_t at = word_at(x, y);
   const unsigned both = fore | back;

   if (!both)
      return;

   for (i = 0; i < 2; i++)
   {
      uint32_t word = read_word(at + i * 8) & ~(both | (both << 8));

      if (fore_color & 1)
         word |= fore;
      if (fore_color & 2)
         word |= fore << 8;
      if (back_color & 1)
         word |= back;
      if (back_color & 2)
         word |= back << 8;

      write_word(at + i * 8, word);
      fore_color >>= 2;
      back_color >>= 2;
   }
}

static void set_dot(unsigned x, unsigned y, unsigned color)
{
   set_dots(x >> 3, y, 0x80 >> (x & 7), 0, color, 0);
}

static unsigned get_dot(unsigned x, unsigned y)
{
   const uint32_t at    = word_at(x >> 3, y);
   const unsigned shift = 7 - (x & 7);
   const uint32_t low   = read_word(at) >> shift;
   const uint32_t high  = read_word(at + 8) >> shift;

   return (low & 1) | ((low >> 7) & 2) | ((high & 1) << 2)
      | ((high >> 5) & 8);
}

static uint32_t draw_row(unsigned y, unsigned from, unsigned to, unsigned color)
{
   unsigned x;

   for (x = from >> 3; x <= to >> 3; x++)
   {
      unsigned mask = 0xFF;

      if (x == from >> 3)
         mask      &= 0xFF >> (from & 7);
      if (x == to >> 3)
         mask      &= 0xFF << (7 - (to & 7));
      set_dots(x, y, mask, 0, color, 0);
   }

   return ((to >> 3) - (from >> 3) + 1) * BYTE_TIME;
}

static uint32_t draw_line(int x, int y, int to_x, int to_y, unsigned color)
{
   int i;
   const int across = abs(to_x - x);
   const int down   = abs(to_y - y);
   const int steps  = (across >= down) ? across : down;
   const int step_x = (to_x < x) ? -1 : 1;
   const int step_y = (to_y < y) ? -1 : 1;
   int rest         = (steps + 1) / 2;

   if (!down)
      return draw_row(y, (x < to_x) ? x : to_x, (x < to_x) ? to_x : x, color);

   if (!across)
   {
      /* This leaves out the last one. */
      if (to_y < y)
         y = to_y;
      for (i = 0; i < down; i++)
         set_dot(x, y + i, color);
      return down * DOT_TIME;
   }

   for (i = 0; i <= steps; i++)
   {
      set_dot(x, y, color);

      if (across >= down)
      {
         x    += step_x;
         rest += down;
         if (rest > steps)
         {
            rest -= steps;
            y    += step_y;
         }
      }
      else
      {
         y    += step_y;
         rest += across;
         if (rest > steps)
         {
            rest -= steps;
            x    += step_x;
         }
      }
   }

   return (steps + 1) * DOT_TIME;
}

static uint32_t draw_box(unsigned color, int filled)
{
   unsigned y;
   uint32_t time   = 0;
   unsigned left   = SysCard_Read(AH);
   unsigned top    = SysCard_Read(AL);
   unsigned right  = SysCard_Read(BH);
   unsigned bottom = SysCard_Read(BL);

   if (right < left)
   {
      const unsigned x = left;
      left             = right;
      right            = x;
   }
   if (bottom < top)
   {
      y                = top;
      top              = bottom;
      bottom           = y;
   }

   for (y = top; y <= bottom; y++)
   {
      if (filled || y == top || y == bottom)
         time += draw_row(y, left, right, color);
      else
      {
         set_dot(left, y, color);
         set_dot(right, y, color);
         time += 2 * DOT_TIME;
      }
   }

   return time;
}

/* The dots with any of the colors in "colors" */
static void find_dots(dots_t open, unsigned colors)
{
   unsigned x, y, i;

   for (y = 0; y < SIZE; y++)
      for (x = 0; x < ROW_BYTES; x++)
      {
         const uint32_t at   = word_at(x, y);
         const uint32_t low  = read_word(at);
         const uint32_t high = read_word(at + 8);
         unsigned found      = 0;

         for (i = 0; i < 16; i++)
            if (colors & (1 << i))
               found |= (i & 1 ? low : ~low) & (i & 2 ? low >> 8 : ~(low >> 8))
                  & (i & 4 ? high : ~high)
                  & (i & 8 ? high >> 8 : ~(high >> 8));
         open[y][x] = (uint8_t)found;
      }
}

/* Adds what can be reached in a row from the dots that are there and those next
 * to it. Returns if that was any. */
static int grow_row(uint8_t *row, const uint8_t *next, const uint8_t *open)
{
   int i;
   unsigned carry = 0;
   int any        = 0;

   for (i = 0; i < ROW_BYTES; i++)
   {
      unsigned now = (row[i] | next[i] | carry) & open[i];
      now         |= (now >> 1) & open[i];
      now         |= (now >> 1) & open[i];
      now         |= (now >> 1) & open[i];
      now         |= (now >> 1) & open[i];
      now         |= (now >> 1) & open[i];
      now         |= (now >> 1) & open[i];
      now         |= (now >> 1) & open[i];
      any         |= now ^ row[i];
      row[i]       = (uint8_t)now;
      carry        = (now & 1) << 7;
   }

   if (!any)
      return 0;

   carry = 0;
   for (i = ROW_BYTES - 1; i >= 0; i--)
   {
      unsigned now = (row[i] | carry) & open[i];
      now         |= (now << 1) & open[i];
      now         |= (now << 1) & open[i];
      now         |= (now << 1) & open[i];
      now         |= (now << 1) & open[i];
      now         |= (now << 1) & open[i];
      now         |= (now << 1) & open[i];
      now         |= (now << 1) & open[i];
      row[i]       = (uint8_t)now;
      carry        = now >> 7;
   }

   return 1;
}

static uint32_t paint(unsigned x, unsigned y, unsigned color, unsigned colors)
{
   static dots_t open, reached;
   static const uint8_t none[ROW_BYTES] = { 0 };
   uint8_t start[ROW_BYTES];
   int more;
   int i;
   uint32_t count = 0;

   if (!(colors & (1 << get_dot(x, y))))
      return DOT_TIME;

   find_dots(open, colors);
   memset(reached, 0, sizeof(reached));
   memset(start, 0, sizeof(start));
   start[x >> 3] = 0x80 >> (x & 7);
   grow_row(reached[y], start, open[y]);

   do
   {
      more    = 0;
      for (i = 0; i < SIZE; i++)
         more |= grow_row(reached[i], i ? reached[i - 1] : none, open[i]);
      for (i = SIZE - 2; i >= 0; i--)
         more |= grow_row(reached[i], reached[i + 1], open[i]);
   } while (more);

   for (y = 0; y < SIZE; y++)
      for (x = 0; x < ROW_BYTES; x++)
      {
         unsigned dots;

         set_dots(x, y, reached[y][x], 0, color, 0);
         for (dots = reached[y][x]; dots; dots &= dots - 1)
            count++;
      }

   return count * PAINT_TIME;
}

/* A character, with each of its dots as so many. What does not fit is left
 * out. Returns the number of dots, or 0 if there is none for the code. */
static uint32_t draw_character(unsigned wide, unsigned high)
{
   unsigned x, y, i;
   uint16_t lines[16];
   const unsigned left  = SysCard_Read(AH);
   const unsigned top   = SysCard_Read(AL);
   const unsigned flags = SysCard_Read(CL);
   const unsigned fore  = SysCard_Read(DL);
   const unsigned type  = SysCard_Read(FONT_TYPE);
   const uint32_t code  = rd16(BL);
   const unsigned size  = (type & FONT_SIZE) ? 12 : 16;

   if (type & FONT_USER)
      for (i = 0; i < 16; i++)
         lines[i] = (uint16_t)((SysCard_Read((code + i * 2) & 0xFFFF) << 8)
               | SysCard_Read((code + i * 2 + 1) & 0xFFFF));
   else if (!SysCard_Glyph(code, size == 12, lines))
      return 0;

   for (y = 0; y < size * high && top + y < SIZE; y++)
   {
      const unsigned line = lines[y / high];
      unsigned set        = 0;
      unsigned clear      = 0;

      for (x = 0; x < size * wide && left + x < SIZE; x++)
      {
         const unsigned at  = left + x;
         const unsigned dot = 0x80 >> (at & 7);

         if (line & (0x8000 >> (x / wide)))
            set   |= dot;
         else
            clear |= dot;

         if (dot == 1 || x + 1 == size * wide)
         {
            set_dots(at >> 3, top + y, (flags & KEEP_FORE) ? 0 : set,
                  (flags & KEEP_BACK) ? 0 : clear, fore, flags);
            set    = 0;
            clear  = 0;
         }
      }
   }

   return size * size * wide * high;
}

/* Characters of the area on the screen. The rows in the BAT are 32 apart, but
 * the first one counts as if they were 128. */
static uint32_t show_window(void)
{
   unsigned x, y;
   const unsigned columns = SysCard_Read(CH) ? SysCard_Read(CH) : 256;
   const unsigned rows    = SysCard_Read(CL) ? SysCard_Read(CL) : 256;
   const uint32_t bank    = (uint32_t)(SysCard_Read(DL) & 0xF) << 12;
   const uint32_t to      = SysCard_Read(BL) * 128 + SysCard_Read(BH);
   const uint32_t from    = (area >> 4) + (SysCard_Read(AL) >> 3) * ROW_BYTES
      + (SysCard_Read(AH) >> 3);

   for (y = 0; y < rows; y++)
      for (x = 0; x < columns; x++)
         write_word(to + y * 32 + x,
               bank | ((from + y * ROW_BYTES + x) & 0xFFF));

   return rows * (100 + columns * 60);
}

uint32_t SysCardGfx_Call(unsigned function, int *carry)
{
   uint32_t time;
   const unsigned x     = SysCard_Read(AH);
   const unsigned y     = SysCard_Read(AL);
   const unsigned color = SysCard_Read(DL) & 0xF;

   *carry     = function >= 0x08 && function != 0x0C && function != 0x0D;
   area       = rd16(AREA_ADR);
   written_at = ~(uint32_t)0;

   /* This waits until nothing is on its way to VRAM. */
   if (function >= 0x05 && function != 0x0C && function != 0x0D)
   {
      SysCard_Out(0x0000, 0x02);
      SysCard_In(0x0003);
   }

   switch (function)
   {
      case 0x00: /* VI_GINIT */
         wr16(AREA_ADR, rd16(AL) & 0xFFE0);
         wr16(STACK_ADR, rd16(BL));
         return 106;

      case 0x01: /* VI_CASHCLR: nothing is kept here */
         return 70;

      case 0x02: /* VI_STRTADR */
         wr16(AL, area);
         wr16(BL, rd16(STACK_ADR));
         return 94;

      case 0x03: /* VI_GETADRS */
         wr16(AL, word_at(x >> 3, y));
         SysCard_Write(BH, (uint8_t)(x & 7));
         return 179;

      case 0x04: /* VI_CLS */
         {
            uint32_t i;
            for (i = 0; i < AREA_WORDS; i++)
               write_word(area + i, 0);
         }
         return AREA_WORDS * 36;

      case 0x05: /* VI_PSET */
         set_dot(x, y, color);
         return DOT_TIME;

      case 0x06: /* VI_POINT */
         SysCard_Write(POINT, (uint8_t)get_dot(x, y));
         return 397;

      case 0x07: /* VI_LINE */
         return draw_line(x, y, SysCard_Read(BH), SysCard_Read(BL), color);

      case 0x08: /* VI_BOX */
         return draw_box(color, 0);

      case 0x09: /* VI_BOXF */
         return draw_box(color, 1);

      case 0x0A: /* VI_FLOOD */
         return paint(x, y, color, (1 << get_dot(x, y)) & ~(1 << color));

      case 0x0B: /* VI_PAINT: BX has a bit for each color to stop at */
         return paint(x, y, color, 0xFFFF & ~(rd16(BL) | (1 << color)));

      case 0x0C: /* VI_GWINDOW */
         return show_window();

      case 0x0D: /* VI_GFONT */
         SysCard_Write(FONT_TYPE, (uint8_t)y);
         return 69;

      case 0x0E: /* VI_PUTFONT */
         time = draw_character(1, 1);
         return time ? 30000 : 269;

      case 0x0F: /* VI_SYMBOL */
         {
            const unsigned times = SysCard_Read(CH);
            time = draw_character((times & 0xF) + 1, (times >> 4) + 1);
            return time ? time * 300 + 280000 : 269;
         }
   }

   return 60;
}
