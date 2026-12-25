#ifndef _MEDNAFEN_H
#define _MEDNAFEN_H

#include "mednafen-types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define _(String) (String)

#include "math_ops.h"
#include "git.h"

#ifdef _WIN32
#define strcasecmp _stricmp
#endif

#ifdef __cplusplus
template <typename T> 
static INLINE T min_T(T x, T y) 
{ 
	return (x < y) ? x : y; 
}

template <typename T> 
static INLINE T max_T(T x, T y) 
{ 
	return (x > y) ? x : y; 
}
#endif

#include "settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Power, and access to the CD */
extern unsigned int pce_led_state[2];

void MDFN_DispMessage(const char *format, ...);

void MDFN_MidSync(EmulateSpecStruct *espec);

#ifdef __cplusplus
}
#endif

#include "mednafen-endian.h"

#endif
