#ifndef __MDFN_PCE_SYSCARD_H
#define __MDFN_PCE_SYSCARD_H

#include <stddef.h>

#include "../mednafen-types.h"
#include "../state.h"

/* A System Card 3 of our own, for when there is no file with a real one. */

/* Sets it up, and returns the 8 KiB that go where its ROM would be. They stay
 * there until the next call. */
const uint8_t *SysCard_Init(size_t *size) MDFN_COLD;

/* Before a power on. Nothing is left of what it was doing. */
void SysCard_Power(void);

int SysCard_StateAction(StateMem *sm, int load, int data_only);

#endif
