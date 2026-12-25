#ifndef __MDFN_SOUND_MIXER_H
#define __MDFN_SOUND_MIXER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Mixes the PSG, ADPCM and CD audio at a twelfth of the master clock, and
 * brings the sum down to the output rate. */

/* What a source adds to for the frame, by sample number & 0xffff, and as far
 * as MIXER_OVERHANG past the last one. The rest goes to the next frame. */
#define MIXER_OVERHANG 32
#define MIXER_SAMPLES  (65536 + MIXER_OVERHANG)

typedef struct
{
   int32_t *psg[2];     /* Changes of the level, left and right */
   int32_t *adpcm;      /* Changes of the level; NULL without a CD */
   int32_t *cdda[2];    /* The samples themselves; NULL without a CD */

   /* For who writes to these to set to MIXER_LIVE. A source is only looked at
    * while it is live, or still on its way out of the filters. */
   int adpcm_live;
   int cdda_live;
} mixer_t;

#define MIXER_LIVE 2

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

#ifdef __cplusplus
}
#endif

#endif
