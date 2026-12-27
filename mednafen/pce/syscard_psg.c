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

/* PSG_BIOS, written from the manual of the driver, and from what it was seen to
 * write to the PSG for tunes made for that. The manual has the format of the
 * data that games have for it.
 *
 * There are 6 tracks for music and 6 for effects. An effect is heard instead of
 * the music on its channel, which goes on in the meantime. */

#include <math.h>
#include <string.h>

#include "syscard.h"
#include "syscard_psg.h"

#define CHANNELS    6
#define TRACKS      (CHANNELS * 2)      /* Those of the effects come last */
#define STACK_SIZE  16

#define BUILT_IN_WAVES     45
#define BUILT_IN_ENVELOPES 16

/* $20E7: how it is called */
#define MAIN_SYNC   0x20E7
#define BY_VSYNC    0x01
#define IDLE        0x80

/* Where a card keeps the settings */
#define INDEX_ADR      0x22D0
#define WAVE_ADR       0x22D2
#define ENVELOPE_ADR   0x22D5
#define FM_ADR         0x22D7
#define PE_ADR         0x22D9
#define PERCUSSION_ADR 0x22DB
#define CALLS          0x22DD   /* Of the timer that are left out */
#define STATUS         0x22DE
#define TIMER_MODE     0x22DF
#define TRACK_BANKS    0x22EB
#define ALL_STOPPED    0xC0

enum { BY_OFF = 1, BY_ASTOP };

enum { MODE_TONE, MODE_PERCUSSION, MODE_NOISE };

/* All of the same type, for the state */
typedef struct
{
   int32_t active;
   int32_t pc;
   int32_t length;       /* Ticks to go */
   int32_t gate;         /* The same until the key is let go */
   int32_t time_base;    /* 0: a byte for the length of each note */
   int32_t octave;
   int32_t transpose;
   int32_t ratio;
   int32_t tie;
   int32_t segno;
   int32_t stack[STACK_SIZE];
   int32_t depth;
   int32_t mode;
   int32_t note;         /* What it plays: the period, or a noise */
   int32_t is_noise;
   int32_t key;          /* As it was pressed: 0 for a rest */
   int32_t beat;         /* Where it is in the data of a percussion */
   int32_t correction;   /* Bits to shift what is added to the period */
   int32_t correct_by;   /* The octave for that */

   int32_t volume;
   int32_t volume_step, volume_part;
   int32_t pan_left, pan_right;
   int32_t left_step, left_part;
   int32_t right_step, right_part;

   int32_t wave;
   int32_t new_wave;

   int32_t envelope;
   int32_t level;        /* 0 to $7FFF */
   int32_t env_pos;
   int32_t env_time;
   int32_t env_step;
   int32_t release;
   int32_t released;

   int32_t ticks;        /* Since the note began */
   int32_t detune;
   int32_t sweep, sweep_time, swept;
   int32_t fm, fm_delay, fm_pos;
   int32_t pe, pe_delay, pe_pos, pe_value;
} track_t;

static struct
{
   int32_t running;
   int32_t mode;         /* 0 to 5, of the system */
   int32_t banks[2];
   int32_t index, waves, envelopes, fms, pes, percussion;
   int32_t delay;        /* Of the music, in calls */
   int32_t wait;
   int32_t paused[2];
   int32_t muted;        /* Channels of the music */
   int32_t stopped;      /* Until the next sound */
   int32_t fade_speed, fade_part, fade;
   int32_t channel;      /* That of $0800 outside of the driver */
   int32_t sound;        /* To play from the next tick on, or -1 */
   int32_t reload;       /* For the timer, or -1 if it has it already */
} driver;

static track_t tracks[TRACKS];

/* Strength of the first 16 partials of each wave, 4 bits each. The waves are
 * not those of the original, but made to sound like them. */
static const uint8_t partials[BUILT_IN_WAVES][8] =
{
   { 0xF0, 0x50, 0x30, 0x20, 0x20, 0x20, 0x20, 0x10 },
   { 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
   { 0xF8, 0x54, 0x33, 0x22, 0x22, 0x22, 0x21, 0x11 },
   { 0x4D, 0xDA, 0xAE, 0x6C, 0xF3, 0x21, 0x45, 0x21 },
   { 0x5B, 0xFD, 0xFA, 0x68, 0x52, 0x14, 0x31, 0x21 },
   { 0xF6, 0x43, 0x32, 0x22, 0x21, 0x11, 0x11, 0x11 },
   { 0xF0, 0x40, 0x10, 0x10, 0x10, 0x00, 0x00, 0x00 },
   { 0x4F, 0x86, 0x33, 0x33, 0x22, 0x11, 0x11, 0x10 },
   { 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
   { 0xF1, 0x2D, 0x32, 0x21, 0x11, 0x11, 0x11, 0x10 },
   { 0xFB, 0x50, 0x34, 0x20, 0x23, 0x20, 0x22, 0x10 },
   { 0xF2, 0x12, 0x22, 0x23, 0x23, 0x33, 0x33, 0x31 },
   { 0xF4, 0x17, 0x00, 0x1C, 0x11, 0x11, 0x01, 0x10 },
   { 0xF1, 0x20, 0x21, 0x20, 0x20, 0x20, 0x20, 0x20 },
   { 0xF5, 0xA8, 0x21, 0x44, 0x21, 0x32, 0x21, 0x21 },
   { 0xDF, 0x0F, 0x70, 0x72, 0x02, 0x00, 0x00, 0x00 },
   { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F },
   { 0xEF, 0x09, 0x68, 0xA3, 0x00, 0x41, 0x56, 0x31 },
   { 0xF0, 0xF0, 0xE0, 0x00, 0x10, 0x00, 0x10, 0x00 },
   { 0xFC, 0x77, 0x31, 0x00, 0x00, 0x00, 0x00, 0x00 },
   { 0xF0, 0x40, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00 },
   { 0xF0, 0x07, 0x07, 0x00, 0x20, 0x20, 0x00, 0x00 },
   { 0xF0, 0x00, 0x70, 0x70, 0x00, 0x10, 0x20, 0x00 },
   { 0x3F, 0x87, 0x53, 0x22, 0x22, 0x23, 0x22, 0x20 },
   { 0xF7, 0x78, 0x42, 0x23, 0x32, 0x22, 0x21, 0x21 },
   { 0xF0, 0x40, 0x20, 0x10, 0x10, 0x10, 0x10, 0x10 },
   { 0xFE, 0x95, 0xA2, 0x44, 0x44, 0x26, 0x44, 0x40 },
   { 0x3F, 0x86, 0x22, 0x11, 0x12, 0x11, 0x11, 0x10 },
   { 0xF4, 0x60, 0x60, 0x30, 0x20, 0x10, 0x10, 0x00 },
   { 0x00, 0x0F, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00 },
   { 0xF0, 0x0A, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x00 },
   { 0xF4, 0x32, 0x21, 0x10, 0x00, 0x00, 0x00, 0x00 },
   { 0xE2, 0x26, 0x33, 0x2F, 0x23, 0x21, 0x21, 0x31 },
   { 0xF0, 0x1D, 0x20, 0x10, 0x10, 0x05, 0x00, 0x10 },
   { 0xFC, 0x7C, 0xF7, 0x4B, 0x34, 0x85, 0x22, 0x10 },
   { 0xFB, 0x36, 0x24, 0x23, 0x23, 0x24, 0x46, 0xD8 },
   { 0x1F, 0x35, 0x40, 0x45, 0x40, 0x22, 0x10, 0x00 },
   { 0x8F, 0x73, 0x53, 0x33, 0x11, 0x10, 0x22, 0x11 },
   { 0x9A, 0xF7, 0x31, 0x21, 0x00, 0x11, 0x10, 0x00 },
   { 0xF5, 0x42, 0x83, 0x31, 0x10, 0x21, 0x10, 0x31 },
   { 0xB5, 0x9E, 0x8F, 0x63, 0x65, 0xEC, 0x45, 0xA7 },
   { 0xBF, 0x3C, 0x2F, 0x21, 0x19, 0x12, 0x18, 0x10 },
   { 0xF4, 0x32, 0x21, 0x11, 0x31, 0x33, 0x23, 0x11 },
   { 0xF8, 0x21, 0x11, 0x11, 0x11, 0x11, 0x12, 0x21 },
   { 0x6F, 0x1E, 0x7B, 0x44, 0x31, 0x10, 0x11, 0x10 }
};

static uint8_t waves[BUILT_IN_WAVES][32];
static int waves_ready;

/* Up to 6 steps, each from a level (or -1 to stay) for a time (0: for good)
 * with a change each time. This is what the envelopes of the original do. */
typedef struct
{
   int16_t release;
   struct { int16_t level; uint8_t time; int16_t change; } steps[7];
} envelope_t;

static const envelope_t envelopes[BUILT_IN_ENVELOPES] =
{
   { -0x7FFF, { { 0x7FFF, 0, 0 } } },
   { -0x600, { { 0x7C00, 12, -0x200 }, { -1, 0, 0 } } },
   { -0x300, { { 0x7C00, 12, -0x200 }, { -1, 0, 0 } } },
   { -0x100, { { 0x7C00, 12, -0x200 }, { -1, 0, 0 } } },
   { -0x600, { { 0x7C00, 0, -0x80 } } },
   { -0x600, { { 0x7C00, 0, -0x100 } } },
   { -0x600, { { 0x7C00, 0, -0x200 } } },
   { -0x500, { { 0x2C00, 2, 0x2800 }, { -1, 0, -0x80 } } },
   { -0x500, { { 0x3400, 3, 0x1800 }, { -1, 0, -0x80 } } },
   { -0x500, { { 0x1C00, 1, 0x6000 }, { -1, 2, -0x200 }, { -1, 8, -0x400 },
         { -1, 48, 0x80 }, { -1, 0, 0 } } },
   { -0x300, { { 0x0400, 3, 0x2800 }, { -1, 4, -0x200 }, { -1, 0, 0 } } },
   { -0x300, { { 0x0000, 1, 0 }, { 0x7C00, 0, -0x40 } } },
   { -0x600, { { 0x0000, 1, 0 }, { 0x6800, 0, 0x60 } } },
   { -0x600, { { 0x7C00, 4, -0x800 }, { -1, 0, -0xC0 } } },
   { -0x600, { { 0x7C00, 8, -0x800 }, { -1, 0, -0xC0 } } },
   { -0x100, { { 0x7C00, 5, -0x400 }, { 0x7000, 5, -0x400 },
         { 0x6400, 5, -0x400 }, { 0x5800, 5, -0x400 }, { 0x4C00, 5, -0x400 },
         { 0x4000, 5, -0x400 }, { -1, 0, -0x100 } } }
};

/* The data of games is in one of two banks, or in memory. */
static uint8_t rd(uint32_t address)
{
   address &= 0xFFFF;
   if ((address & 0xC000) == 0x8000)
      return SysCard_ReadBank((unsigned)driver.banks[(address >> 13) & 1],
            address);
   return SysCard_Read(address);
}

static int32_t rd16(uint32_t address)
{
   return rd(address) | (rd(address + 1) << 8);
}

static int32_t rds16(uint32_t address)
{
   return (int16_t)rd16(address);
}

static void out(uint32_t reg, uint32_t value)
{
   SysCard_Out(0x0800 | reg, (uint8_t)value);
}

static void select_channel(unsigned channel)
{
   out(0, channel);
}

static int32_t clamp(int32_t value, int32_t least, int32_t most)
{
   return (value < least) ? least : (value > most) ? most : value;
}

/* Rounded down, also below 0 */
static int32_t shift_right(int32_t value, int32_t bits)
{
   return (value >= 0) ? (value >> bits)
      : -((-value + (1 << bits) - 1) >> bits);
}

static void make_waves(void)
{
   unsigned i, k, n;

   /* The first is a square, which is what all channels begin with. */
   for (i = 0; i < 32; i++)
      waves[0][i]  = (i < 16) ? 0x1F : 0x01;

   for (n = 1; n < BUILT_IN_WAVES; n++)
   {
      double sum[32];
      double most  = 0.0;

      for (i = 0; i < 32; i++)
      {
         sum[i]    = 0.0;
         for (k = 0; k < 16; k++)
         {
            const unsigned strength = (partials[n][k >> 1]
                  >> ((k & 1) ? 0 : 4)) & 0xF;

            sum[i] += strength
               * sin((k + 1) * (i + 0.5) * (3.14159265358979323846 / 16.0));
         }
         if (fabs(sum[i]) > most)
            most   = fabs(sum[i]);
      }

      for (i = 0; i < 32; i++)
         waves[n][i] = (uint8_t)(16.0
               + ((most > 0.0) ? sum[i] / most * 15.0 : 0.0));
   }

   waves_ready     = 1;
}

/* The channel has to be selected. */
static void load_wave(int32_t number)
{
   unsigned i;
   const uint32_t from = driver.waves + (number - BUILT_IN_WAVES) * 32;

   out(4, 0x40);
   out(4, 0x00);
   for (i = 0; i < 32; i++)
      out(6, (number < BUILT_IN_WAVES) ? waves[number][i] : rd(from + i));
}

/* For a function. It stays selected. */
static void mute_channel(unsigned channel)
{
   driver.channel = channel;
   select_channel(channel);
   out(4, 0);
}

static void silence(void)
{
   int i;

   for (i = CHANNELS - 1; i >= 0; i--)
      mute_channel(i);
}

/* With what a state can have, which is not 0 for all of it */
static void clear_tracks(void)
{
   unsigned i;

   memset(tracks, 0, sizeof(tracks));
   for (i = 0; i < TRACKS; i++)
      tracks[i].octave = tracks[i].ratio = 1;
}

static void stop_all(void)
{
   clear_tracks();
   driver.fade       = 0;
   driver.fade_speed = 0;
   driver.muted      = 0;
   driver.paused[0]  = 0;
   driver.paused[1]  = 0;
   driver.sound      = -1;
}

/* The tempo is that of the timer, which gets it with the next tick. This is
 * what the original sets it to. */
static void set_tempo(int32_t tempo)
{
   if (tempo < 35)
      tempo = 35;
   driver.reload = (43696 + tempo * 5) / (tempo * 10);
}

/* The music has less of the calls in some modes. */
static int32_t main_calls(void)
{
   static const uint8_t calls[6] = { 1, 1, 1, 2, 4, 5 };

   return calls[driver.mode] * (driver.delay + 1);
}

/* Envelopes. A step ends with a tick that changes nothing, as it takes one to
 * get the next. */

static void start_envelope(track_t *t)
{
   t->level    = 0;
   t->env_pos  = 0;
   t->env_time = 0;
   t->env_step = 0;
   t->released = 0;
   t->release  = 0;
}

static void next_step(track_t *t)
{
   if (t->envelope < BUILT_IN_ENVELOPES)
   {
      const envelope_t *e = &envelopes[t->envelope];
      const int at        = t->env_pos++;

      t->release          = (t->mode == MODE_PERCUSSION) ? 0 : e->release;
      if (e->steps[at].level >= 0)
         t->level         = e->steps[at].level;
      t->env_step         = e->steps[at].change;
      t->env_time         = e->steps[at].time ? e->steps[at].time : -1;
   }
   else
   {
      unsigned i;
      uint32_t at         = rd16(driver.envelopes
            + (t->envelope - BUILT_IN_ENVELOPES) * 2) + t->env_pos;

      for (i = 0; i < 64; i++)
      {
         const uint8_t code = rd(at);

         if (code == 0xFB)
         {
            t->release    = (t->mode == MODE_PERCUSSION) ? 0 : rds16(at + 1);
            at           += 3;
            t->env_pos   += 3;
         }
         else if (code == 0xFC)
         {
            t->level      = clamp(rds16(at + 1), 0, 0x7FFF);
            at           += 3;
            t->env_pos   += 3;
         }
         else if (code > 0xFC)
         {
            t->env_step   = 0;
            t->env_time   = -1;
            return;
         }
         else
         {
            t->env_step   = rds16(at + 1);
            t->env_time   = code ? code : -1;
            t->env_pos   += 3;
            return;
         }
      }
      t->env_time         = -1;
   }
}

static void run_envelope(track_t *t)
{
   if (t->released)
   {
      t->level = clamp(t->level + t->release, 0, 0x7FFF);
      return;
   }
   if (!t->env_time)
   {
      next_step(t);
      return;
   }
   t->level    = clamp(t->level + t->env_step, 0, 0x7FFF);
   if (t->env_time > 0)
      t->env_time--;
}

/* For what changes by 128ths of a step. Returns how many steps that is now. */
static int32_t slide(int32_t *part, int32_t step)
{
   int32_t steps = 0;

   *part        += step;
   while (*part >= 128)
   {
      *part     -= 128;
      steps++;
   }
   while (*part <= -128)
   {
      *part     += 128;
      steps--;
   }
   return steps;
}

/* The period of a note, with C of the lowest octave as 0 */
static int32_t note_period(int32_t note)
{
   /* In a console, this is a table, with these off by one. */
   static const uint8_t odd[12] =
   {
      0, 3, 5, 8, 12, 13, 16, 17, 19, 37, 47, 66
   };
   unsigned i;
   int32_t period;

   note   = clamp(note, 0, 95);
   period = (int32_t)(111860.78 / (440.0 * pow(2.0, (note - 45) / 12.0)) + 0.5);
   for (i = 0; i < sizeof(odd); i++)
      if (odd[i] == note)
         period += (note == 8 || note == 37 || note == 66) ? -1 : 1;
   return period;
}

/* What is added to a period counts for the octave that was told, and is more
 * for those below it and less for those above. */
static int32_t corrected(const track_t *t, int32_t value)
{
   return (t->correction >= 0) ? value * (1 << t->correction)
      : shift_right(value, -t->correction);
}

static void press_key(track_t *t, unsigned channel, unsigned interval)
{
   const int32_t length  = t->length;

   t->key                = (interval > 0);
   if (!t->tie)
   {
      t->ticks           = 0;
      t->swept           = 0;
      t->fm_pos          = 0;
      t->pe_pos          = 0;
      t->pe_value        = 0;
      t->beat            = -1;
      start_envelope(t);
   }

   /* With less than 8 ticks, it is held all along. */
   t->gate               = length - (length >> 3) * (8 - t->ratio)
      + (t->tie ? 0 : 1);
   t->tie                = 0;

   if (!t->key)
      return;

   if (t->mode == MODE_PERCUSSION)
   {
      t->beat            = rd16(driver.percussion + (interval - 1) * 2);
      t->is_noise        = 0;
      t->note            = 0;
   }
   else if (t->mode == MODE_NOISE)
   {
      t->is_noise        = (channel >= 4);
      t->note            = interval - 1;
   }
   else
   {
      t->is_noise        = 0;
      t->note            = note_period((t->octave - 1) * 12 + (int32_t)interval
            - 1 + t->transpose);
      t->correction      = t->correct_by ? clamp(t->correct_by - t->octave, -7,
            7) : 0;
   }
}

static void push(track_t *t, int32_t value)
{
   if (t->depth < STACK_SIZE)
      t->stack[t->depth++] = value;
}

static int32_t pop(track_t *t)
{
   return t->depth ? t->stack[--t->depth] : 0;
}

static void set_volume(track_t *t, int32_t volume)
{
   t->volume      = clamp(volume, 0, 31);
}

/* Up to the next note. Returns 0 at the end of the track. */
static int read_track(track_t *t, unsigned number)
{
   unsigned i;
   const int is_main      = (number < CHANNELS);

   /* A loop without a note would never end. */
   for (i = 0; i < 1000; i++)
   {
      const uint8_t code  = rd(t->pc++);
      const int32_t arg   = rd(t->pc);

      if (code < 0xD0)
      {
         if (t->time_base)
            t->length     = ((code & 0xF) + 1) * t->time_base;
         else
         {
            t->length     = arg ? arg : 256;
            t->pc++;
         }

         /* What comes behind it tells if the key stays pressed. */
         if (rd(t->pc) == 0xDA)
         {
            t->pc++;
            press_key(t, number % CHANNELS, code >> 4);
            t->gate       = t->length + 1;
            t->tie        = 1;
         }
         else
            press_key(t, number % CHANNELS, code >> 4);
         return 1;
      }

      switch (code)
      {
         case 0xD0:
            t->time_base   = arg;
            break;
         case 0xD1: case 0xD2: case 0xD3: case 0xD4:
         case 0xD5: case 0xD6: case 0xD7:
            t->octave      = code - 0xD0;
            continue;
         case 0xD8:
            t->octave      = clamp(t->octave + 1, 1, 8);
            continue;
         case 0xD9:
            t->octave      = clamp(t->octave - 1, 1, 8);
            continue;
         case 0xDA:
            continue;
         case 0xDB:
            /* An effect has none of its own, and nothing behind it. */
            if (!is_main)
               continue;
            set_tempo(arg);
            break;
         case 0xDC:
            set_volume(t, arg);
            t->volume_step = 0;
            t->volume_part = 0;
            break;
         case 0xDD:
            t->pan_left    = arg >> 4;
            t->pan_right   = arg & 0xF;
            t->left_step   = 0;
            t->right_step  = 0;
            break;
         case 0xDE:
            t->ratio       = clamp(arg, 1, 8);
            break;
         case 0xDF:
            set_volume(t, t->volume + (int8_t)arg);
            break;
         case 0xE1:
            if (!t->segno)
               return 0;
            t->pc          = t->segno;
            continue;
         case 0xE2:
            t->segno       = t->pc;
            continue;
         case 0xE3:
            push(t, t->pc + 1);
            push(t, arg ? arg : 2);
            break;
         case 0xE4:
            {
               const int32_t count = pop(t) - 1;
               const int32_t to    = pop(t);

               if (count > 0)
               {
                  push(t, to);
                  push(t, count);
                  t->pc    = to;
               }
            }
            continue;
         case 0xE5:
            t->wave        = arg & 0x7F;
            t->new_wave    = 1;
            break;
         case 0xE6:
            t->envelope    = arg & 0x7F;
            break;
         case 0xE7:
            t->fm          = arg;
            break;
         case 0xE8:
            t->fm_delay    = arg;
            break;
         case 0xE9:
            t->correct_by  = arg & 0x7;
            break;
         case 0xEA:
            t->pe          = arg;
            break;
         case 0xEB:
            t->pe_delay    = arg;
            break;
         case 0xEC:
            t->detune      = (int8_t)arg;
            break;
         case 0xED:
            t->sweep       = (int8_t)arg;
            break;
         case 0xEE:
            t->sweep_time  = arg;
            break;
         case 0xEF:
            t->pc          = rd16(t->pc);
            continue;
         case 0xF0:
            push(t, t->pc + 2);
            t->pc          = rd16(t->pc);
            continue;
         case 0xF1:
            if (!t->depth)
               return 0;
            t->pc          = pop(t);
            continue;
         case 0xF2:
            t->transpose   = (int8_t)arg;
            break;
         case 0xF3:
            t->transpose  += (int8_t)arg;
            break;
         case 0xF4:
            {
               unsigned j;
               track_t *all = tracks + (is_main ? 0 : CHANNELS);

               for (j = 0; j < CHANNELS; j++)
                  all[j].transpose = (int8_t)arg;
            }
            break;
         case 0xF5:
            t->volume_step = (int8_t)arg;
            t->volume_part = 0;
            break;
         case 0xF6:
            t->right_step  = (int8_t)arg;
            t->right_part  = 0;
            break;
         case 0xF7:
            t->left_step   = (int8_t)arg;
            t->left_part   = 0;
            break;
         case 0xF8:
            t->mode        = arg & 0x3;
            break;
         case 0xFE:
            /* This tick counts as well. */
            driver.fade_speed = arg & 0x7F;
            driver.fade_part  = driver.fade_speed;
            break;
         case 0xFF:
            return 0;
         default:
            continue;
      }
      t->pc++;
   }

   return 0;
}

/* One sound of a percussion for each tick */
static void run_percussion(track_t *t, unsigned channel)
{
   unsigned i;

   if (t->beat < 0)
      return;

   for (i = 0; i < 32; i++)
   {
      const uint8_t code = rd(t->beat++);

      if (code < 0xB0)
      {
         /* The channels without noise go on as they were. */
         if (channel >= 4)
         {
            t->is_noise  = 1;
            t->note      = code & 0x1F;
         }
         return;
      }
      if (code == 0xFF)
         break;

      switch (code & 0xF0)
      {
         case 0xB0:
            t->is_noise  = 0;
            t->note      = ((code & 0xF) << 8) | rd(t->beat++);
            return;
         case 0xC0:
            t->envelope  = rd(t->beat++) & 0x7F;
            start_envelope(t);
            break;
         case 0xD0:
            t->pan_left  = rd(t->beat) >> 4;
            t->pan_right = rd(t->beat++) & 0xF;
            break;
         case 0xE0:
            t->wave      = rd(t->beat++) & 0x7F;
            t->new_wave  = 1;
            break;
         default:
            t->beat      = -1;
            t->key       = 0;
            return;
      }
   }

   t->beat = -1;
   t->key  = 0;
}

/* The next of a table that ends with $80, or what "at" is at */
static int32_t modulation(uint32_t table, int32_t number, int32_t *at,
      int repeats, int32_t last)
{
   const uint32_t from = rd16(table + number * 2);
   uint8_t value       = rd(from + *at);

   if (value == 0x80)
   {
      if (!repeats)
         return last;
      *at              = 0;
      if ((value = rd(from)) == 0x80)
         return 0;
   }
   ++*at;
   return (int8_t)value;
}

static int32_t find_period(track_t *t)
{
   int32_t period = t->note;

   if (t->mode != MODE_TONE)
      return period;

   if (t->sweep && (!t->sweep_time || t->ticks < t->sweep_time))
      t->swept   += corrected(t, t->sweep);
   period        += t->swept + corrected(t, t->detune);

   if (t->fm_delay && t->ticks >= t->fm_delay)
      period     += corrected(t, modulation(driver.fms, t->fm, &t->fm_pos, 1,
               0));

   if (t->pe_delay && t->ticks >= t->pe_delay)
   {
      t->pe_value = modulation(driver.pes, t->pe, &t->pe_pos, 0, t->pe_value);
      period     += corrected(t, t->pe_value);
   }

   return period;
}

/* "heard" is 0 for music on a channel that has an effect. */
static void run_track(unsigned number, int heard)
{
   int32_t level, period;
   track_t *t             = &tracks[number];
   const unsigned channel = number % CHANNELS;
   const int is_main      = (number < CHANNELS);

   if (heard || !((driver.muted >> channel) & 1))
      select_channel(channel);

   if (--t->length <= 0 && !read_track(t, number))
   {
      t->active           = 0;
      if (heard)
         out(4, 0);

      /* The music comes back with its own wave. */
      if (!is_main)
         tracks[channel].new_wave = 1;
      return;
   }

   t->ticks++;
   if (t->gate-- <= 0)
      t->released         = 1;
   if (t->mode == MODE_PERCUSSION)
      run_percussion(t, channel);
   run_envelope(t);
   period                 = find_period(t);
   set_volume(t, t->volume + slide(&t->volume_part, t->volume_step));
   t->pan_left            = clamp(t->pan_left
         + slide(&t->left_part, t->left_step), 0, 15);
   t->pan_right           = clamp(t->pan_right
         + slide(&t->right_part, t->right_step), 0, 15);

   if (!heard)
      return;

   if (t->new_wave)
   {
      t->new_wave         = 0;
      load_wave(t->wave);
   }

   level                  = (t->level >> 10) + t->volume - 31;
   if (is_main)
      level              -= driver.fade;
   if (!t->key || level < 0)
      level               = 0;

   if (t->is_noise)
      out(7, 0x80 | t->note);
   else
   {
      out(7, 0x00);
      out(2, period);
      out(3, (uint32_t)period >> 8);
   }
   out(5, (t->pan_left << 4) | t->pan_right);
   out(4, level ? 0x80 | level : 0x00);
}

static void start_sound(int32_t number)
{
   unsigned i, group;
   uint32_t at           = rd16(driver.index + (number & 0x7F) * 2);
   const uint8_t control = rd(at++);

   group                 = (control & 0x80) ? 1 : 0;
   if (driver.mode < 2 && group != (unsigned)driver.mode)
      return;

   if (!group)
   {
      driver.fade        = 0;
      driver.fade_speed  = 0;
   }

   for (i = 0; i < CHANNELS; i++)
   {
      track_t *t;

      if (!((control >> i) & 1))
         continue;

      t                  = &tracks[group * CHANNELS + i];
      memset(t, 0, sizeof(*t));
      t->active          = 1;
      t->pc              = rd16(at);
      t->octave          = 4;
      t->ratio           = 8;
      t->volume          = 31;
      t->beat            = -1;
      at                += 2;
   }
}

/* There is nothing left to hear of the music. */
static void end_of_fade(void)
{
   int i;

   for (i = CHANNELS - 1; i >= 0; i--)
   {
      if (!tracks[i].active)
         continue;

      tracks[i].active = 0;
      if (!tracks[CHANNELS + i].active)
      {
         select_channel(i);
         out(4, 0);
      }
   }

   driver.fade       = 0;
   driver.fade_speed = 0;
}

static void update_timer(void)
{
   if (driver.reload >= 0 && !(SysCard_Read(MAIN_SYNC) & BY_VSYNC))
      SysCard_Out(0x0C00, (uint8_t)driver.reload);
   driver.reload = -1;
}

int SysCardPSG_Run(void)
{
   int i;
   int cycles = 100;

   if (!driver.running)
      return cycles;
   if (driver.stopped)
   {
      update_timer();
      return cycles;
   }

   if (driver.sound >= 0)
   {
      start_sound(driver.sound);
      driver.sound = -1;
   }

   for (i = CHANNELS - 1; i >= 0 && !driver.paused[1]; i--)
   {
      if (tracks[CHANNELS + i].active)
      {
         run_track(CHANNELS + i, 1);
         cycles += 700;
      }
   }

   if (driver.wait > 0)
      driver.wait--;
   else if (!driver.paused[0])
   {
      driver.wait  = main_calls() - 1;
      driver.fade += slide(&driver.fade_part, driver.fade_speed);
      if (driver.fade >= 30)
         end_of_fade();

      for (i = CHANNELS - 1; i >= 0; i--)
      {
         if (tracks[i].active)
         {
            run_track(i, !tracks[CHANNELS + i].active
                  && !((driver.muted >> i) & 1));
            cycles += 700;
         }
      }
   }

   select_channel(driver.channel);
   update_timer();
   return cycles;
}

/* Functions */

static uint8_t playing(unsigned group)
{
   unsigned i;
   uint8_t mask = 0;

   if (driver.mode < 2 && group != (unsigned)driver.mode)
      return 0x80;
   if (driver.stopped == BY_ASTOP)
      return 0xC0;

   for (i = 0; i < CHANNELS; i++)
      if (tracks[group * CHANNELS + i].active)
         mask  |= 1 << i;
   return mask;
}

static void stop(unsigned group, uint8_t which)
{
   unsigned i;

   for (i = 0; i < CHANNELS; i++)
   {
      track_t *t        = &tracks[group * CHANNELS + i];

      if (!(which & 0x80) && !((which >> i) & 1))
         continue;
      if (!t->active)
         continue;

      if (!(which & 0x80))
         t->active      = 0;

      /* The music is back with the next tick. */
      if (group)
         tracks[i].new_wave = 1;
      else if (!tracks[CHANNELS + i].active)
         mute_channel(i);
   }
   if (which & 0x80)
      driver.paused[group] = 1;
}

static void wr16(uint32_t address, uint32_t value)
{
   SysCard_Write(address, (uint8_t)value);
   SysCard_Write(address + 1, (uint8_t)(value >> 8));
}

static void init(uint8_t mode)
{
   static const uint8_t reloads[6]   = { 115, 115, 115, 57, 28, 22 };
   /* What a card has there then, so that it can go on from here */
   static const uint8_t others[6][2] =
   {
      { 0xE1, 0x80 }, { 0xE3, 0xD3 }, { 0xE6, 0x06 },
      { 0xE7, 0x08 }, { 0xE8, 0x20 }, { 0xEA, 0x60 }
   };
   int i;

   if (!waves_ready)
      make_waves();

   stop_all();
   driver.mode      = (mode < 6) ? mode : 2;
   driver.delay     = 0;
   driver.wait      = 0;
   driver.stopped   = 0;

   driver.reload    = reloads[driver.mode];

   SysCard_Write(CALLS, (uint8_t)(main_calls() - 1));
   SysCard_Write(STATUS, ALL_STOPPED);
   SysCard_Write(TIMER_MODE, (uint8_t)driver.mode);
   for (i = 0; i < (int)(sizeof(others) / sizeof(others[0])); i++)
      SysCard_Write(others[i][0] + 0x2200, others[i][1]);

   for (i = CHANNELS - 1; i >= 0; i--)
   {
      driver.channel = i;
      select_channel(i);
      load_wave(0);
   }

   out(1, 0xFF);        /* All of the volume, and no LFO */
   out(8, 0x01);
   out(9, 0x00);
}

uint8_t SysCardPSG_Call(uint8_t function, uint8_t al, uint8_t ah)
{
   const int32_t ax = al | (ah << 8);

   switch (function)
   {
      case 0: /* PSG_ON */
         driver.running    = 1;
         SysCard_Write(MAIN_SYNC, IDLE | (al & BY_VSYNC));
         if (!(al & BY_VSYNC))
            SysCard_Out(0x0C01, 1);
         break;

      case 1: /* PSG_OFF */
         driver.running    = 0;
         driver.stopped    = BY_OFF;
         stop_all();
         silence();
         break;

      case 2: /* PSG_INIT */
         init(al);
         break;

      case 3: /* PSG_BANK */
         driver.banks[0]   = al;
         driver.banks[1]   = ah;
         wr16(TRACK_BANKS, ax);
         break;

      case 4: /* PSG_TRACK */
         driver.index      = ax;
         wr16(INDEX_ADR, ax);
         break;

      case 5: /* PSG_WAVE */
         driver.waves      = ax;
         wr16(WAVE_ADR, ax);
         break;

      case 6: /* PSG_ENV */
         driver.envelopes  = ax;
         wr16(ENVELOPE_ADR, ax);
         break;

      case 7: /* PSG_FM */
         driver.fms        = ax;
         wr16(FM_ADR, ax);
         break;

      case 8: /* PSG_PE */
         driver.pes        = ax;
         wr16(PE_ADR, ax);
         break;

      case 9: /* PSG_PC */
         driver.percussion = ax;
         wr16(PERCUSSION_ADR, ax);
         break;

      case 10: /* PSG_TEMPO */
         set_tempo(al);
         break;

      case 11: /* PSG_PLAY */
         driver.sound      = al;
         driver.stopped    = 0;
         return 1;

      case 12: /* PSG_MSTAT */
         return playing(0);

      case 13: /* PSG_SSTAT */
         return playing(1);

      case 14: /* PSG_MSTOP */
         stop(0, al);
         break;

      case 15: /* PSG_SSTOP */
         stop(1, al);
         break;

      case 16: /* PSG_ASTOP */
         stop_all();
         driver.stopped    = BY_ASTOP;
         silence();
         break;

      case 17: /* PSG_MVOFF: one more time does not bring it back */
         {
            unsigned i;

            for (i = 0; i < CHANNELS; i++)
            {
               if (     !((al >> i) & 1) || !tracks[i].active
                     || tracks[CHANNELS + i].active)
                  continue;
               mute_channel(i);
            }
            driver.muted |= al & 0x3F;
         }
         break;

      case 18: /* PSG_CONT */
         if (al != 1)
         {
            driver.paused[0] = 0;
            driver.muted     = 0;
         }
         if (al)
            driver.paused[1] = 0;
         break;

      case 19: /* PSG_FDOUT */
         if (al & 0x7F)
         {
            driver.fade_speed = al & 0x7F;
            driver.fade_part  = 0;
         }
         break;

      case 20: /* PSG_DCNT */
         driver.delay      = al & 0x7;
         break;
   }

   return al;
}

void SysCardPSG_Power(void)
{
   memset(&driver, 0, sizeof(driver));
   clear_tracks();
   driver.mode  = 2;
   driver.sound  = -1;
   driver.reload = -1;

   if (!waves_ready)
      make_waves();
}

void SysCardPSG_ChangeCard(int to_ours)
{
   const int32_t index = rd16(INDEX_ADR);

   SysCardPSG_Power();

   /* The program does not use it. */
   if (!index)
      return;

   silence();
   SysCard_Write(STATUS, ALL_STOPPED);
   SysCard_Write(MAIN_SYNC, SysCard_Read(MAIN_SYNC) | IDLE);

   if (to_ours)
   {
      const uint8_t mode = SysCard_Read(TIMER_MODE);

      driver.running     = 1;
      driver.mode        = (mode < 6) ? mode : 2;
      driver.index       = index;
      driver.waves       = rd16(WAVE_ADR);
      driver.envelopes   = rd16(ENVELOPE_ADR);
      driver.fms         = rd16(FM_ADR);
      driver.pes         = rd16(PE_ADR);
      driver.percussion  = rd16(PERCUSSION_ADR);
      driver.banks[0]    = SysCard_Read(TRACK_BANKS);
      driver.banks[1]    = SysCard_Read(TRACK_BANKS + 1);
   }
}

int SysCardPSG_StateAction(StateMem *sm, int load, int data_only)
{
   static SFORMAT StateRegs[] =
   {
      SFARRAY32N(&driver, sizeof(driver) / 4, "driver"),
      SFARRAY32N(tracks, sizeof(tracks) / 4, "tracks"),
      SFEND
   };
   const int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, "SYSPSG",
         false);

   if (load)
   {
      unsigned i;

      driver.mode     = clamp(driver.mode, 0, 5);
      driver.delay   &= 0x7;
      driver.banks[0] &= 0xFF;
      driver.banks[1] &= 0xFF;
      driver.wait     = clamp(driver.wait, 0, 255);

      for (i = 0; i < TRACKS; i++)
      {
         track_t *t   = &tracks[i];

         t->depth     = clamp(t->depth, 0, STACK_SIZE);
         t->wave     &= 0x7F;
         t->envelope &= 0x7F;
         t->env_pos   = clamp(t->env_pos, 0,
               (t->envelope < BUILT_IN_ENVELOPES) ? 6 : 0xFFFF);
         t->correction = clamp(t->correction, -7, 7);
         t->octave    = clamp(t->octave, 1, 8);
         t->ratio     = clamp(t->ratio, 1, 8);
      }
   }

   return ret;
}
