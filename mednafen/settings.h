#ifndef MDFN_SETTINGS_H
#define MDFN_SETTINGS_H

#include <stdint.h>

extern int setting_pce_arcadecard;
extern int setting_pce_initial_scanline;
extern int setting_pce_last_scanline;
extern int setting_pce_nospritelimit;
extern int setting_pce_overclocked;
extern int setting_pce_h_overscan;
extern int setting_pce_crop_h_overscan;
extern int setting_pce_max_width_352;     /* Or 0 */
extern int setting_pce_psgrevision;
extern int setting_pce_cddavolume;
extern int setting_pce_adpcmvolume;
extern int setting_pce_cdpsgvolume;
extern int setting_pce_adpcmextraprec;
extern int setting_pce_cdignoreerrors;
extern int setting_pce_channel_volume[6];
extern int setting_pce_resamp_quality;
extern int setting_pce_sound_resample;
extern int setting_pce_multitap;
extern int setting_pce_scaling;
extern uint32_t setting_pce_cdspeed;
extern const char *setting_pce_cdbios;
extern const char *setting_pce_gecdbios;

#endif
