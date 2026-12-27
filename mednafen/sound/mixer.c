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

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mixer.h"

#ifdef __FAST_MATH__
#error "mixer.c does not work with unsafe math optimizations"
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* The filter that goes before the lower rate keeps the first 20 kHz and takes
 * about 90 dB off what is within that of 56 kHz and its multiples. It only
 * exists in the rows of the mixer. The long filter then works on far less than
 * what the input would be. */
#define EARLY_TAPS  640
#define EARLY_BETA  8.96

/* What other filters add to it for changes of the level, on the side of what
 * came before */
#define TAPS_BEFORE 80

/* Samples at the lower rate that are taken at a time */
#define LOW_BLOCK   128

/* Samples at the lower rate that a row starts ahead of its time. The filter is
 * that much behind. */
#define AHEAD       (EARLY_TAPS / MIXER_DECIMATE - 1)

/* What of a frame can be past its end, and all that it can take */
#define LOW_TAIL    (2 * EARLY_TAPS / MIXER_DECIMATE + MIXER_CHANGE_ROW)
#define LOW_SAMPLES ((65536 + EARLY_TAPS) / MIXER_DECIMATE + LOW_TAIL)

/* Blocks that go in the history before what is used up is dropped */
#define HISTORY_BLOCKS 4

/* Eight sums at once, where there are registers for them */
#if defined(MIXER_NEON64) || (defined(MIXER_SSE2) && (defined(__x86_64__) || defined(_M_X64)))
#define MIXER_WIDE
#endif

/* The loops keep four running sums, whatever the instruction set, so they all
 * add up in the same order. Only the one for 32-bit NEON has 16. */
#define TAPS_ALIGN 4

#define FLUSH_CORNER 20.0        /* Hz, of the bias removal */
#define RATE_ERROR   0.0000009
#define RATE_CLAMP   48000.0

typedef struct
{
   int64_t highpass;             /* 48.16; what is below that */
   int64_t bias;                 /* After the resampler */
   int32_t level;
   float  *history;              /* At the lower rate */
} channel_t;

typedef struct
{
   mixer_t pub;                  /* First, as it is what callers have */

   channel_t ch[2];

   double   adpcm_last[2];       /* What came out of the filter for it */
   int32_t  adpcm_level;
   int      adpcm_rests;         /* It stays as it is */

   int       native;             /* Without one: the lower rate comes out */

   /* Resampler */
   float    *taps;               /* A row for each phase, aligned */
   uint32_t *step;               /* Input samples to go forward on a phase */
   void     *taps_mem;
   uint32_t  num_phases;
   uint32_t  num_taps;
   uint32_t  history_size;
   uint32_t  phase;
   uint32_t  pos;                /* In the history, of the next output */
   uint32_t  fill;
   int64_t   bias_mult;

   /* What the sources started the frame with */
   int32_t   psg_tail[LOW_TAIL * 2];
   int32_t   adpcm_tail[LOW_TAIL];
   float     cdda_tail[LOW_TAIL * 2];
} state_t;

static void make_rows(mixer_t *mixer);

mixer_t *mixer_new(int with_cd)
{
   state_t *s   = (state_t*)calloc(1, sizeof(*s));
   mixer_t *pub = &s->pub;

   if (!s)
      return NULL;

   pub->psg           = (int32_t*)calloc(LOW_SAMPLES * 2, sizeof(int32_t));
   if (with_cd)
   {
      pub->adpcm      = (int32_t*)calloc(LOW_SAMPLES, sizeof(int32_t));
      pub->cdda       = (float*)calloc(LOW_SAMPLES * 2, sizeof(float));
      pub->adpcm_rows = (int16_t(*)[MIXER_CHANGE_ROW])malloc(MIXER_ADPCM_ROWS
            * sizeof(*pub->adpcm_rows));
      pub->cdda_rows  = (float(*)[MIXER_SAMPLE_ROW])malloc((MIXER_CDDA_ROWS + 1)
            * sizeof(*pub->cdda_rows));
   }

   if (!pub->psg || (with_cd && (!pub->adpcm || !pub->cdda
               || !pub->adpcm_rows || !pub->cdda_rows)))
   {
      mixer_free(pub);
      return NULL;
   }

   s->adpcm_rests = 1;
   make_rows(pub);
   return pub;
}

static void free_resampler(state_t *s)
{
   free(s->taps_mem);
   free(s->step);
   free(s->ch[0].history);
   s->taps_mem      = NULL;
   s->taps          = NULL;
   s->step          = NULL;
   s->ch[0].history = NULL;
   s->ch[1].history = NULL;
}

void mixer_free(mixer_t *mixer)
{
   state_t *s = (state_t*)mixer;
   if (!s)
      return;
   free_resampler(s);
   free(s->pub.psg);
   free(s->pub.adpcm);
   free(s->pub.cdda);
   free(s->pub.adpcm_rows);
   free(s->pub.cdda_rows);
   free(s);
}

/* Filter design */

/* start is where the first sample is from the middle: 0.5 for an even size, but
 * close to it is fine for a long filter. */
static void kaiser_window(double *io, int count, double beta, double start)
{
   double i;
   double rescale  = 0;
   double *end     = io + count;
   double beta2    = beta * beta * (double)-0.25;
   double to_fract = beta2 / ((double)count * count);

   for (i = start; io < end; io++, i += 1)
   {
      double x = i * i * to_fract - beta2;
      double u = x;
      double k = x + 1;
      double n = 2;

      do
      {
         u *= x / (n * n);
         n += 1;
         k += u;
      } while (k <= u * (1 << 16));

      if (i == start)
         rescale = 1 / k;        /* Otherwise values get large */
      *io *= k * rescale;
   }
}

/* The size is even */
static void windowed_sinc(double *out, int size, double cutoff, double beta,
      double start)
{
   int i;
   double scale;
   double sum  = 0;
   int half    = size / 2;
   double *mid = out + half;

   for (i = 0; i < half; i++)
   {
      double angle = (i * 2 + 1) * (M_PI / 2);
      mid[i]       = sin(angle * cutoff) / angle;
   }

   kaiser_window(mid, half, beta, start);

   for (i = 0; i < half; i++)
      out[i] = mid[half - 1 - i];

   for (i = 0; i < size; i++)
      sum += out[i];
   scale = 1.0 / sum;
   for (i = 0; i < size; i++)
      out[i] *= scale;
}

/* ADPCM goes through a filter that resonates at 6.4 kHz and takes off what is
 * above, with these two poles for each sample of the input */
#define ADPCM_RADIUS 0.9778975249666689
#define ADPCM_ANGLE  0.02234042574909771

/* A filter takes from the samples before as well, so these go backwards. */

/* Takes off the highest frequencies: a quarter of the difference for each
 * sample */
static void add_lowpass(double *taps, int count)
{
   int i;
   double v = 0;

   for (i = count - 1; i >= 0; i--)
   {
      v      += (taps[i] - v) / 4;
      taps[i] = v;
   }
}

/* With poles at the 32nd power, the filter for ADPCM does the same at the lower
 * rate as at that of the input, but for one with this many taps before it. */
static void add_adpcm_rest(double *taps, int count)
{
   double rest[MIXER_DECIMATE * 2 - 1];
   int i, k, n;

   for (n = 0; n < MIXER_DECIMATE * 2 - 1; n++)
   {
      rest[n] = 0;
      for (k = 0; k < MIXER_DECIMATE; k++)
         if (n - k >= 0 && n - k < MIXER_DECIMATE)
            rest[n] += pow(ADPCM_RADIUS, n) * cos((2 * k - n) * ADPCM_ANGLE);
   }

   for (i = 0; i < count; i++)
   {
      double sum = 0;
      for (n = 0; n < MIXER_DECIMATE * 2 - 1 && i + n < count; n++)
         sum    += rest[n] * taps[i + n];
      taps[i]    = sum;
   }
}

static void sum_taps(double *rest, const double *taps)
{
   int n;
   double sum = 0;

   for (n = TAPS_BEFORE + EARLY_TAPS - 1; n >= 0; n--)
   {
      sum    += taps[n];
      rest[n] = sum;
   }
}

/* What comes out at the lower rate for a change of the level. between has what
 * of it goes to each of 7 samples, from this one on, and rest the sum of the
 * taps from each one on. The rows are rounded so that no error is left once all
 * has come. */
static void make_change_row(double *row, const double *rest, unsigned sample,
      const double *between)
{
   int i, k;
   double before = 0;

   for (i = 0; i < MIXER_CHANGE_ROW; i++)
   {
      double sum = 0;

      for (k = 0; k < 7; k++)
      {
         const int n = TAPS_BEFORE + (int)sample + k
            - (i - AHEAD) * MIXER_DECIMATE;
         if (n < TAPS_BEFORE + EARLY_TAPS)
            sum     += rest[(n < 0) ? 0 : n] * between[k];
      }

      sum    = (i == MIXER_CHANGE_ROW - 1) ? (1 << 14)
         : floor(sum / rest[0] * (1 << 14) + 0.5);
      row[i] = sum - before;
      before = sum;
   }
}

/* As above, for a single sample */
static void make_sample_row(float *row, const double *taps, unsigned sample,
      const double *between)
{
   int i, k;

   for (i = 0; i < MIXER_SAMPLE_ROW; i++)
   {
      double sum = 0;

      for (k = 0; k < 7; k++)
      {
         const int n = (int)sample + k - (i - AHEAD) * MIXER_DECIMATE;
         if (n >= 0 && n < EARLY_TAPS)
            sum     += taps[n] * between[k];
      }
      row[i] = (float)sum;
   }
}

static void make_rows(mixer_t *mixer)
{
   /* The PSG has two clocks to a sample; in 2048ths */
   static const int16_t psg[2][7] =
   {
      { 35, 250, 579, 641, 425, 112,  6 },
      {  6, 112, 425, 641, 579, 250, 35 }
   };
   /* 64 parts of a sample; in 256ths */
   static const uint8_t adpcm[64][7] =
   {
#include "mixer_adpcm.inc"
   };
   /* The same, and one more on both sides */
   static const int16_t cdda[1 + 64 + 1][8] =
   {
#include "mixer_cdda.inc"
   };
   double taps[TAPS_BEFORE + EARLY_TAPS];
   double rest[TAPS_BEFORE + EARLY_TAPS];
   double between[7], row[MIXER_CHANGE_ROW];
   unsigned i, k;

   memset(taps, 0, sizeof(taps));
   windowed_sinc(taps + TAPS_BEFORE, EARLY_TAPS, 1.0 / MIXER_DECIMATE,
         EARLY_BETA, 0.5);

   for (i = 0; mixer->adpcm && i <= MIXER_CDDA_ROWS; i++)
   {
      /* An eighth of a part less centers the filter */
      const unsigned at   = i << MIXER_CDDA_SHIFT;
      const unsigned part = (at & 0xFFFF) >> 10;

      for (k = 0; k < 7; k++)
         between[k] = (cdda[part + 1][k] * 7.0 + cdda[part][k]) / 8 / (1 << 18);
      make_sample_row(mixer->cdda_rows[i], taps + TAPS_BEFORE, at >> 16,
            between);
   }

   add_lowpass(taps, TAPS_BEFORE + EARLY_TAPS);
   sum_taps(rest, taps);

   for (i = 0; i < MIXER_PSG_ROWS; i++)
   {
      for (k = 0; k < 7; k++)
         between[k] = psg[i & 1][k] / 2048.0;
      make_change_row(row, rest, i / 2, between);
      for (k = 0; k < MIXER_CHANGE_ROW; k++)
      {
         mixer->psg_rows[i][k * 2]     = (int32_t)row[k];
         mixer->psg_rows[i][k * 2 + 1] = (int32_t)row[k];
      }
   }

   if (!mixer->adpcm)
      return;

   add_adpcm_rest(taps, TAPS_BEFORE + EARLY_TAPS);
   sum_taps(rest, taps);

   for (i = 0; i < MIXER_ADPCM_ROWS; i++)
   {
      for (k = 0; k < 7; k++)
         between[k] = adpcm[i & 63][k] / 256.0;
      make_change_row(row, rest, i / 64, between);
      for (k = 0; k < MIXER_CHANGE_ROW; k++)
         mixer->adpcm_rows[i][k] = (int16_t)row[k];
   }
}

/* What is still to come of changes comes at once */
static void settle(state_t *s)
{
   unsigned i;

   for (i = 0; i < LOW_TAIL * 2; i++)
      s->ch[i & 1].level += s->pub.psg[i];
   memset(s->pub.psg, 0, sizeof(s->psg_tail));
   memset(s->psg_tail, 0, sizeof(s->psg_tail));

   if (s->pub.adpcm)
   {
      for (i = 0; i < LOW_TAIL; i++)
         s->adpcm_level  += s->pub.adpcm[i];
      memset(s->pub.adpcm, 0, sizeof(s->adpcm_tail));
      memset(s->adpcm_tail, 0, sizeof(s->adpcm_tail));
      memset(s->pub.cdda, 0, sizeof(s->cdda_tail));
      memset(s->cdda_tail, 0, sizeof(s->cdda_tail));
      s->adpcm_rests = 0;
   }
   s->pub.from = 0;
}

static void start_output(state_t *s, double rate)
{
   s->bias_mult  = (int64_t)(65536 * FLUSH_CORNER / rate);
   s->phase      = 0;
   s->pos        = 0;
   s->fill       = 0;
   s->ch[0].bias = 0;
   s->ch[1].bias = 0;
   settle(s);
}

/* Zero for denormals, and for what could lead to one */
static float flush_small(float v)
{
   union
   {
      float f;
      uint32_t i;
   } u;

   u.f = v;
   return ((u.i >> 23) & 0xff) <= 24 ? 0 : v;
}

static double min_double(double a, double b)
{
   return a < b ? a : b;
}

int mixer_set_rate(mixer_t *mixer, double input_rate, double output_rate,
      int quality)
{
   static const struct
   {
      double beta;
      double d;
      double obw;
   } table[6] =
   {
      {  5.658, 3.62, 0.65 },
      {  6.764, 4.32, 0.70 },
      {  7.865, 5.00, 0.75 },
      {  8.960, 5.70, 0.80 },
      { 10.056, 6.40, 0.85 },
      { 10.056, 6.40, 0.90 }
   };
   double cutoff, bandwidth, transition, obw, ratio, low_rate;
   uint32_t i, phase, advance, needed;
   uint32_t last    = 0;
   double findo     = 0;
   double *proto    = NULL;
   state_t *s       = (state_t*)mixer;

   if (!output_rate)
   {
      free_resampler(s);
      s->native = 1;
      s->ch[0].history = (float*)calloc(2 * LOW_BLOCK, sizeof(float));
      if (!s->ch[0].history)
         return 0;
      s->ch[1].history = s->ch[0].history + LOW_BLOCK;
      start_output(s, input_rate / MIXER_DECIMATE);
      return 1;
   }

   s->native   = 0;
   if (quality < 0 || quality > 5)
      quality = 3;
   obw         = table[quality].obw;

   input_rate /= MIXER_DECIMATE;
   ratio       = input_rate / output_rate;
   low_rate    = min_double(input_rate, output_rate);

   free_resampler(s);

   /* The number of phases that comes close enough to the ratio */
   s->num_phases = 0;
   do
   {
      s->num_phases++;
      findo += ratio;
   } while (fabs(1.0 - ((floor(0.5 + findo) / s->num_phases) / ratio))
         > RATE_ERROR);
   advance = (uint32_t)floor(0.5 + findo);

   /* A wider transition band for higher output rates, for less to compute */
   transition  = min_double(RATE_CLAMP,
         (48000.0 + min_double(RATE_CLAMP, output_rate)) / 2 / obw);
   cutoff      = obw * (min_double(transition, low_rate) / input_rate);
   bandwidth   = (min_double(RATE_CLAMP, low_rate) / input_rate) - cutoff;
   /* Always even */
   needed      = ((uint32_t)ceil(table[quality].d / bandwidth * 2) + 3) / 4 * 2;
   if (needed < 8)
      needed   = 8;
   s->num_taps = (needed + TAPS_ALIGN - 1) & ~(uint32_t)(TAPS_ALIGN - 1);

   /* Again, now that there may be more taps */
   cutoff      = min_double(obw * transition / input_rate,
         low_rate / input_rate - (table[quality].d / needed));
   if (ceil(cutoff) > 1.0)
      cutoff   = 1.0;

   /* What is still in use, and up to four outputs that wait for others */
   s->history_size  = s->num_taps + 4 * (uint32_t)ceil(ratio) + 8
      + HISTORY_BLOCKS * LOW_BLOCK;

   s->step          = (uint32_t*)malloc(s->num_phases * sizeof(*s->step));
   s->taps_mem      = malloc((size_t)s->num_taps * s->num_phases
         * sizeof(float) + 64);
   s->ch[0].history = (float*)calloc(2 * (size_t)s->history_size,
         sizeof(float));
   proto            = (double*)malloc((size_t)needed * s->num_phases
         * sizeof(*proto));
   if (!s->step || !s->taps_mem || !s->ch[0].history || !proto)
   {
      free(proto);
      free_resampler(s);
      return 0;
   }
   s->ch[1].history = s->ch[0].history + s->history_size;
   s->taps          = (float*)(((uintptr_t)s->taps_mem + 63)
         & ~(uintptr_t)63);

   for (i = 0; i < s->num_phases; i++)
   {
      uint32_t index = (uint32_t)((uint64_t)i * advance / s->num_phases);
      s->step[i]     = index - last;
      last           = index;
   }
   s->step[0] = advance - last;

   windowed_sinc(proto, (int)(needed * s->num_phases),
         cutoff / s->num_phases, table[quality].beta, 0);

   for (phase = 0; phase < s->num_phases; phase++)
   {
      float *row   = s->taps + (size_t)phase * s->num_taps;
      uint32_t sub = s->num_phases - 1
         - (uint32_t)(((uint64_t)phase * advance) % s->num_phases);

      /* The rest is only there for the loops. */
      for (i = 0; i < s->num_taps - needed; i++)
         *row++ = 0;
      for (i = 0; i < needed; i++)
         row[i] = flush_small((float)(proto[(size_t)i * s->num_phases + sub]
                  * s->num_phases));
   }
   free(proto);

   start_output(s, output_rate);
   return 1;
}

/* Resampler */

#ifndef MIXER_WIDE
static INLINE int32_t mac(const float *wave, const float *taps, uint32_t count)
{
#if defined(MIXER_NEON32)
   float32x4_t a0 = vdupq_n_f32(0);
   float32x4_t a1 = a0, a2 = a0, a3 = a0;
   float32x2_t sum;

   for (; count >= 16; count -= 16, taps += 16, wave += 16)
   {
      a0  = vmlaq_f32(a0, vld1q_f32(taps +  0), vld1q_f32(wave +  0));
      a1  = vmlaq_f32(a1, vld1q_f32(taps +  4), vld1q_f32(wave +  4));
      a2  = vmlaq_f32(a2, vld1q_f32(taps +  8), vld1q_f32(wave +  8));
      a3  = vmlaq_f32(a3, vld1q_f32(taps + 12), vld1q_f32(wave + 12));
   }
   for (; count; count -= 4, taps += 4, wave += 4)
      a0  = vmlaq_f32(a0, vld1q_f32(taps), vld1q_f32(wave));
   a0     = vaddq_f32(vaddq_f32(a0, a1), vaddq_f32(a2, a3));
   sum    = vadd_f32(vget_high_f32(a0), vget_low_f32(a0));
   return vget_lane_s32(vcvt_s32_f32(vpadd_f32(sum, sum)), 0);
#else
   uint32_t i;
   float a0 = 0, a1 = 0, a2 = 0, a3 = 0;

   for (i = 0; i < count; i += 4)
   {
      a0 += wave[i + 0] * taps[i + 0];
      a1 += wave[i + 1] * taps[i + 1];
      a2 += wave[i + 2] * taps[i + 2];
      a3 += wave[i + 3] * taps[i + 3];
   }
   return (int32_t)((a0 + a2) + (a1 + a3));
#endif
}
#endif

#if defined(MIXER_SSE2)
/* (lane 0 + lane 2) + (lane 1 + lane 3), for four at once */
#define STORE_SUMS(out, a, b, c, d) do { \
   __m128 t0 = _mm_add_ps(_mm_unpacklo_ps(a, b), _mm_unpackhi_ps(a, b)); \
   __m128 t1 = _mm_add_ps(_mm_unpacklo_ps(c, d), _mm_unpackhi_ps(c, d)); \
   _mm_storeu_si128((__m128i*)(out), _mm_cvttps_epi32(_mm_add_ps( \
               _mm_movelh_ps(t0, t1), _mm_movehl_ps(t1, t0)))); \
} while (0)
#elif defined(MIXER_NEON64)
#define STORE_SUMS(out, a, b, c, d) do { \
   float32x4_t t0 = vaddq_f32(vzip1q_f32(a, b), vzip2q_f32(a, b)); \
   float32x4_t t1 = vaddq_f32(vzip1q_f32(c, d), vzip2q_f32(c, d)); \
   vst1q_s32((out), vcvtq_s32_f32(vaddq_f32( \
               vcombine_f32(vget_low_f32(t0), vget_low_f32(t1)), \
               vcombine_f32(vget_high_f32(t0), vget_high_f32(t1))))); \
} while (0)
#endif

/* Four outputs of both channels: both need the same taps, and the additions
 * for one do not wait for those of another. */
static void mac_group(const float *l, const float *r, const uint32_t *pos,
      const float *const *taps, uint32_t count, int32_t *left, int32_t *right)
{
#if defined(MIXER_WIDE) || defined(MIXER_SSE2)
   const float *t0 = taps[0], *t1 = taps[1], *t2 = taps[2], *t3 = taps[3];
   uint32_t i;
#endif
#if defined(MIXER_WIDE)
   const float *l0 = l + pos[0], *l1 = l + pos[1];
   const float *l2 = l + pos[2], *l3 = l + pos[3];
   /* From the left to the right */
   const ptrdiff_t d = r - l;
#endif

#if defined(MIXER_WIDE) && defined(MIXER_SSE2)
   __m128 a0 = _mm_setzero_ps();
   __m128 a1 = a0, a2 = a0, a3 = a0, b0 = a0, b1 = a0, b2 = a0, b3 = a0;

#define MAC(a, b, w, t) do { \
   __m128 c = _mm_load_ps((t) + i); \
   a = _mm_add_ps(a, _mm_mul_ps(_mm_loadu_ps((w) + i), c)); \
   b = _mm_add_ps(b, _mm_mul_ps(_mm_loadu_ps((w) + d + i), c)); \
} while (0)
   for (i = 0; i < count; i += 4)
   {
      MAC(a0, b0, l0, t0);
      MAC(a1, b1, l1, t1);
      MAC(a2, b2, l2, t2);
      MAC(a3, b3, l3, t3);
   }
#undef MAC
   STORE_SUMS(left,  a0, a1, a2, a3);
   STORE_SUMS(right, b0, b1, b2, b3);
#elif defined(MIXER_WIDE)
   float32x4_t a0 = vdupq_n_f32(0);
   float32x4_t a1 = a0, a2 = a0, a3 = a0, b0 = a0, b1 = a0, b2 = a0, b3 = a0;

#define MAC(a, b, w, t) do { \
   float32x4_t c = vld1q_f32((t) + i); \
   a = vfmaq_f32(a, vld1q_f32((w) + i), c); \
   b = vfmaq_f32(b, vld1q_f32((w) + d + i), c); \
} while (0)
   for (i = 0; i < count; i += 4)
   {
      MAC(a0, b0, l0, t0);
      MAC(a1, b1, l1, t1);
      MAC(a2, b2, l2, t2);
      MAC(a3, b3, l3, t3);
   }
#undef MAC
   STORE_SUMS(left,  a0, a1, a2, a3);
   STORE_SUMS(right, b0, b1, b2, b3);
#elif defined(MIXER_SSE2)
   unsigned ch;
   for (ch = 0; ch < 2; ch++)
   {
      const float *w0 = (ch ? r : l) + pos[0], *w1 = (ch ? r : l) + pos[1];
      const float *w2 = (ch ? r : l) + pos[2], *w3 = (ch ? r : l) + pos[3];
      __m128 a0       = _mm_setzero_ps();
      __m128 a1       = a0, a2 = a0, a3 = a0;

      for (i = 0; i < count; i += 4)
      {
         a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(w0 + i), _mm_load_ps(t0 + i)));
         a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(w1 + i), _mm_load_ps(t1 + i)));
         a2 = _mm_add_ps(a2, _mm_mul_ps(_mm_loadu_ps(w2 + i), _mm_load_ps(t2 + i)));
         a3 = _mm_add_ps(a3, _mm_mul_ps(_mm_loadu_ps(w3 + i), _mm_load_ps(t3 + i)));
      }
      STORE_SUMS(ch ? right : left, a0, a1, a2, a3);
   }
#else
   unsigned n;
   for (n = 0; n < 4; n++)
   {
      left[n]  = mac(l + pos[n], taps[n], count);
      right[n] = mac(r + pos[n], taps[n], count);
   }
#endif
}

/* Takes off the bias, and what the values have more than 16 bits */
static INLINE int16_t finish_sample(int64_t *bias, int64_t bias_mult,
      int32_t v)
{
   *bias += (((int64_t)v * 65536 - *bias) * bias_mult) >> 16;
   v      = (int32_t)(v - (*bias >> 16));
   v      = (v + ((v >> 31) & 255)) >> 8;
   if (v < -32768)
      v = -32768;
   else if (v > 32767)
      v = 32767;
   return (int16_t)v;
}

/* Puts out all of the history as it is */
static size_t put_native(state_t *s, int16_t *out, size_t max)
{
   unsigned ch, i;
   const unsigned count = (s->fill < max) ? s->fill : (unsigned)max;

   for (ch = 0; ch < 2; ch++)
   {
      const float *in = s->ch[ch].history;
      int64_t bias    = s->ch[ch].bias;

      for (i = 0; i < count; i++)
         out[i * 2 + ch] = finish_sample(&bias, s->bias_mult,
               (int32_t)in[i]);
      s->ch[ch].bias  = bias;
   }

   s->fill = 0;
   return count;
}

/* Puts out what the history is good for: in groups of four, and what is left
 * over only with the last block. */
static size_t resample(state_t *s, int last, int16_t *out, size_t max)
{
   int32_t left[4], right[4];
   const float *taps[4];
   uint32_t at[4];
   size_t done = 0;
   int64_t bias_left       = s->ch[0].bias;
   int64_t bias_right      = s->ch[1].bias;
   const int64_t bias_mult = s->bias_mult;

   for (;;)
   {
      unsigned i;
      unsigned n     = 0;
      uint32_t phase = s->phase;
      uint32_t pos   = s->pos;

      while (n < 4 && pos + s->num_taps < s->fill && done + n < max)
      {
         at[n]   = pos;
         taps[n] = s->taps + (size_t)phase * s->num_taps;
         n++;
         if (++phase == s->num_phases)
            phase = 0;
         pos    += s->step[phase];
      }

      if (!n || (n < 4 && !last))
      {
         s->ch[0].bias = bias_left;
         s->ch[1].bias = bias_right;
         return done;
      }

      /* Any place will do for the ones that are not used */
      for (i = n; i < 4; i++)
      {
         at[i]   = at[0];
         taps[i] = taps[0];
      }
      mac_group(s->ch[0].history, s->ch[1].history, at, taps, s->num_taps,
            left, right);

      for (i = 0; i < n; i++, done++)
      {
         out[done * 2]     = finish_sample(&bias_left, bias_mult, left[i]);
         out[done * 2 + 1] = finish_sample(&bias_right, bias_mult, right[i]);
      }
      s->phase = phase;
      s->pos   = pos;
   }
}

/* Makes room for a block in the history */
static void drop_used(state_t *s)
{
   uint32_t used = s->pos < s->fill ? s->pos : s->fill;
   uint32_t kept = s->fill - used;

   if (s->fill + LOW_BLOCK <= s->history_size)
      return;
   /* Only if the caller has no room for the output */
   if (kept + LOW_BLOCK > s->history_size)
   {
      kept   = s->history_size - LOW_BLOCK;
      used   = s->fill - kept;
      s->pos = used;
   }
   memmove(s->ch[0].history, s->ch[0].history + used, kept * sizeof(float));
   memmove(s->ch[1].history, s->ch[1].history + used, kept * sizeof(float));
   s->fill  = kept;
   s->pos  -= used;
}

/* Filters */

/* What add_adpcm_rest() leaves */
static void filter_adpcm(state_t *s, float *out, unsigned count,
      const int32_t *changes)
{
   /* From the radius to the power of 32, and 32 times the angle */
   static const double a = 0.7386824633065294;
   static const double b = -0.23920717617381987;
   unsigned i;
   double furthest = 0;
   int32_t level   = s->adpcm_level;
   double last     = s->adpcm_last[0];
   double before   = s->adpcm_last[1];

   for (i = 0; i < count; i++)
   {
      double x, y;

      if (changes)
         level += changes[i];

      x      = level * (1.0 / (1 << 6));
      y      = (1.0 - a - b) * x + a * last + b * before;
      before = last;
      last   = y;
      out[i] = (float)y;

      if (fabs(y - x) > furthest)
         furthest = fabs(y - x);
   }

   s->adpcm_level   = level;
   s->adpcm_last[0] = last;
   s->adpcm_last[1] = before;

   /* With nothing going in, it soon comes to rest */
   if (!changes && count == LOW_BLOCK && furthest < 1.0 / 1024)
      s->adpcm_rests = 1;
}

/* Takes the lowest frequencies off the PSG, adds the others, and puts that in
 * the history. from is where the sources are. */
static void filter_block(state_t *s, unsigned from, unsigned count)
{
   float adpcm[LOW_BLOCK];
   unsigned i, ch;
   float rest        = 0;
   int any_adpcm     = 0;
   const float *cdda = s->pub.cdda_live ? s->pub.cdda + from * 2 : NULL;
   const int32_t *psg = s->pub.psg + from * 2;
   float *out[2];
   int32_t level[2];
   int64_t below[2];

   for (ch = 0; ch < 2; ch++)
   {
      out[ch]        = s->ch[ch].history + s->fill;
      level[ch]      = s->ch[ch].level;
      below[ch]      = s->ch[ch].highpass;
   }

   if (s->pub.adpcm_live)
      s->adpcm_rests = 0;
   if (!s->adpcm_rests)
   {
      filter_adpcm(s, adpcm, count, s->pub.adpcm_live
            ? s->pub.adpcm + from : NULL);
      any_adpcm      = 1;
   }
   else
      rest           = (float)(s->adpcm_level * (1.0 / (1 << 6)));

   for (i = 0; i < count; i++)
   {
      int64_t d;

      level[0]  += psg[i * 2];
      d          = (int64_t)level[0] * 1024 - below[0];
      below[0]  += d >> 9;
      out[0][i]  = (float)(int32_t)(d >> 16) + rest;

      level[1]  += psg[i * 2 + 1];
      d          = (int64_t)level[1] * 1024 - below[1];
      below[1]  += d >> 9;
      out[1][i]  = (float)(int32_t)(d >> 16) + rest;
   }

   for (ch = 0; ch < 2; ch++)
   {
      s->ch[ch].level    = level[ch];
      s->ch[ch].highpass = below[ch];

      if (any_adpcm)
         for (i = 0; i < count; i++)
            out[ch][i] += adpcm[i];
      if (cdda)
         for (i = 0; i < count; i++)
            out[ch][i] += cdda[i * 2 + ch];
   }

   s->fill += count;
}

/* The end of the frame becomes the start of the next one. What of it has been
 * used is cleared, and the rest kept to go back to. Returns 0 if that is all
 * zero. */
static int next_frame(void *buf, void *tail, unsigned used, size_t sample)
{
   size_t i;
   uint8_t *in      = (uint8_t*)buf + used * sample;
   const size_t len = LOW_TAIL * sample;
   int any          = 0;

   memset(in, 0, AHEAD * sample);
   memcpy(tail, in, len);
   memset(buf, 0, used * sample + len);
   memcpy(buf, tail, len);

   for (i = 0; i < len / 4 && !any; i++)
      any           = ((const int32_t*)buf)[i] != 0;
   return any;
}

size_t mixer_run(mixer_t *mixer, unsigned count, int16_t *out, size_t max)
{
   unsigned i, low, pos;
   size_t done = 0;
   state_t *s  = (state_t*)mixer;

   if (!s->ch[0].history)
   {
      mixer_skip(mixer, count);
      return 0;
   }

   /* Before the very first output */
   for (i = 0; i < AHEAD; i++)
   {
      s->ch[0].level    += mixer->psg[i * 2];
      s->ch[1].level    += mixer->psg[i * 2 + 1];
      if (mixer->adpcm)
         s->adpcm_level += mixer->adpcm[i];
   }

   count += mixer->from;
   low    = (count < EARLY_TAPS) ? 0
      : (count - EARLY_TAPS) / MIXER_DECIMATE + 1;

   for (pos = 0; pos < low; pos += i)
   {
      i      = low - pos < LOW_BLOCK ? low - pos : LOW_BLOCK;
      if (s->native)
      {
         filter_block(s, AHEAD + pos, i);
         done += put_native(s, out + done * 2, max - done);
      }
      else
      {
         drop_used(s);
         filter_block(s, AHEAD + pos, i);
         done += resample(s, pos + i == low, out + done * 2, max - done);
      }
   }

   next_frame(mixer->psg, s->psg_tail, low, 2 * sizeof(int32_t));
   if (mixer->adpcm_live)
      mixer->adpcm_live = next_frame(mixer->adpcm, s->adpcm_tail, low,
            sizeof(int32_t));
   if (mixer->cdda_live)
      mixer->cdda_live  = next_frame(mixer->cdda, s->cdda_tail, low,
            2 * sizeof(float));
   mixer->from          = count - low * MIXER_DECIMATE;
   return done;
}

void mixer_skip(mixer_t *mixer, unsigned count)
{
   unsigned i, k;
   /* Up to where there can be anything */
   const unsigned end = (mixer->from + count) / MIXER_DECIMATE + LOW_TAIL;
   int32_t change[2] = { 0, 0 };
   state_t *s        = (state_t*)mixer;

   /* All that changed comes with the start of the next frame, on top of what is
    * still to come from the last one that was heard */
   for (i = 0; i < end; i++)
   {
      change[0] += mixer->psg[i * 2];
      change[1] += mixer->psg[i * 2 + 1];
   }
   for (i = 0; i < LOW_TAIL * 2; i++)
      change[i & 1] -= s->psg_tail[i];
   memset(mixer->psg, 0, end * 2 * sizeof(int32_t));
   memcpy(mixer->psg, s->psg_tail, sizeof(s->psg_tail));

   for (i = 0; i < MIXER_CHANGE_ROW * 2; i++)
      mixer->psg[mixer->from / MIXER_DECIMATE * 2 + i] += change[i & 1]
         / (1 << 14) * mixer->psg_rows[mixer->from % MIXER_DECIMATE * 2][i];
   memcpy(s->psg_tail, mixer->psg, sizeof(s->psg_tail));

   if (mixer->adpcm_live)
   {
      int32_t sum = 0;

      for (i = 0; i < end; i++)
         sum += mixer->adpcm[i];
      for (i = 0; i < LOW_TAIL; i++)
         sum -= s->adpcm_tail[i];
      memset(mixer->adpcm, 0, end * sizeof(int32_t));
      memcpy(mixer->adpcm, s->adpcm_tail, sizeof(s->adpcm_tail));

      k = mixer->from % MIXER_DECIMATE * 64;
      for (i = 0; i < MIXER_CHANGE_ROW; i++)
         mixer->adpcm[mixer->from / MIXER_DECIMATE + i] += sum / (1 << 14)
            * mixer->adpcm_rows[k][i];
      memcpy(s->adpcm_tail, mixer->adpcm, sizeof(s->adpcm_tail));
   }

   if (mixer->cdda_live)
   {
      memset(mixer->cdda, 0, end * 2 * sizeof(float));
      memcpy(mixer->cdda, s->cdda_tail, sizeof(s->cdda_tail));
   }
}
