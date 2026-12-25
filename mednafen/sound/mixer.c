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

/* Input samples that are taken at a time, a multiple of 4 and of DECIMATE */
#define BLOCK 1024

/* The input goes down to an eighth of its rate first. That takes a short filter,
 * as only what would end up in the audible range has to go: it keeps the first
 * 22 kHz and takes about 95 dB off what is within that of 224 kHz and its
 * multiples. The long filter then works on far less.
 *
 * The PSG never exists at the full rate. Its level only changes now and then,
 * and mixer_change() puts what the filter makes of a change where it goes. */
#define DECIMATE    8
#define EARLY_TAPS  64
#define EARLY_BETA  9.6
#define LOW_BLOCK   (BLOCK / DECIMATE)

/* Samples at the lower rate that a change starts ahead of its time. The filter
 * is that much behind. */
#define STEP_AHEAD  (EARLY_TAPS / DECIMATE - 1)

/* What a frame at the lower rate can take, and what of that can be past its
 * end */
#define LOW_TAIL    (2 * EARLY_TAPS / DECIMATE + MIXER_STEP_SIZE)
#define LOW_SAMPLES ((65536 + EARLY_TAPS) / DECIMATE + LOW_TAIL)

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
   int64_t lowpass;              /* 48.16 */
   int64_t highpass;
   int64_t bias;                 /* After the resampler */
   int32_t level;
   float  *history;              /* At the lower rate */
} channel_t;

typedef struct
{
   mixer_t pub;                  /* First, as it is what callers have */

   channel_t ch[2];

   int64_t adpcm_lowpass;
   int64_t adpcm_state[2];
   int32_t adpcm_level;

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

   /* What pub.psg started the frame with */
   int32_t   psg_tail[LOW_TAIL * 2];

   /* What the first filter still needs of ADPCM and CD audio, and a block */
   float     early_extra[2][EARLY_TAPS + BLOCK];
   float    *early_taps;         /* Aligned */
   unsigned  early_fill;
   unsigned  extra_tail;         /* Samples until early_extra is 0 */

   int32_t extra[2][BLOCK];      /* ADPCM and CD audio, mixed */
} state_t;

static void make_steps(mixer_t *mixer);

mixer_t *mixer_new(int with_cd)
{
   state_t *s = (state_t*)calloc(1, sizeof(*s));

   if (!s)
      return NULL;

   s->pub.psg = (int32_t*)calloc(LOW_SAMPLES * 2, sizeof(int32_t));
   if (with_cd)
      s->pub.adpcm   = (int32_t*)calloc(3 * MIXER_SAMPLES, sizeof(int32_t));

   if (!s->pub.psg || (with_cd && !s->pub.adpcm))
   {
      mixer_free(&s->pub);
      return NULL;
   }

   if (with_cd)
   {
      s->pub.cdda[0] = s->pub.adpcm + MIXER_SAMPLES;
      s->pub.cdda[1] = s->pub.adpcm + 2 * MIXER_SAMPLES;
   }
   make_steps(&s->pub);
   return &s->pub;
}

static void free_resampler(state_t *s)
{
   free(s->taps_mem);
   free(s->step);
   free(s->ch[0].history);
   s->taps_mem      = NULL;
   s->taps          = NULL;
   s->early_taps    = NULL;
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

static void make_early_taps(double *taps)
{
   windowed_sinc(taps, EARLY_TAPS, 1.0 / DECIMATE, EARLY_BETA, 0.5);
}

static void make_steps(mixer_t *mixer)
{
   /* The PSG has two clocks to a sample. This is where a change is in between,
    * in 2048ths. */
   static const int16_t between[2][7] =
   {
      { 35, 250, 579, 641, 425, 112,  6 },
      {  6, 112, 425, 641, 579, 250, 35 }
   };
   double taps[EARLY_TAPS];
   int phase, i, k, n;

   make_early_taps(taps);

   for (phase = 0; phase < MIXER_STEP_PHASES; phase++)
   {
      int32_t before = 0;

      for (i = 0; i < MIXER_STEP_SIZE; i++)
      {
         int32_t level;
         double sum = 0;

         /* The taps that are at the change or after it */
         for (k = 0; k < 7; k++)
         {
            n = phase / 2 + k - (i - STEP_AHEAD) * DECIMATE;
            for (n = (n < 0) ? 0 : n; n < EARLY_TAPS; n++)
               sum += taps[n] * between[phase & 1][k];
         }

         level                         = (int32_t)floor(sum * 8 + 0.5);
         mixer->step[phase][i * 2]     = level - before;
         mixer->step[phase][i * 2 + 1] = level - before;
         before                        = level;
      }
   }
}

/* What is still to come of changes comes at once */
static void settle_psg(state_t *s)
{
   unsigned i;
   for (i = 0; i < LOW_TAIL * 2; i++)
   {
      s->ch[i & 1].level += s->pub.psg[i];
      s->pub.psg[i]       = 0;
      s->psg_tail[i]      = 0;
   }
   s->pub.psg_from        = 0;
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
   double early[EARLY_TAPS];
   double cutoff, bandwidth, transition, obw, ratio, low_rate;
   uint32_t i, phase, advance;
   uint32_t last    = 0;
   double findo     = 0;
   double *proto    = NULL;
   state_t *s       = (state_t*)mixer;

   if (quality < 0 || quality > 5)
      quality = 3;
   obw         = table[quality].obw;

   input_rate /= DECIMATE;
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
   s->num_taps = (uint32_t)ceil(table[quality].d / bandwidth);
   if (s->num_taps < 16)
      s->num_taps = 16;
   s->num_taps = (s->num_taps + TAPS_ALIGN - 1) & ~(uint32_t)(TAPS_ALIGN - 1);

   /* Again, now that there may be more taps */
   cutoff      = min_double(obw * transition / input_rate,
         low_rate / input_rate - (table[quality].d / s->num_taps));
   if (ceil(cutoff) > 1.0)
      cutoff   = 1.0;

   /* What is still in use, and up to four outputs that wait for others */
   s->history_size  = s->num_taps + 4 * (uint32_t)ceil(ratio) + 8
      + HISTORY_BLOCKS * LOW_BLOCK;

   s->step          = (uint32_t*)malloc(s->num_phases * sizeof(*s->step));
   s->taps_mem      = malloc(((size_t)s->num_taps * s->num_phases
            + EARLY_TAPS) * sizeof(float) + 64);
   s->ch[0].history = (float*)calloc(2 * (size_t)s->history_size,
         sizeof(float));
   proto            = (double*)malloc((size_t)s->num_taps * s->num_phases
         * sizeof(*proto));
   if (!s->step || !s->taps_mem || !s->ch[0].history || !proto)
   {
      free(proto);
      free_resampler(s);
      return 0;
   }
   s->ch[1].history = s->ch[0].history + s->history_size;
   s->early_taps    = (float*)(((uintptr_t)s->taps_mem + 63)
         & ~(uintptr_t)63);
   s->taps          = s->early_taps + EARLY_TAPS;

   make_early_taps(early);
   for (i = 0; i < EARLY_TAPS; i++)
      s->early_taps[i] = (float)early[i];

   for (i = 0; i < s->num_phases; i++)
   {
      uint32_t index = (uint32_t)((uint64_t)i * advance / s->num_phases);
      s->step[i]     = index - last;
      last           = index;
   }
   s->step[0] = advance - last;

   windowed_sinc(proto, (int)(s->num_taps * s->num_phases),
         cutoff / s->num_phases, table[quality].beta, 0);

   for (phase = 0; phase < s->num_phases; phase++)
   {
      float *row   = s->taps + (size_t)phase * s->num_taps;
      uint32_t sub = s->num_phases - 1
         - (uint32_t)(((uint64_t)phase * advance) % s->num_phases);
      for (i = 0; i < s->num_taps; i++)
         row[i] = flush_small((float)(proto[(size_t)i * s->num_phases + sub]
                  * s->num_phases));
   }
   free(proto);

   s->bias_mult  = (int64_t)(65536 * FLUSH_CORNER / output_rate);
   s->phase      = 0;
   s->pos        = 0;
   s->fill       = 0;
   s->ch[0].bias = 0;
   s->ch[1].bias = 0;
   s->early_fill = 0;
   s->extra_tail = 0;
   memset(s->early_extra, 0, sizeof(s->early_extra));
   settle_psg(s);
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

static INLINE int16_t finish_sample(channel_t *ch, int32_t sample,
      int64_t bias_mult)
{
   int32_t v;
   ch->bias += (((int64_t)sample * 65536 - ch->bias) * bias_mult) >> 16;
   v         = (int32_t)(sample - (ch->bias >> 16));
   v         = (v + ((v >> 31) & 255)) >> 8;
   if (v < -32768)
      v = -32768;
   else if (v > 32767)
      v = 32767;
   return (int16_t)v;
}

/* Puts out what the history is good for: in groups of four, and what is left
 * over only with the last block. */
static size_t resample(state_t *s, int last, int16_t *out, size_t max)
{
   int32_t left[4], right[4];
   const float *taps[4];
   uint32_t at[4];
   size_t done = 0;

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
         return done;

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
         out[done * 2]     = finish_sample(&s->ch[0], left[i], s->bias_mult);
         out[done * 2 + 1] = finish_sample(&s->ch[1], right[i], s->bias_mult);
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

/* With nothing going in, the filters soon come to rest, and stay at 0 or at
 * another level. Returns 0 if that is 0. */
static int filter_adpcm(state_t *s, int32_t *in, int32_t *out, unsigned count)
{
   unsigned i;
   int32_t level = s->adpcm_level;
   int64_t lp    = s->adpcm_lowpass;
   int64_t b     = s->adpcm_state[0];
   int64_t c     = s->adpcm_state[1];

   if (!s->pub.adpcm_live && b == c && ((c - lp) >> 2) == 0
         && c == level + (((int64_t)-62671 * c) >> 16)
               + (((int64_t)128143 * c) >> 16))
   {
      const int32_t rest = (int32_t)(lp >> 10);
      if (!rest)
         return 0;
      for (i = 0; i < count; i++)
         out[i] = rest;
      return 1;
   }

   for (i = 0; i < count; i++)
   {
      int64_t a = b;
      level     = (int32_t)((uint32_t)level + (uint32_t)in[i]);
      in[i]     = 0;
      b         = c;
      c         = level + (((int64_t)-62671 * a) >> 16)
         + (((int64_t)128143 * b) >> 16);
      lp       += (c - lp) >> 2;
      out[i]    = (int32_t)(lp >> 10);
   }

   s->adpcm_level    = level;
   s->adpcm_lowpass  = lp;
   s->adpcm_state[0] = b;
   s->adpcm_state[1] = c;
   return 1;
}

/* Adds up what the CD unit plays. Returns 0 if that is nothing. */
static int mix_cd(state_t *s, unsigned pos, unsigned count)
{
   unsigned i, ch;
   int any = s->pub.adpcm
      && filter_adpcm(s, s->pub.adpcm + pos, s->extra[0], count);

   if (any)
      memcpy(s->extra[1], s->extra[0], count * sizeof(int32_t));
   if (!s->pub.cdda_live)
      return any;

   for (ch = 0; ch < 2; ch++)
   {
      int32_t *in  = s->pub.cdda[ch] + pos;
      int32_t *out = s->extra[ch];
      if (any)
      {
         for (i = 0; i < count; i++)
            out[i] = (int32_t)((uint32_t)out[i] + (uint32_t)in[i]);
      }
      else
         memcpy(out, in, count * sizeof(int32_t));
      memset(in, 0, count * sizeof(int32_t));
   }
   return 1;
}

/* The first filter. Both outputs have room for a multiple of four. */
static void decimate(const state_t *s, float early[2][EARLY_TAPS + BLOCK],
      int32_t out[2][LOW_BLOCK], unsigned count)
{
   unsigned i, n;
   uint32_t at[4];
   const float *taps[4];

   for (n = 0; n < 4; n++)
      taps[n] = s->early_taps;

   for (i = 0; i < count; i += 4)
   {
      /* Any place will do for the ones that are not used */
      for (n = 0; n < 4; n++)
         at[n] = (i + n < count) ? (i + n) * DECIMATE : 0;
      mac_group(early[0], early[1], at, taps, EARLY_TAPS,
            out[0] + i, out[1] + i);
   }
}

static void drop_early(float early[2][EARLY_TAPS + BLOCK], unsigned used,
      unsigned kept)
{
   memmove(early[0], early[0] + used, kept * sizeof(float));
   memmove(early[1], early[1] + used, kept * sizeof(float));
}

/* Brings a block of ADPCM and CD audio down to the lower rate. Returns 0 if
 * there is none. */
static int decimate_cd(state_t *s, int32_t out[2][LOW_BLOCK], unsigned count,
      unsigned low, int any)
{
   unsigned i, ch;

   if (any)
      s->extra_tail = EARLY_TAPS;
   else if (s->extra_tail)
   {
      s->extra_tail = (s->extra_tail > count) ? s->extra_tail - count : 0;
      memset(s->extra, 0, sizeof(s->extra));
   }
   else
      return 0;

   for (ch = 0; ch < 2; ch++)
      for (i = 0; i < count; i++)
         s->early_extra[ch][s->early_fill + i] = (float)s->extra[ch][i];

   decimate(s, s->early_extra, out, low);

   if (s->extra_tail)
      drop_early(s->early_extra, low * DECIMATE,
            s->early_fill + count - low * DECIMATE);
   else
      memset(s->early_extra, 0, sizeof(s->early_extra));
   return 1;
}

/* Takes the highest and lowest frequencies off the PSG, and puts all of a block
 * in the history. Returns how much that is. */
static unsigned filter_block(state_t *s, const int32_t *psg, unsigned count,
      int any_cd)
{
   int32_t cd[2][LOW_BLOCK];
   unsigned i, ch;
   const unsigned fill = s->early_fill + count;
   const unsigned low  = (fill < EARLY_TAPS) ? 0
      : (fill - EARLY_TAPS) / DECIMATE + 1;

   any_cd              = decimate_cd(s, cd, count, low, any_cd);
   s->early_fill       = fill - low * DECIMATE;

   for (ch = 0; ch < 2; ch++)
   {
      float *out    = s->ch[ch].history + s->fill;
      int32_t level = s->ch[ch].level;
      int64_t lp    = s->ch[ch].lowpass;
      int64_t hp    = s->ch[ch].highpass;

      for (i = 0; i < low; i++)
      {
         int64_t d;
         int32_t v;

         level += psg[i * 2 + ch];

         /* In the audible range, this is a quarter of the difference for each
          * sample of the input. */
         d      = (int64_t)level * 1024 - lp;
         lp    += d - (d >> 3) - (d >> 6);
         hp    += (lp - hp) >> 11;
         v      = (int32_t)((lp - hp) >> 16);
         out[i] = (float)(any_cd ? v + cd[ch][i] : v);
      }

      s->ch[ch].level    = level;
      s->ch[ch].lowpass  = lp;
      s->ch[ch].highpass = hp;
   }

   s->fill += low;
   return low;
}

/* Everything before the end is clear, and what is past it comes first in the
 * next frame. */
static void next_frame(int32_t *buf, unsigned count)
{
   unsigned from = count > MIXER_OVERHANG ? count : MIXER_OVERHANG;
   memmove(buf, buf + count, MIXER_OVERHANG * sizeof(*buf));
   memset(buf + from, 0, (count + MIXER_OVERHANG - from) * sizeof(*buf));
}

static void next_frames(state_t *s, unsigned count)
{
   if (s->pub.adpcm_live)
   {
      next_frame(s->pub.adpcm, count);
      s->pub.adpcm_live--;
   }
   if (s->pub.cdda_live)
   {
      next_frame(s->pub.cdda[0], count);
      next_frame(s->pub.cdda[1], count);
      s->pub.cdda_live--;
   }
}

size_t mixer_run(mixer_t *mixer, unsigned count, int16_t *out, size_t max)
{
   unsigned pos, n;
   unsigned low = 0;
   size_t done  = 0;
   state_t *s   = (state_t*)mixer;

   if (!s->taps)
   {
      mixer_skip(mixer, count);
      return 0;
   }

   /* Before the very first output */
   for (n = 0; n < STEP_AHEAD * 2; n++)
   {
      s->ch[n & 1].level += s->pub.psg[n];
      s->pub.psg[n]       = 0;
   }

   for (pos = 0; pos < count; pos += n)
   {
      n        = count - pos < BLOCK ? count - pos : BLOCK;
      drop_used(s);
      low     += filter_block(s, s->pub.psg + (STEP_AHEAD + low) * 2, n,
            mix_cd(s, pos, n));
      done    += resample(s, pos + n == count, out + done * 2, max - done);
   }

   memset(s->pub.psg + low * 2, 0, STEP_AHEAD * 2 * sizeof(int32_t));
   memcpy(s->psg_tail, s->pub.psg + low * 2, sizeof(s->psg_tail));
   memset(s->pub.psg, 0, (low + LOW_TAIL) * 2 * sizeof(int32_t));
   memcpy(s->pub.psg, s->psg_tail, sizeof(s->psg_tail));
   s->pub.psg_from = s->early_fill * 2;

   next_frames(s, count);
   return done;
}

static int32_t take_changes(int32_t level, int32_t *in, unsigned count)
{
   unsigned i;
   uint32_t sum = 0;
   for (i = 0; i < count; i++)
      sum += (uint32_t)in[i];
   memset(in, 0, count * sizeof(*in));
   return (int32_t)((uint32_t)level + sum);
}

void mixer_skip(mixer_t *mixer, unsigned count)
{
   unsigned i;
   int32_t change[2]   = { 0, 0 };
   state_t *s          = (state_t*)mixer;
   int32_t *psg        = s->pub.psg;
   const int32_t *step = s->pub.step[s->pub.psg_from % MIXER_STEP_PHASES];

   /* All that changed comes with the start of the next frame, on top of what is
    * still to come from the last one that was heard */
   for (i = 0; i < LOW_SAMPLES * 2; i++)
      change[i & 1] += psg[i];
   for (i = 0; i < LOW_TAIL * 2; i++)
      change[i & 1] -= s->psg_tail[i];
   memset(psg, 0, LOW_SAMPLES * 2 * sizeof(int32_t));
   memcpy(psg, s->psg_tail, sizeof(s->psg_tail));

   psg += s->pub.psg_from / MIXER_STEP_PHASES * 2;
   for (i = 0; i < MIXER_STEP_SIZE * 2; i++)
      psg[i] += change[i & 1] / (1 << 14) * step[i];
   memcpy(s->psg_tail, s->pub.psg, sizeof(s->psg_tail));

   if (s->pub.adpcm_live)
      s->adpcm_level = take_changes(s->adpcm_level, s->pub.adpcm, count);
   if (s->pub.cdda_live)
   {
      memset(s->pub.cdda[0], 0, count * sizeof(int32_t));
      memset(s->pub.cdda[1], 0, count * sizeof(int32_t));
   }
   next_frames(s, count);
}
