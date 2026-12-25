#ifndef __MDFN_OKIADPCM_H
#define __MDFN_OKIADPCM_H

#include <stdint.h>

#include <retro_inline.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
   uint32_t sample;     /* 12 bits */
   uint32_t step;       /* 0 to 48 */
} okiadpcm_t;

extern const int16_t okiadpcm_deltas[49][16];
extern const int8_t okiadpcm_steps[8];

/* Returns all 12 bits; the DAC of a MSM5205 only has the upper 10 */
static INLINE uint32_t okiadpcm_decode(okiadpcm_t *oki, unsigned nibble)
{
   int step    = (int)oki->step + okiadpcm_steps[nibble & 7];

   oki->sample = (oki->sample + okiadpcm_deltas[oki->step][nibble]) & 0xFFF;
   oki->step   = (step < 0) ? 0 : (step > 48) ? 48 : step;

   return oki->sample;
}

#ifdef __cplusplus
}
#endif

#endif
