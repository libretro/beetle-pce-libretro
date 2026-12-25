#ifndef __MDFN_PCE_ARCADE_CARD_H
#define __MDFN_PCE_ARCADE_CARD_H

#include <stddef.h>

#include "../../mednafen-types.h"
#include "../../state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 2 MiB, NULL without the card */
extern uint8_t *ACRAM;

/* Returns 0 if out of memory */
int ArcadeCard_Init(void);
void ArcadeCard_Free(void);

void ArcadeCard_Power(void);
int ArcadeCard_StateAction(StateMem *sm, int load, int data_only);

/* How much larger the state gets when the RAM is first used */
size_t ArcadeCard_StateGrowth(void);

/* $1A00 to $1BFF of the I/O page */
uint8_t ArcadeCard_Read(uint32_t A);
void ArcadeCard_Write(uint32_t A, uint8_t V);

/* Banks $40 to $43, which are the data of a port each */
uint8_t MDFN_FASTCALL ArcadeCard_PhysRead(uint32_t A);
void MDFN_FASTCALL ArcadeCard_PhysWrite(uint32_t A, uint8_t V);

#ifdef __cplusplus
}
#endif

#endif
