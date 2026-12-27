/* Mednafen - Multi-system Emulator
 *
 *  Original skeleton write handler and PSG structure definition:
 *   Copyright (C) 2001 Charles MacDonald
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

#include <math.h>
#include <string.h>

#include "../../mednafen.h"
#include "pce_psg.h"

#define CHANNELS 6

/* At most this many clocks per sample, and the average of the waveform is put
 * out instead. */
#define FREQ_ACCUM 0x7

/* What a channel puts out */
enum
{
   OUT_OFF = 0,
   OUT_NOISE,
   OUT_NORM,            /* The latched sample */
   OUT_ACCUM            /* The average of the waveform */
};

/* By the reduction of the volume */
typedef struct
{
   int32_t level[32];
   int32_t wave[32][32];        /* For each sample */
} volume_t;

typedef struct
{
   const volume_t *volume;

   int32_t counter;
   uint32_t freq_cache;
   int32_t noisecount;
   uint32_t noise_freq_cache;   /* These two are only for channels 4 and 5 */
   uint32_t lfsr;
   int32_t lastts;

   int32_t vl[2];               /* Reduction of the volume, left and right */
   int32_t prev[2];             /* What was put out last */
   int32_t samp_accum;          /* The sum of the waveform */

   uint16_t frequency;
   uint8_t control;             /* Enable, DDA, volume */
   uint8_t noisectrl;
   uint8_t balance;
   uint8_t dda;                 /* The latched sample */
   uint8_t waveform_index;
   uint8_t output;
   uint8_t waveform[32];
} channel_t;

static struct
{
   channel_t channel[CHANNELS];

   int32_t lastts;

   /* A change of the volume takes effect one channel and side after another. */
   int32_t vol_update_counter;
   int32_t vol_update_which;
   int32_t vol_update_vllatch;
   bool vol_pending;

   uint8_t select;
   uint8_t globalbalance;
   uint8_t lfofreq;
   uint8_t lfoctrl;

   int revision;
   int32_t accum_bias;          /* What counts as 0 in samp_accum */
   mixer_t *mixer;


   volume_t common;             /* For all channels at 100% */
   volume_t own[CHANNELS];
} psg;

static void make_volume(volume_t *out, double volume)
{
   int vl, samp;

   for (vl = 0; vl < 32; vl++)
   {
      double scale = 1.0 * volume * 8 / 6;

      if (vl)
         scale /= pow(2, (double)1 / 4 * vl);   /* About 1.5 dB for each */

      if (vl == 0x1F)
         scale = 0;

      out->level[vl] = (int32_t)(scale * 65536 + 0.5);

      for (samp = 0; samp < 32; samp++)
      {
         const int eff_samp = samp * 2
            - ((psg.revision == PSG_HUC6280) ? 0 : 0x1F);

         out->wave[vl][samp] = (int32_t)floor(scale * eff_samp * 128
               + 0.5);
      }
   }
}

void PSG_SetVolume(double volume, const int *channels)
{
   unsigned i;

   make_volume(&psg.common, volume);

   for (i = 0; i < CHANNELS; i++)
   {
      channel_t *ch = &psg.channel[i];

      ch->volume    = &psg.common;
      if (channels && channels[i] != 100)
      {
         make_volume(&psg.own[i], volume * channels[i] / 100);
         ch->volume = &psg.own[i];
      }
   }
}

static INLINE void put(int32_t timestamp, channel_t *ch, int32_t l, int32_t r)
{
   const int32_t dl = l - ch->prev[0];
   const int32_t dr = r - ch->prev[1];

   if (dl | dr)
   {
      mixer_change_psg(psg.mixer, (uint32_t)timestamp >> 1, dl, dr);
      ch->prev[0]   = l;
      ch->prev[1]   = r;
   }
}

static void put_sample(int32_t timestamp, channel_t *ch, unsigned sample)
{
   put(timestamp, ch, ch->volume->wave[ch->vl[0]][sample],
         ch->volume->wave[ch->vl[1]][sample]);
}

static void put_output(int32_t timestamp, channel_t *ch)
{
   switch (ch->output)
   {
      case OUT_NORM:
         put_sample(timestamp, ch, ch->dda);
         break;

      case OUT_NOISE:
         put_sample(timestamp, ch, (ch->lfsr & 1) ? 0x1F : 0);
         break;

      case OUT_ACCUM:
         {
            const int32_t accum = ch->samp_accum - psg.accum_bias;
            put(timestamp, ch,
                  (ch->volume->level[ch->vl[0]] * accum + (1 << 12)) >> 13,
                  (ch->volume->level[ch->vl[1]] * accum + (1 << 12)) >> 13);
         }
         break;

      default:
         put(timestamp, ch, 0, 0);
         break;
   }
}

/* What follows from the registers */
static void recalc(unsigned chnum)
{
   channel_t *ch = &psg.channel[chnum];

   if (chnum == 0 && (psg.lfoctrl & 0x03))
   {
      const unsigned shift = ((psg.lfoctrl & 0x3) - 1) << 1;
      const uint32_t freq  = (ch->frequency
            + ((uint32_t)(psg.channel[1].dda - 0x10) << shift)) & 0xFFF;

      ch->freq_cache = (freq ? freq : 4096) << 1;
   }
   else
   {
      ch->freq_cache = (uint32_t)(ch->frequency ? ch->frequency : 4096) << 1;

      if (chnum == 1 && (psg.lfoctrl & 0x03))
         ch->freq_cache *= psg.lfofreq ? psg.lfofreq : 256;
   }
}

/* Goes by freq_cache as well */
static void recalc_output(unsigned chnum)
{
   channel_t *ch = &psg.channel[chnum];

   if (!(ch->control & ((psg.revision == PSG_HUC6280) ? 0x80 : 0xC0)))
      ch->output = OUT_OFF;
   else if (ch->noisectrl & ch->control & 0x80)
      ch->output = OUT_NOISE;
   else if ((ch->control & 0xC0) == 0x80 && ch->freq_cache <= FREQ_ACCUM
         && (chnum != 1 || !(psg.lfoctrl & 0x80)))
      ch->output = OUT_ACCUM;
   else
      ch->output = OUT_NORM;
}

static void recalc_noise(channel_t *ch)
{
   const uint32_t freq  = 0x1F - (ch->noisectrl & 0x1F);

   ch->noise_freq_cache = freq ? (freq << 7) : 0x40;
}

static int32_t volume_reduction(const channel_t *ch, unsigned right)
{
   static const uint8_t scale_tab[16] =
   {
      0x00, 0x03, 0x05, 0x07, 0x09, 0x0B, 0x0D, 0x0F,
      0x10, 0x13, 0x15, 0x17, 0x19, 0x1B, 0x1D, 0x1F
   };

   const unsigned shift = right ? 0 : 4;
   const int32_t ret    = 0x1F * 3
      - scale_tab[(psg.globalbalance >> shift) & 0xF]
      - scale_tab[(ch->balance >> shift) & 0xF]
      - (ch->control & 0x1F);

   return (ret > 0x1F) ? 0x1F : ret;
}

static void set_wave_index(channel_t *ch, unsigned index)
{
   ch->waveform_index = index & 0x1F;
   ch->dda            = ch->waveform[ch->waveform_index];
}

static INLINE void clock_noise(channel_t *ch)
{
   const uint32_t lfsr = ch->lfsr;
   const uint32_t bit  = (lfsr ^ (lfsr >> 1) ^ (lfsr >> 11) ^ (lfsr >> 12)
         ^ (lfsr >> 17)) & 1;

   ch->lfsr            = (lfsr >> 1) | (bit << 17);
   ch->noisecount     += ch->noise_freq_cache;
}

/* All but the waveform of a channel. Returns the clocks for that, or 0. */
static int32_t run_channel_begin(unsigned chnum, int32_t timestamp)
{
   channel_t *ch          = &psg.channel[chnum];
   const int32_t from     = ch->lastts;
   const int32_t run_time = timestamp - from;

   ch->lastts             = timestamp;

   if (!run_time)
      return 0;

   put_output(from, ch);

   if (chnum >= 4)
   {
      ch->noisecount -= run_time;

      if (ch->output == OUT_NOISE)
         while (ch->noisecount <= 0)
         {
            const int32_t at = timestamp + ch->noisecount;
            clock_noise(ch);
            put_sample(at, ch, (ch->lfsr & 1) ? 0x1F : 0);
         }
      else
         while (ch->noisecount <= 0)
            clock_noise(ch);
   }

   /* The waveform stands still if the channel is off, in DDA mode, and probably
    * for the modulator with bit 7 of the LFO's control. It does not with noise,
    * which only is heard in its place. */
   if ((ch->control & 0xC0) != 0x80 || (chnum == 1 && (psg.lfoctrl & 0x80)))
      return 0;

   return run_time;
}

static void run_channel(unsigned chnum, int32_t timestamp)
{
   const int32_t *left, *right;
   unsigned index;
   int32_t counter;
   channel_t *ch  = &psg.channel[chnum];
   int32_t clocks = run_channel_begin(chnum, timestamp);

   if (!clocks)
      return;

   ch->counter -= clocks;
   if (ch->counter > 0)
      return;

   /* Where nothing of the waveform is heard, it only goes forward. */
   if (     ch->output != OUT_NORM || ch->freq_cache <= FREQ_ACCUM
         || (ch->vl[0] & ch->vl[1]) == 0x1F)
   {
      const int32_t steps = -ch->counter / (int32_t)ch->freq_cache + 1;

      ch->counter += steps * (int32_t)ch->freq_cache;
      set_wave_index(ch, ch->waveform_index + steps);
      return;
   }

   left    = ch->volume->wave[ch->vl[0]];
   right   = ch->volume->wave[ch->vl[1]];
   index   = ch->waveform_index;
   counter = ch->counter;

   do
   {
      unsigned sample;

      index    = (index + 1) & 0x1F;
      sample   = ch->waveform[index];
      put(timestamp + counter, ch, left[sample], right[sample]);
      counter += ch->freq_cache;
   } while (counter <= 0);

   ch->counter = counter;
   set_wave_index(ch, index);
}

/* Channel 0, with its frequency modulated by the waveform of channel 1 */
static void run_modulated(int32_t timestamp)
{
   channel_t *ch = &psg.channel[0];
   int32_t clocks = run_channel_begin(0, timestamp);

   if (!clocks)
      return;

   ch->counter -= clocks;

   while (ch->counter <= 0)
   {
      set_wave_index(ch, ch->waveform_index + 1);
      put_output(timestamp + ch->counter, ch);

      run_channel(1, timestamp + ch->counter);
      recalc(0);
      recalc_output(0);

      /* Not particularly accurate, but faster */
      ch->counter += (ch->freq_cache <= FREQ_ACCUM) ? FREQ_ACCUM : ch->freq_cache;
   }
}

/* The LFO makes the first two one. */
static INLINE bool lfo_couples(void)
{
   return (psg.lfoctrl & 0x03) != 0;
}

static void update_volume(void)
{
   const int phase      = psg.vol_update_which & 1;
   const unsigned right = ((psg.vol_update_which >> 1) & 1) ^ 1;
   const unsigned chnum = psg.vol_update_which >> 2;

   if (chnum < CHANNELS)
   {
      if (!phase)
         psg.vol_update_vllatch       = volume_reduction(&psg.channel[chnum], right);
      else
      {
         if (chnum >= 2 || !lfo_couples())
            run_channel(chnum, psg.lastts);
         psg.channel[chnum].vl[right] = psg.vol_update_vllatch;
      }
   }

   psg.vol_update_which = (psg.vol_update_which + 1) & 0x1F;

   if (psg.vol_update_which)
      psg.vol_update_counter = phase ? 1 : 255;
   else if (psg.vol_pending)
   {
      psg.vol_update_counter = 1;
      psg.vol_pending        = false;
   }
}

/* Nothing but the sum of the channels is ever heard, so each of them can be
 * behind until something changes for it: a register or, in here, its volume.
 * Only the two that the LFO has to do with go on together. */
static void run_volume(int32_t timestamp)
{
   bool lfo_on = lfo_couples();

   if (psg.vol_pending && !psg.vol_update_counter && !psg.vol_update_which)
   {
      psg.vol_update_counter = 1;
      psg.vol_pending        = false;
   }

   if (lfo_on && (!(psg.channel[1].control & 0x80) || (psg.lfoctrl & 0x80)))
   {
      lfo_on = false;
      recalc(0);
      recalc_output(0);
   }

   while (psg.lastts < timestamp)
   {
      int32_t clocks = timestamp - psg.lastts;

      if (psg.vol_update_counter > 0 && clocks > psg.vol_update_counter)
         clocks = psg.vol_update_counter;

      psg.lastts += clocks;

      if (lfo_couples())
      {
         if (lfo_on)
            run_modulated(psg.lastts);
         else
            run_channel(0, psg.lastts);
         run_channel(1, psg.lastts);
      }

      if (psg.vol_update_counter > 0)
      {
         psg.vol_update_counter -= clocks;
         if (!psg.vol_update_counter)
            update_volume();
      }
   }
}

void PSG_Update(int32_t timestamp)
{
   unsigned i;

   run_volume(timestamp);
   for (i = 0; i < CHANNELS; i++)
      run_channel(i, timestamp);
}

void PSG_Write(int32_t timestamp, uint8_t A, uint8_t V)
{
   channel_t *ch;

   A &= 0x0F;

   if (A == 0x00)
   {
      psg.select = V & 0x07;
      return;
   }

   run_volume(timestamp);

   /* Those of all channels */
   switch (A)
   {
      case 0x01:
         psg.globalbalance = V;
         psg.vol_pending   = true;
         return;

      case 0x08:
         psg.lfofreq       = V;
         return;

      case 0x09:
         run_channel(0, timestamp);
         run_channel(1, timestamp);
         if (V & 0x80)
         {
            set_wave_index(&psg.channel[1], 0);
            psg.channel[1].counter = psg.channel[1].freq_cache;
         }
         psg.lfoctrl = V;
         recalc(0);
         recalc_output(0);
         recalc(1);
         recalc_output(1);
         return;
   }

   if (psg.select >= CHANNELS)
      return;

   ch = &psg.channel[psg.select];
   run_channel(psg.select, timestamp);

   switch (A)
   {
      case 0x02:
         ch->frequency = (ch->frequency & 0x0F00) | V;
         recalc(psg.select);
         recalc_output(psg.select);
         break;

      case 0x03:
         ch->frequency = (ch->frequency & 0x00FF) | ((V & 0x0F) << 8);
         recalc(psg.select);
         recalc_output(psg.select);
         break;

      case 0x04:
         if ((ch->control & 0x40) && !(V & 0x40))
         {
            set_wave_index(ch, 0);
            ch->counter = ch->freq_cache;
         }

         if (!(ch->control & 0x80) && (V & 0xC0) == 0x80)
            set_wave_index(ch, ch->waveform_index + 1);

         ch->control     = V;
         recalc(psg.select);
         recalc_output(psg.select);
         psg.vol_pending = true;
         break;

      case 0x05:
         ch->balance     = V;
         psg.vol_pending = true;
         break;

      case 0x06:
         V &= 0x1F;

         if (!(ch->control & 0x40))
         {
            ch->samp_accum += V - ch->waveform[ch->waveform_index];
            ch->waveform[ch->waveform_index] = V;
         }

         if (!(ch->control & 0xC0))
            ch->waveform_index = (ch->waveform_index + 1) & 0x1F;

         /* In a SuperGrafx, that is so with or without DDA mode. */
         if (ch->control & 0x80)
            ch->dda = V;
         break;

      case 0x07:
         if (psg.select >= 4)
         {
            ch->noisectrl = V;
            recalc_noise(ch);
            recalc_output(psg.select);
         }
         break;
   }
}

void PSG_ResetTS(int32_t ts_base)
{
   unsigned i;

   psg.lastts = ts_base;
   for (i = 0; i < CHANNELS; i++)
      psg.channel[i].lastts = ts_base;
}

void PSG_Power(int32_t timestamp)
{
   unsigned i;

   PSG_Update(timestamp);

   psg.select             = 0;
   psg.globalbalance      = 0;
   psg.lfofreq            = 0;
   psg.lfoctrl            = 0;
   psg.vol_pending        = false;
   psg.vol_update_counter = 0;
   psg.vol_update_which   = 0;
   psg.vol_update_vllatch = 0;

   for (i = 0; i < CHANNELS; i++)
   {
      channel_t *ch       = &psg.channel[i];
      /* Neither the time nor the level changes. */
      const int32_t ts    = ch->lastts;
      const int32_t l     = ch->prev[0];
      const int32_t r     = ch->prev[1];
      const volume_t *vol = ch->volume;

      /* These values are mostly guesses. */
      memset(ch, 0, sizeof(*ch));
      ch->volume          = vol;
      ch->lastts          = ts;
      ch->prev[0]         = l;
      ch->prev[1]         = r;
      ch->vl[0]           = 0x1F;
      ch->vl[1]           = 0x1F;
      ch->noisecount      = 1;
      ch->lfsr            = 1;

      recalc(i);
      recalc_output(i);
      recalc_noise(ch);
      ch->counter         = ch->freq_cache;
   }
}

void PSG_Init(mixer_t *mixer, int revision)
{
   memset(&psg, 0, sizeof(psg));

   psg.mixer      = mixer;
   psg.revision   = revision;
   /* Half of 32 samples with 5 bits each */
   psg.accum_bias = (revision == PSG_HUC6280) ? 0 : 496;

   PSG_SetVolume(1.0, NULL);
   PSG_Power(0);
}

int PSG_StateAction(StateMem *sm, int load, int data_only)
{
   static channel_t cur;        /* What the first list is about */

   static SFORMAT CH_StateRegs[] =
   {
      SFVARN(cur.counter, "counter"),
      SFVARN(cur.frequency, "frequency"),
      SFVARN(cur.freq_cache, "freq_cache"),
      SFVARN(cur.control, "control"),
      SFVARN(cur.balance, "balance"),
      SFARRAYN(cur.waveform, 32, "waveform"),
      SFVARN(cur.waveform_index, "waveform_index"),
      SFVARN(cur.dda, "dda"),
      SFVARN(cur.noisectrl, "noisectrl"),
      SFVARN(cur.noisecount, "noisecount"),
      SFVARN(cur.lfsr, "lfsr"),
      SFARRAY32N(cur.vl, 2, "vl"),
      SFEND
   };

   static SFORMAT PSG_StateRegs[] =
   {
      SFVARN(psg.select, "select"),
      SFVARN(psg.globalbalance, "globalbalance"),
      SFVARN(psg.lfofreq, "lfofreq"),
      SFVARN(psg.lfoctrl, "lfoctrl"),
      SFVARN(psg.vol_update_counter, "vol_update_counter"),
      SFVARN(psg.vol_update_which, "vol_update_which"),
      SFVARN(psg.vol_update_vllatch, "vol_update_vllatch"),
      SFVARBN(psg.vol_pending, "vol_pending"),
      SFEND
   };

   unsigned i;
   int ret = 1;

   for (i = 0; i < CHANNELS; i++)
   {
      char name[5] = "SCH0";

      name[3]     += i;
      cur          = psg.channel[i];

      /* The LFO changes it at its own pace. Not in older states. */
      if (load)
         cur.freq_cache = 0;

      ret         &= MDFNSS_StateAction(sm, load, data_only, CH_StateRegs, name,
            false);

      if (load)
         psg.channel[i] = cur;
   }

   ret &= MDFNSS_StateAction(sm, load, data_only, PSG_StateRegs, "PSG", false);

   if (load)
   {
      psg.select             &= 0x07;
      psg.vol_update_which   &= 0x1F;
      psg.vol_update_vllatch &= 0x1F;
      if (psg.vol_update_counter < 0)
         psg.vol_update_counter = 0;

      for (i = 0; i < CHANNELS; i++)
      {
         unsigned w;
         channel_t *ch       = &psg.channel[i];

         ch->waveform_index &= 0x1F;
         ch->frequency      &= 0xFFF;
         ch->dda            &= 0x1F;
         ch->vl[0]          &= 0x1F;
         ch->vl[1]          &= 0x1F;

         ch->samp_accum      = 0;
         for (w = 0; w < 32; w++)
         {
            ch->waveform[w] &= 0x1F;
            ch->samp_accum  += ch->waveform[w];
         }

         if (!ch->lfsr)
            ch->lfsr         = 1;
         if (ch->noisecount <= 0)
            ch->noisecount   = 1;
         if (ch->counter <= 0)
            ch->counter      = 1;

         recalc_noise(ch);
         if (ch->freq_cache < 2 || ch->freq_cache > (4096 << 1) * 256)
            recalc(i);
         recalc_output(i);
      }
   }

   return ret;
}
