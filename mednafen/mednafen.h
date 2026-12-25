#ifndef _MEDNAFEN_H
#define _MEDNAFEN_H

#include "mednafen-types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define _(String) (String)

#include "math_ops.h"
#include "git.h"

#include "settings.h"

/* Power, and access to the CD */
extern unsigned int pce_led_state[2];

void MDFN_DispMessage(const char *format, ...);

#include "mednafen-endian.h"

#endif
