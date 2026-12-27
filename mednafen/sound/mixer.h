#ifndef __MDFN_SOUND_MIXER_H
#define __MDFN_SOUND_MIXER_H

#include <stddef.h>
#include <stdint.h>

#include <retro_inline.h>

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

/* Mixes the PSG, ADPCM and CD audio at a twelfth of the master clock.
 *
 * Nothing is ever at that rate, though. What comes in is put where it goes at
 * a 32nd of it, as a filter would that takes off all that is above the
 * audible range. For each part of a sample that something can come in at, there
 * is a row with what the filter makes of it.
 *
 * That rate is what comes out, unless another one is asked for. */
#define MIXER_DECIMATE  32

/* For a change of the level, these add up to 1 << 14 */
#define MIXER_CHANGE_ROW 24
#define MIXER_PSG_ROWS   (MIXER_DECIMATE * 2)
#define MIXER_ADPCM_ROWS (MIXER_DECIMATE * 64)

/* For a single sample. There is one more, as it goes in between two. */
#define MIXER_SAMPLE_ROW 24
#define MIXER_CDDA_SHIFT 12
#define MIXER_CDDA_ROWS  ((MIXER_DECIMATE << 16) >> MIXER_CDDA_SHIFT)

/* Only for the functions below */
typedef struct
{
   uint32_t from;       /* Where the frame starts, in samples */

   /* A source is only looked at while there is something in these */
   int32_t *psg;        /* Changes, each left and right */
   int32_t *adpcm;      /* Changes; NULL without a CD, as the next */
   float *cdda;         /* Each left and right */
   int adpcm_live;
   int cdda_live;

   int32_t psg_rows[MIXER_PSG_ROWS][MIXER_CHANGE_ROW * 2]; /* All twice */
   int16_t (*adpcm_rows)[MIXER_CHANGE_ROW];
   float (*cdda_rows)[MIXER_SAMPLE_ROW];
} mixer_t;

/* Changes the level of the PSG, at a time in half samples. The changes have to
 * fit in 16 bits. */
static INLINE void mixer_change_psg(mixer_t *mixer, uint32_t time,
      int32_t left, int32_t right)
{
   const uint32_t at  = (time & 0x1FFFF) + mixer->from * 2;
   const int32_t *row = mixer->psg_rows[at % MIXER_PSG_ROWS];
   int32_t *out       = mixer->psg + at / MIXER_PSG_ROWS * 2;
   unsigned i;
#if defined(MIXER_SSE2)
   const __m128i change = _mm_and_si128(_mm_set_epi32(right, left, right,
            left), _mm_set1_epi32(0xFFFF));

   for (i = 0; i < MIXER_CHANGE_ROW * 2; i += 4)
      _mm_storeu_si128((__m128i*)(out + i), _mm_add_epi32(
               _mm_loadu_si128((const __m128i*)(out + i)), _mm_madd_epi16(
                  _mm_loadu_si128((const __m128i*)(row + i)), change)));
#elif defined(MIXER_NEON64) || defined(MIXER_NEON32)
   const int32x4_t change = vsetq_lane_s32(right, vsetq_lane_s32(right,
            vdupq_n_s32(left), 1), 3);

   for (i = 0; i < MIXER_CHANGE_ROW * 2; i += 4)
      vst1q_s32(out + i, vmlaq_s32(vld1q_s32(out + i), vld1q_s32(row + i),
               change));
#else
   for (i = 0; i < MIXER_CHANGE_ROW * 2; i += 2)
   {
      out[i]     += row[i] * left;
      out[i + 1] += row[i] * right;
   }
#endif
}

/* Changes the level of ADPCM, at a time in samples with a fraction of 16 bits.
 * The change has to fit in 17 bits. */
static INLINE void mixer_change_adpcm(mixer_t *mixer, uint32_t time,
      int32_t change)
{
   const uint32_t at  = (time >> 10) + mixer->from * 64;
   const int16_t *row = mixer->adpcm_rows[at % MIXER_ADPCM_ROWS];
   int32_t *out       = mixer->adpcm + at / MIXER_ADPCM_ROWS;
   unsigned i;

   for (i = 0; i < MIXER_CHANGE_ROW; i++)
      out[i]         += row[i] * change;
   mixer->adpcm_live  = 1;
}

/* Adds a sample of CD audio, at the same kind of time */
static INLINE void mixer_add_cdda(mixer_t *mixer, uint32_t time, int32_t left,
      int32_t right)
{
   const uint32_t at   = (time >> 16) + mixer->from;
   const uint32_t part = (at % MIXER_DECIMATE) << 16 | (time & 0xFFFF);
   const float *row    = mixer->cdda_rows[part >> MIXER_CDDA_SHIFT];
   float *out          = mixer->cdda + at / MIXER_DECIMATE * 2;
   const float next    = (float)(part & ((1 << MIXER_CDDA_SHIFT) - 1))
      * (1.0f / (1 << MIXER_CDDA_SHIFT));
   unsigned i;
#if defined(MIXER_SSE2)
   const __m128 n      = _mm_set1_ps(next);
   const __m128 sample = _mm_cvtepi32_ps(_mm_set_epi32(right, left, right,
            left));

   for (i = 0; i < MIXER_SAMPLE_ROW; i += 4)
   {
      const __m128 a   = _mm_loadu_ps(row + i);
      const __m128 b   = _mm_loadu_ps(row + MIXER_SAMPLE_ROW + i);
      const __m128 c   = _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), n));

      _mm_storeu_ps(out + i * 2, _mm_add_ps(_mm_loadu_ps(out + i * 2),
               _mm_mul_ps(_mm_unpacklo_ps(c, c), sample)));
      _mm_storeu_ps(out + i * 2 + 4, _mm_add_ps(_mm_loadu_ps(out + i * 2 + 4),
               _mm_mul_ps(_mm_unpackhi_ps(c, c), sample)));
   }
#elif defined(MIXER_NEON64) || defined(MIXER_NEON32)
   const float32x2_t sample = vcvt_f32_s32(vset_lane_s32(right,
            vdup_n_s32(left), 1));

   for (i = 0; i < MIXER_SAMPLE_ROW; i += 4)
   {
      const float32x4_t a = vld1q_f32(row + i);
      const float32x4_t b = vld1q_f32(row + MIXER_SAMPLE_ROW + i);
      const float32x4_t c = vmlaq_n_f32(a, vsubq_f32(b, a), next);
      float32x4x2_t o     = vld2q_f32(out + i * 2);

      o.val[0]            = vmlaq_lane_f32(o.val[0], c, sample, 0);
      o.val[1]            = vmlaq_lane_f32(o.val[1], c, sample, 1);
      vst2q_f32(out + i * 2, o);
   }
#else
   for (i = 0; i < MIXER_SAMPLE_ROW; i++)
   {
      const float c   = row[i] + (row[MIXER_SAMPLE_ROW + i] - row[i]) * next;
      out[i * 2]     += c * (float)left;
      out[i * 2 + 1] += c * (float)right;
   }
#endif
   mixer->cdda_live   = 1;
}

/* The same as that for two samples, at times[0] and then times[1], which are
 * less than MIXER_DECIMATE samples apart */
static INLINE void mixer_add_cdda_pair(mixer_t *mixer, const uint32_t *times,
      int32_t left, int32_t right, int32_t next_left, int32_t next_right)
{
#if defined(MIXER_SSE2) || defined(MIXER_NEON64) || defined(MIXER_NEON32)
   enum { LOW = (1 << MIXER_CDDA_SHIFT) - 1 };
   const uint32_t at0   = (times[0] >> 16) + mixer->from;
   const uint32_t at1   = (times[1] >> 16) + mixer->from;
   const uint32_t part0 = (at0 % MIXER_DECIMATE) << 16 | (times[0] & 0xFFFF);
   const uint32_t part1 = (at1 % MIXER_DECIMATE) << 16 | (times[1] & 0xFFFF);
   const float *row0    = mixer->cdda_rows[part0 >> MIXER_CDDA_SHIFT];
   const float *row1    = mixer->cdda_rows[part1 >> MIXER_CDDA_SHIFT];
   float *out           = mixer->cdda + at0 / MIXER_DECIMATE * 2;
   const int later      = at1 / MIXER_DECIMATE != at0 / MIXER_DECIMATE;
   unsigned i;

   /* The second one can start a sample later at the lower rate. The rows end
    * with enough zeros for that. */
#if defined(MIXER_SSE2)
   {
      const __m128 n0      = _mm_set1_ps((float)(part0 & LOW)
            * (1.0f / (1 << MIXER_CDDA_SHIFT)));
      const __m128 n1      = _mm_set1_ps((float)(part1 & LOW)
            * (1.0f / (1 << MIXER_CDDA_SHIFT)));
      const __m128 both    = _mm_cvtepi32_ps(_mm_set_epi32(next_right,
               next_left, right, left));
      const __m128 sample0 = _mm_movelh_ps(both, both);
      const __m128 sample1 = _mm_movehl_ps(both, both);
      __m128 a1            = _mm_loadu_ps(row1);
      __m128 b1            = _mm_loadu_ps(row1 + MIXER_SAMPLE_ROW);

      if (later)
      {
         a1 = _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(a1), 4));
         b1 = _mm_castsi128_ps(_mm_slli_si128(_mm_castps_si128(b1), 4));
         row1--;
      }

      for (i = 0; ; )
      {
         const __m128 a0 = _mm_loadu_ps(row0 + i);
         const __m128 b0 = _mm_loadu_ps(row0 + MIXER_SAMPLE_ROW + i);
         const __m128 c0 = _mm_add_ps(a0, _mm_mul_ps(_mm_sub_ps(b0, a0), n0));
         const __m128 c1 = _mm_add_ps(a1, _mm_mul_ps(_mm_sub_ps(b1, a1), n1));

         _mm_storeu_ps(out, _mm_add_ps(_mm_add_ps(_mm_loadu_ps(out),
                     _mm_mul_ps(_mm_unpacklo_ps(c0, c0), sample0)),
                  _mm_mul_ps(_mm_unpacklo_ps(c1, c1), sample1)));
         _mm_storeu_ps(out + 4, _mm_add_ps(_mm_add_ps(_mm_loadu_ps(out + 4),
                     _mm_mul_ps(_mm_unpackhi_ps(c0, c0), sample0)),
                  _mm_mul_ps(_mm_unpackhi_ps(c1, c1), sample1)));
         out += 8;
         i   += 4;
         if (i == MIXER_SAMPLE_ROW)
            break;
         a1   = _mm_loadu_ps(row1 + i);
         b1   = _mm_loadu_ps(row1 + MIXER_SAMPLE_ROW + i);
      }
   }
#else
   {
      const float n0       = (float)(part0 & LOW)
         * (1.0f / (1 << MIXER_CDDA_SHIFT));
      const float n1       = (float)(part1 & LOW)
         * (1.0f / (1 << MIXER_CDDA_SHIFT));
      const float32x2_t sample0 = vcvt_f32_s32(vset_lane_s32(right,
               vdup_n_s32(left), 1));
      const float32x2_t sample1 = vcvt_f32_s32(vset_lane_s32(next_right,
               vdup_n_s32(next_left), 1));
      float32x4_t a1       = vld1q_f32(row1);
      float32x4_t b1       = vld1q_f32(row1 + MIXER_SAMPLE_ROW);

      if (later)
      {
         a1 = vextq_f32(vdupq_n_f32(0), a1, 3);
         b1 = vextq_f32(vdupq_n_f32(0), b1, 3);
         row1--;
      }

      for (i = 0; ; )
      {
         const float32x4_t a0 = vld1q_f32(row0 + i);
         const float32x4_t b0 = vld1q_f32(row0 + MIXER_SAMPLE_ROW + i);
         const float32x4_t c0 = vmlaq_n_f32(a0, vsubq_f32(b0, a0), n0);
         const float32x4_t c1 = vmlaq_n_f32(a1, vsubq_f32(b1, a1), n1);
         float32x4x2_t o      = vld2q_f32(out);

         o.val[0]             = vmlaq_lane_f32(o.val[0], c0, sample0, 0);
         o.val[1]             = vmlaq_lane_f32(o.val[1], c0, sample0, 1);
         o.val[0]             = vmlaq_lane_f32(o.val[0], c1, sample1, 0);
         o.val[1]             = vmlaq_lane_f32(o.val[1], c1, sample1, 1);
         vst2q_f32(out, o);
         out += 8;
         i   += 4;
         if (i == MIXER_SAMPLE_ROW)
            break;
         a1   = vld1q_f32(row1 + i);
         b1   = vld1q_f32(row1 + MIXER_SAMPLE_ROW + i);
      }
   }
#endif
   mixer->cdda_live   = 1;
#else
   mixer_add_cdda(mixer, times[0], left, right);
   mixer_add_cdda(mixer, times[1], next_left, next_right);
#endif
}

mixer_t *mixer_new(int with_cd);

void mixer_free(mixer_t *mixer);

/* With an output rate of 0, that is a 32nd of the input rate, and nothing is
 * resampled. Else the quality of that goes from 0 to 5. Starts from silence.
 * Returns 0 if out of memory. */
int mixer_set_rate(mixer_t *mixer, double input_rate, double output_rate,
      int quality);

/* Ends a frame of count samples, and writes interleaved 16-bit stereo.
 * Returns how many, at most max. */
size_t mixer_run(mixer_t *mixer, unsigned count, int16_t *out, size_t max);

/* Ends a frame of count samples that nobody will hear. The next one goes on
 * from what was last put out, as if this had not been there, but at the level
 * it leaves. */
void mixer_skip(mixer_t *mixer, unsigned count);

#endif
