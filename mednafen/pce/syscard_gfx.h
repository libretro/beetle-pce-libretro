#ifndef __MDFN_PCE_SYSCARD_GFX_H
#define __MDFN_PCE_SYSCARD_GFX_H

#include "../mednafen-types.h"

/* The graphics driver of the built-in system card, GRP_BIOS */

#define SYSCARDGFX_WORDS 0x4000  /* The size of the area */

/* Instead of a time: the area is to be cleared. */
#define SYSCARDGFX_CLEAR 0xFFFFFFFFU

/* A function by its number in _DH. Returns how many cycles that takes. */
uint32_t SysCardGfx_Call(unsigned function, int *carry);

uint32_t SysCardGfx_Area(void);

#endif
