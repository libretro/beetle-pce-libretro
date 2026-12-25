#ifndef __MDFN_PCE_HUC_H
#define __MDFN_PCE_HUC_H

#include <stddef.h>

#include "../mednafen-types.h"
#include "../state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
	SYSCARD_NONE = 0,
	SYSCARD_3,
	SYSCARD_ARCADE		/* 3.0 + extras */
} SysCardType;

struct MDFNFILE;

/* "file" is what "data" was read from, or NULL. HuC_Load() takes it over.
 * Without one, "persistent" says that "data" outlives the game. "crc" may be
 * NULL. Returns false if out of memory. */
bool HuC_Load(const uint8_t *data, size_t size, struct MDFNFILE *file, bool persistent, SysCardType syscard, uint32 *crc) MDFN_COLD;
void HuC_Kill(void) MDFN_COLD;

int HuC_StateAction(StateMem *sm, int load, int data_only);

/* How much larger the state can get than it is now */
size_t HuC_StateGrowth(void);

void HuC_Power(void);

/* What the game keeps when it is switched off */
uint8 *HuC_GetBatteryRAM(size_t *size);

extern bool PCE_IsCD;
extern bool IsPopulous;
extern bool IsTsushin;

extern uint8 *TsushinRAM;
extern uint8 *PopRAM;
extern uint8 SaveRAM[2048];
extern uint8 *CDRAM;		/* 64KB, NULL without a CD */
extern uint8 *SysCardRAM;	/* 192KB, NULL if the system card has none */

#ifdef __cplusplus
}
#endif

#endif
