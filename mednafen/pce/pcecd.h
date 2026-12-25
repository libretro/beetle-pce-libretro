#ifndef __MDFN_PCE_PCECD_H
#define __MDFN_PCE_PCECD_H

typedef struct
{
	double CDDA_Volume;
	double ADPCM_Volume;
	bool ADPCM_ExtraPrecision;
	unsigned int CD_Speed;
} PCECD_Settings;



int32 MDFN_FASTCALL PCECD_Run(uint32 in_timestamp);
void PCECD_ResetTS(uint32 ts_base = 0);
void PCECD_ProcessADPCMBuffer(const uint32 rsc);

void PCECD_Init(const PCECD_Settings *settings, void (*irqcb)(bool), double master_clock, int32* adbuf, int32* hrbuf_l, int32* hrbuf_r) MDFN_COLD;
bool PCECD_SetSettings(const PCECD_Settings *settings);

void PCECD_Close() MDFN_COLD;

// Returns number of cycles until next CD event.
int32 PCECD_Power(uint32 timestamp);

uint8 MDFN_FASTCALL PCECD_Read(uint32 timestamp, uint32, int32 &next_event, const bool PeekMode = false);
int32 MDFN_FASTCALL PCECD_Write(uint32 timestamp, uint32, uint8 data) MDFN_WARN_UNUSED_RESULT;

bool PCECD_IsBRAMEnabled();

int PCECD_StateAction(StateMem *sm, const unsigned load, const bool data_only);


void StuffSubchannel(uint8 meow, int subindex);

#endif

