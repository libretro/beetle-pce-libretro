#ifndef __MDFN_PCE_PCE_H
#define __MDFN_PCE_PCE_H

#include <stddef.h>

#include "../mednafen.h"
#include "../state.h"
#include "../cdrom/cd_image.h"
#include "huc6280.h"

#define PCE_MASTER_CLOCK	21477272.727273

/* The one of the mixer, and the one it can resample to */
#define PCE_SOUND_RATE_NATIVE	(PCE_MASTER_CLOCK / 12 / 32)
#define PCE_SOUND_RATE_OTHER	44100.0
#define PCE_SOUND_RATE \
   (setting_pce_sound_resample ? PCE_SOUND_RATE_OTHER : PCE_SOUND_RATE_NATIVE)

extern uint8 BaseRAM[32768];

/* Without a slash at the end. Set by the driver code */
extern char retro_base_directory[];

extern bool PCE_ACEnabled;	/* Arcade Card emulation enabled? */
void PCE_Power(void);

MDFN_COLD int PCE_Load(const uint8_t *data, size_t size, struct MDFNFILE *file, bool persistent, const char *ext);
MDFN_COLD int PCE_LoadCD(cd_image_t *cd);

/* Opens the tray, or closes it on a disc, or on none if NULL. The disc stays
 * the caller's, and has to outlast its stay. */
void PCE_SetDisc(bool tray_open, cd_image_t *cd);

bool PCE_IsSGX(void);

/* Call when cheats were set or cleared */
void PCE_CheatsChanged(void);

/* For what a cartridge has in a bank now, or NULL if only its handler knows.
 * Follow it with HuC6280_Remapped(), or HuC6280_FlushMPRCache() while the CPU
 * does not run. */
void PCE_MapBank(unsigned bank, const uint8_t *data);
MDFN_COLD void PCE_CloseGame(void);

void Emulate(EmulateSpecStruct *espec);
void SettingsChanged(void);

#endif
