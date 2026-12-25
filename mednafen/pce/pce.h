#ifndef __MDFN_PCE_PCE_H
#define __MDFN_PCE_PCE_H

#include <stddef.h>

#include <mednafen/mednafen.h>
#include <mednafen/state.h>
#include <mednafen/cdrom/cd_image.h>

#define PCE_MASTER_CLOCK	21477272.727273
#define PCE_SOUND_RATE		44100

#define DECLFR(x) MDFN_FASTCALL uint8 x (uint32 A)
#define DECLFW(x) MDFN_FASTCALL void x (uint32 A, uint8 V)

#include "huc6280.h"


extern HuC6280 HuCPU;
extern uint8 BaseRAM[32768];

extern bool PCE_ACEnabled; // Arcade Card emulation enabled?
extern void PCE_Power(void);

extern MDFN_COLD int PCE_Load(const uint8_t *data, size_t size, struct MDFNFILE *file, bool persistent, const char *ext);
extern MDFN_COLD int PCE_LoadCD(cd_image_t *cd);

// Opens the tray, or closes it on a disc, or on none if NULL.  The disc stays the caller's, and has to outlast its stay.
void PCE_SetDisc(bool tray_open, cd_image_t *cd);

bool PCE_IsSGX(void);

// Call when cheats were set or cleared
void PCE_CheatsChanged(void);
extern MDFN_COLD void PCE_CloseGame(void);

extern void Emulate(EmulateSpecStruct *espec);
extern int StateAction(StateMem *sm, int load, int data_only);
extern void DoSimpleCommand(int cmd);
extern void SettingsChanged(void);

extern uint8 MemRead(uint32 addr);

#endif
