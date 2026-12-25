#ifndef __MDFN_PCE_PCECD_H
#define __MDFN_PCE_PCECD_H

#include <boolean.h>

#include "../mednafen-types.h"
#include "../sound/mixer.h"
#include "../state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
	double CDDA_Volume;
	double ADPCM_Volume;
	bool ADPCM_ExtraPrecision;
	unsigned int CD_Speed;
} PCECD_Settings;

void PCECD_Init(const PCECD_Settings *settings, void (*irqcb)(bool), double master_clock, mixer_t *sound) MDFN_COLD;
void PCECD_SetSettings(const PCECD_Settings *settings);

/* These give the number of cycles until the next CD event. */
int32_t PCECD_Power(uint32_t timestamp);
int32_t MDFN_FASTCALL PCECD_Run(uint32_t in_timestamp);
uint8_t MDFN_FASTCALL PCECD_Read(uint32_t timestamp, uint32_t A, int32_t *next_event);
int32_t MDFN_FASTCALL PCECD_Write(uint32_t timestamp, uint32_t A, uint8_t V) MDFN_WARN_UNUSED_RESULT;

void PCECD_ResetTS(uint32_t ts_base);
bool PCECD_IsBRAMEnabled(void);
int PCECD_StateAction(StateMem *sm, int load, int data_only);

#ifdef __cplusplus
}
#endif

#endif
