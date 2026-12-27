#ifndef __MDFN_PCE_SYSCARD_GFX_H
#define __MDFN_PCE_SYSCARD_GFX_H

#include "../mednafen-types.h"

/* The graphics driver of the built-in system card, GRP_BIOS */

/* A function by its number in _DH. Returns how many cycles that takes. */
uint32_t SysCardGfx_Call(unsigned function, int *carry);

#endif
