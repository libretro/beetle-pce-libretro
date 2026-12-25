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

#include <retro_inline.h>

#include "mixer.h"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define MIXER_SSE2
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#define MIXER_NEON64
#include <arm_neon.h>
#elif defined(__ARM_NEON__)
#define MIXER_NEON32
#include <arm_neon.h>
#endif

#ifdef __FAST_MATH__
#error "mixer.c does not work with unsafe math optimizations"
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Input samples that are filtered at a time, a multiple of 4 */
#define BLOCK 1024

/* Blocks that go in the history before what is used up is dropped */
#define HISTORY_BLOCKS 4

/* Eight sums at once, where there are registers for them */
#if defined(MIXER_NEON64) || (defined(MIXER_SSE2) && (defined(__x86_64__) || defined(_M_X64)))
#define MIXER_WIDE
#endif

/* The loops keep four running sums, whatever the instruction set, so they all
 * add up in the same order. This one takes 16 at a time and has 16. */
#ifdef MIXER_NEON32
#define TAPS_ALIGN 16
#else
#define TAPS_ALIGN 4
#endif

#define FLUSH_CORNER 20.0        /* Hz, of the bias removal */
#define RATE_ERROR   0.0000009
#define RATE_CLAMP   48000.0

typedef struct
{
   int64_t lowpass;              /* 48.16 */
   int64_t highpass;
   int64_t bias;                 /* After the resampler */
   int32_t level;
   float  *history;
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

   int32_t extra[2][BLOCK];      /* ADPCM and CD audio, mixed */
} state_t;

mixer_t *mixer_new(int with_cd)
{
   int32_t *mem;
   state_t *s = (state_t*)calloc(1, sizeof(*s));

   if (!s)
      return NULL;

   if (!(mem = (int32_t*)calloc((with_cd ? 5 : 2) * MIXER_SAMPLES,
               sizeof(*mem))))
   {
      free(s);
      return NULL;
   }

   s->pub.psg[0]     = mem;
   s->pub.psg[1]     = mem + MIXER_SAMPLES;
   if (with_cd)
   {
      s->pub.adpcm   = mem + 2 * MIXER_SAMPLES;
      s->pub.cdda[0] = mem + 3 * MIXER_SAMPLES;
      s->pub.cdda[1] = mem + 4 * MIXER_SAMPLES;
   }
   return &s->pub;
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
   free(s->pub.psg[0]);
   free(s);
}

/* Filter design */

static void kaiser_window(double *io, int count, double beta)
{
   double i;
   double rescale  = 0;
   double *end     = io + count;
   double beta2    = beta * beta * (double)-0.25;
   double to_fract = beta2 / ((double)count * count);

   for (i = 0; io < end; io++, i += 1)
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

      if (!i)
         rescale = 1 / k;        /* Otherwise values get large */
      *io *= k * rescale;
   }
}

/* The size is even */
static void windowed_sinc(double *out, int size, double cutoff, double beta)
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

   kaiser_window(mid, half, beta);

   for (i = 0; i < half; i++)
      out[i] = mid[half - 1 - i];

   for (i = 0; i < size; i++)
      sum += out[i];
   scale = 1.0 / sum;
   for (i = 0; i < size; i++)
      out[i] *= scale;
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
   double cutoff, bandwidth, transition, obw;
   uint32_t i, phase, advance;
   uint32_t last    = 0;
   double findo     = 0;
   double *proto    = NULL;
   state_t *s       = (state_t*)mixer;
   double ratio     = input_rate / output_rate;
   double low_rate  = min_double(input_rate, output_rate);

   if (quality < 0 || quality > 5)
      quality = 3;
   obw = table[quality].obw;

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
      + HISTORY_BLOCKS * BLOCK;

   s->step          = (uint32_t*)malloc(s->num_phases * sizeof(*s->step));
   s->taps_mem      = malloc((size_t)s->num_taps * s->num_phases
         * sizeof(float) + 64);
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
   s->taps          = (float*)(((uintptr_t)s->taps_mem + 63)
         & ~(uintptr_t)63);

   for (i = 0; i < s->num_phases; i++)
   {
      uint32_t index = (uint32_t)((uint64_t)i * advance / s->num_phases);
      s->step[i]     = index - last;
      last           = index;
   }
   s->step[0] = advance - last;

   windowed_sinc(proto, (int)(s->num_taps * s->num_phases),
         cutoff / s->num_phases, table[quality].beta);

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

   for (; count; count -= 16, taps += 16, wave += 16)
   {
      a0  = vmlaq_f32(a0, vld1q_f32(taps +  0), vld1q_f32(wave +  0));
      a1  = vmlaq_f32(a1, vld1q_f32(taps +  4), vld1q_f32(wave +  4));
      a2  = vmlaq_f32(a2, vld1q_f32(taps +  8), vld1q_f32(wave +  8));
      a3  = vmlaq_f32(a3, vld1q_f32(taps + 12), vld1q_f32(wave + 12));
   }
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
static void mac_group(const state_t *s, const uint32_t *pos,
      const float *const *taps, int32_t *left, int32_t *right)
{
   const uint32_t count = s->num_taps;
   const float *l       = s->ch[0].history;
   const float *r       = s->ch[1].history;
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
      mac_group(s, at, taps, left, right);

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

   if (s->fill + BLOCK <= s->history_size)
      return;
   /* Only if the caller has no room for the output */
   if (kept + BLOCK > s->history_size)
   {
      kept   = s->history_size - BLOCK;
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

#ifndef MIXER_SSE2
static void filter_channel(channel_t *ch, int32_t *in, const int32_t *extra,
      float *out, unsigned count)
{
   unsigned i;
   int32_t level = ch->level;
   int64_t lp    = ch->lowpass;
   int64_t hp    = ch->highpass;

#define FILTER(mix) \
   for (i = 0; i < count; i++) \
   { \
      int32_t v; \
      level   = (int32_t)((uint32_t)level + (uint32_t)in[i]); \
      in[i]   = 0; \
      lp     += ((int64_t)(level >> 3) * 65536 - lp) >> 2; \
      v       = (int32_t)(lp >> 16); \
      hp     += ((int64_t)v * 65536 - hp) >> 14; \
      out[i]  = (float)(int32_t)((uint32_t)v - (uint32_t)(hp >> 16) + (mix)); \
   }
   if (extra)
   {
      FILTER((uint32_t)extra[i])
   }
   else
   {
      FILTER(0)
   }
#undef FILTER

   ch->level    = level;
   ch->lowpass  = lp;
   ch->highpass = hp;
}
#endif

/* Turns changes of the level into the level, takes off the highest and lowest
 * frequencies, and clears what it has read. */
static void filter_block(state_t *s, unsigned pos, unsigned count, int extra)
{
   int32_t *in0 = s->pub.psg[0] + pos;
   int32_t *in1 = s->pub.psg[1] + pos;
   float *out0  = s->ch[0].history + s->fill;
   float *out1  = s->ch[1].history + s->fill;

#ifdef MIXER_SSE2
   /* Both channels side by side. There is no arithmetic shift of 64 bits, so
    * the filters are kept with 2^47 less than their value. The difference with
    * an input that has 2^47 more is then never below 0, and the shift can be
    * a logical one, which leaves 2^48 >> n to take off. */
#define BIAS ((int64_t)1 << 47)
#define PAIR(a, b) _mm_set_epi32((int)((uint64_t)(b) >> 32), (int)(uint32_t)(b), \
      (int)((uint64_t)(a) >> 32), (int)(uint32_t)(a))
#define SAME(a)    PAIR(a, a)
#define STEP(x, v) do { \
   lp = _mm_add_epi64(_mm_sub_epi64(lp, lp_off), \
         _mm_srli_epi64(_mm_sub_epi64(x, lp), 2)); \
   hp = _mm_add_epi64(_mm_sub_epi64(hp, hp_off), \
         _mm_srli_epi64(_mm_sub_epi64(_mm_and_si128(lp, whole), hp), 14)); \
   v  = _mm_sub_epi32(_mm_srli_epi64(lp, 16), _mm_srli_epi64(hp, 16)); \
} while (0)
   unsigned i;
   const __m128i zero   = _mm_setzero_si128();
   const __m128i sign   = _mm_set1_epi32((int)0x80000000u);
   const __m128i whole  = SAME((int64_t)0x0000ffffffff0000);
   const __m128i lp_off = SAME((int64_t)1 << 46);
   const __m128i hp_off = SAME((int64_t)1 << 34);
   __m128i level        = _mm_set_epi32(s->ch[1].level, s->ch[0].level,
         s->ch[1].level, s->ch[0].level);
   __m128i lp           = PAIR(s->ch[0].lowpass - BIAS,
         s->ch[1].lowpass - BIAS);
   __m128i hp           = PAIR(s->ch[0].highpass - BIAS,
         s->ch[1].highpass - BIAS);
   int64_t end[2];

   for (i = 0; i + 4 <= count; i += 4)
   {
      __m128i a, b, x0, x1, x2, x3, v0, v1, v2, v3, l, r;
      __m128i d0 = _mm_loadu_si128((const __m128i*)(in0 + i));
      __m128i d1 = _mm_loadu_si128((const __m128i*)(in1 + i));
      _mm_storeu_si128((__m128i*)(in0 + i), zero);
      _mm_storeu_si128((__m128i*)(in1 + i), zero);

      /* L0 R0 L1 R1, L2 R2 L3 R3 */
      a     = _mm_unpacklo_epi32(d0, d1);
      b     = _mm_unpackhi_epi32(d0, d1);
      a     = _mm_add_epi32(a, _mm_slli_si128(a, 8));
      b     = _mm_add_epi32(b, _mm_slli_si128(b, 8));
      a     = _mm_add_epi32(a, level);
      b     = _mm_add_epi32(b, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 2, 3, 2)));
      level = _mm_shuffle_epi32(b, _MM_SHUFFLE(3, 2, 3, 2));

      /* Without a sign, that is with 2^31 more, and times 65536 */
      a     = _mm_xor_si128(_mm_srai_epi32(a, 3), sign);
      b     = _mm_xor_si128(_mm_srai_epi32(b, 3), sign);
      x0    = _mm_slli_epi64(_mm_unpacklo_epi32(a, zero), 16);
      x1    = _mm_slli_epi64(_mm_unpackhi_epi32(a, zero), 16);
      x2    = _mm_slli_epi64(_mm_unpacklo_epi32(b, zero), 16);
      x3    = _mm_slli_epi64(_mm_unpackhi_epi32(b, zero), 16);

      STEP(x0, v0);
      STEP(x1, v1);
      STEP(x2, v2);
      STEP(x3, v3);

      a     = _mm_unpacklo_epi32(v0, v1);          /* L0 L1 -- -- */
      b     = _mm_unpacklo_epi32(v2, v3);
      l     = _mm_unpacklo_epi64(a, b);
      a     = _mm_unpackhi_epi32(v0, v1);
      b     = _mm_unpackhi_epi32(v2, v3);
      r     = _mm_unpacklo_epi64(a, b);
      if (extra)
      {
         l  = _mm_add_epi32(l, _mm_loadu_si128(
                  (const __m128i*)(s->extra[0] + i)));
         r  = _mm_add_epi32(r, _mm_loadu_si128(
                  (const __m128i*)(s->extra[1] + i)));
      }
      _mm_storeu_ps(out0 + i, _mm_cvtepi32_ps(l));
      _mm_storeu_ps(out1 + i, _mm_cvtepi32_ps(r));
   }

   /* At the end of a frame */
   for (; i < count; i++)
   {
      __m128i x, v;
      level   = _mm_add_epi32(level, _mm_unpacklo_epi32(
               _mm_cvtsi32_si128(in0[i]), _mm_cvtsi32_si128(in1[i])));
      in0[i]  = 0;
      in1[i]  = 0;
      x       = _mm_xor_si128(_mm_srai_epi32(level, 3), sign);
      x       = _mm_slli_epi64(_mm_unpacklo_epi32(x, zero), 16);
      STEP(x, v);
      if (extra)
         v    = _mm_add_epi32(v, _mm_unpacklo_epi64(
                  _mm_cvtsi32_si128(s->extra[0][i]),
                  _mm_cvtsi32_si128(s->extra[1][i])));
      out0[i] = (float)_mm_cvtsi128_si32(v);
      out1[i] = (float)_mm_cvtsi128_si32(_mm_unpackhi_epi64(v, v));
   }

   s->ch[0].level    = _mm_cvtsi128_si32(level);
   s->ch[1].level    = _mm_cvtsi128_si32(_mm_srli_si128(level, 4));
   _mm_storeu_si128((__m128i*)end, lp);
   s->ch[0].lowpass  = end[0] + BIAS;
   s->ch[1].lowpass  = end[1] + BIAS;
   _mm_storeu_si128((__m128i*)end, hp);
   s->ch[0].highpass = end[0] + BIAS;
   s->ch[1].highpass = end[1] + BIAS;
#undef BIAS
#undef PAIR
#undef SAME
#undef STEP
#else
   filter_channel(&s->ch[0], in0, extra ? s->extra[0] : NULL, out0, count);
   filter_channel(&s->ch[1], in1, extra ? s->extra[1] : NULL, out1, count);
#endif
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
   next_frame(s->pub.psg[0], count);
   next_frame(s->pub.psg[1], count);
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
   size_t done = 0;
   state_t *s  = (state_t*)mixer;

   if (!s->taps)
   {
      mixer_skip(mixer, count);
      return 0;
   }

   for (pos = 0; pos < count; pos += n)
   {
      n        = count - pos < BLOCK ? count - pos : BLOCK;
      drop_used(s);
      filter_block(s, pos, n, mix_cd(s, pos, n));
      s->fill += n;
      done    += resample(s, pos + n == count, out + done * 2, max - done);
   }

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
   state_t *s     = (state_t*)mixer;
   s->ch[0].level = take_changes(s->ch[0].level, s->pub.psg[0], count);
   s->ch[1].level = take_changes(s->ch[1].level, s->pub.psg[1], count);
   if (s->pub.adpcm_live)
      s->adpcm_level = take_changes(s->adpcm_level, s->pub.adpcm, count);
   if (s->pub.cdda_live)
   {
      memset(s->pub.cdda[0], 0, count * sizeof(int32_t));
      memset(s->pub.cdda[1], 0, count * sizeof(int32_t));
   }
   next_frames(s, count);
}
