#ifndef __MDFN_PCE_HUC_H
#define __MDFN_PCE_HUC_H

#include <stddef.h>

typedef enum
{
	SYSCARD_NONE = 0,
	SYSCARD_1,
	SYSCARD_2,
	SYSCARD_3,
	SYSCARD_ARCADE		// 3.0 + extras
} SysCardType;

struct MDFNFILE;

// "file" is what "data" was read from, or NULL. HuC_Load() takes it over.
// Without one, "persistent" says that "data" outlives the game.
uint32 HuC_Load(const uint8_t *data, size_t size, struct MDFNFILE *file, bool persistent, bool DisableBRAM = false, SysCardType syscard = SYSCARD_NONE) MDFN_COLD;
void HuC_Kill(void) MDFN_COLD;

void HuC_Update(int32 timestamp);
void HuC_ResetTS(int32 ts_base);

int HuC_StateAction(StateMem *sm, const unsigned load, const bool data_only);

// How much larger the state can get than it is now
size_t HuC_StateGrowth(void);

void HuC_Power(void);

// What the game keeps when it is switched off
uint8 *HuC_GetBatteryRAM(size_t *size);

DECLFR(PCE_ACRead);
DECLFW(PCE_ACWrite);

extern bool PCE_IsCD;
extern bool IsPopulous;
extern bool IsTsushin;

extern uint8 *TsushinRAM;
extern uint8 *PopRAM;
extern uint8 SaveRAM[2048];
extern uint8 *CDRAM;		// 64KB, NULL without a CD
extern uint8 *SysCardRAM;	// 192KB, NULL if the system card has none

#endif
