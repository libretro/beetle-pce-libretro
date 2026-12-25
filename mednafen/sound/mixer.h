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

/* Mixes the PSG, ADPCM and CD audio at a twelfth of the master clock, and
 * brings the sum down to the output rate. */

/* What the CD unit adds to for the frame, by sample number & 0xffff, and as
 * far as MIXER_OVERHANG past the last one. The rest goes to the next frame. */
#define MIXER_OVERHANG 32
#define MIXER_SAMPLES  (65536 + MIXER_OVERHANG)

/* What a change of the PSG's level leads to at an eighth of that rate, where
 * all that is above the audible range is gone. It adds up to 1 << 14. */
#define MIXER_STEP_PHASES 16
#define MIXER_STEP_SIZE   10

typedef struct
{
   /* Changes of the PSG's level at the lower rate, each left and right. Only
    * for mixer_change(). */
   int32_t *psg;
   uint32_t psg_from;   /* Where the frame starts, in half samples */
   int32_t step[MIXER_STEP_PHASES][MIXER_STEP_SIZE * 2];

   int32_t *adpcm;      /* Changes of the level; NULL without a CD */
   int32_t *cdda[2];    /* The samples themselves; NULL without a CD */

   /* For who writes to these to set to MIXER_LIVE. A source is only looked at
    * while it is live, or still on its way out of the filters. */
   int adpcm_live;
   int cdda_live;
} mixer_t;

#define MIXER_LIVE 2

/* Changes the level of the PSG, at a time in half samples. The changes have to
 * fit in 16 bits. */
static INLINE void mixer_change(mixer_t *mixer, uint32_t time, int32_t left,
      int32_t right)
{
   const uint32_t at   = (time & 0x1FFFF) + mixer->psg_from;
   const int32_t *step = mixer->step[at % MIXER_STEP_PHASES];
   int32_t *out        = mixer->psg + at / MIXER_STEP_PHASES * 2;
   unsigned i;
#if defined(MIXER_SSE2)
   const __m128i change = _mm_and_si128(_mm_set_epi32(right, left, right,
            left), _mm_set1_epi32(0xFFFF));

   for (i = 0; i < MIXER_STEP_SIZE * 2; i += 4)
      _mm_storeu_si128((__m128i*)(out + i), _mm_add_epi32(
               _mm_loadu_si128((const __m128i*)(out + i)), _mm_madd_epi16(
                  _mm_loadu_si128((const __m128i*)(step + i)), change)));
#elif defined(MIXER_NEON64) || defined(MIXER_NEON32)
   const int32x4_t change = vsetq_lane_s32(right, vsetq_lane_s32(right,
            vdupq_n_s32(left), 1), 3);

   for (i = 0; i < MIXER_STEP_SIZE * 2; i += 4)
      vst1q_s32(out + i, vmlaq_s32(vld1q_s32(out + i), vld1q_s32(step + i),
               change));
#else
   for (i = 0; i < MIXER_STEP_SIZE * 2; i += 2)
   {
      out[i]     += step[i] * left;
      out[i + 1] += step[i] * right;
   }
#endif
}

mixer_t *mixer_new(int with_cd);

void mixer_free(mixer_t *mixer);

/* Quality goes from 0 to 5. Starts from silence. Returns 0 if out of memory. */
int mixer_set_rate(mixer_t *mixer, double input_rate, double output_rate,
      int quality);

/* Ends a frame of count samples, and writes interleaved 16-bit stereo.
 * Returns how many, at most max. */
size_t mixer_run(mixer_t *mixer, unsigned count, int16_t *out, size_t max);

/* Ends a frame that nobody will hear. The next one goes on from what was last
 * put out, as if this had not been there, but at the level it leaves. */
void mixer_skip(mixer_t *mixer, unsigned count);

#endif
