#ifndef _PCE_PSG_H
#define _PCE_PSG_H

#include "../../mednafen-types.h"
#include "../../sound/mixer.h"
#include "../../state.h"

enum
{
   PSG_HUC6280 = 0,
   PSG_HUC6280A
};

void PSG_Init(mixer_t *mixer, int revision) MDFN_COLD;
void PSG_Power(int32_t timestamp) MDFN_COLD;
/* That of all, and in percent of that for each channel */
void PSG_SetVolume(double volume, const int *channels);

void PSG_Write(int32_t timestamp, uint8_t A, uint8_t V);
void PSG_Update(int32_t timestamp);
void PSG_ResetTS(int32_t ts_base);

int PSG_StateAction(StateMem *sm, int load, int data_only);

#endif
