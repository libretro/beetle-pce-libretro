#ifndef _PCE_PSG_H
#define _PCE_PSG_H

#include "../../mednafen-types.h"
#include "../../state.h"

#ifdef __cplusplus
extern "C" {
#endif

enum
{
   PSG_HUC6280 = 0,
   PSG_HUC6280A
};

/* Puts out changes of the level, at half of the PSG's clock */
void PSG_Init(int32_t *hr_l, int32_t *hr_r, int revision) MDFN_COLD;
void PSG_Power(int32_t timestamp) MDFN_COLD;
void PSG_SetVolume(double volume);

void PSG_Write(int32_t timestamp, uint8_t A, uint8_t V);
void PSG_Update(int32_t timestamp);
void PSG_ResetTS(int32_t ts_base);

int PSG_StateAction(StateMem *sm, int load, int data_only);

#ifdef __cplusplus
}
#endif

#endif
