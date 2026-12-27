#ifndef __MDFN_PCE_VCE_H
#define __MDFN_PCE_VCE_H

#include "../mednafen-types.h"
#include "../state.h"
#include "../video.h"

/* What the last frame had */
typedef struct
{
	uint8 max_rate;		/* The highest dot clock, or 4 if it was scaled to 1024 pixels */
	uint8 res_256;		/* Which widths there were */
	uint8 res_352;
	uint8 res_512;
} vce_resolution_t;

extern vce_resolution_t vce_resolution;

void VCE_Init(bool want_sgfx) MDFN_COLD;
void VCE_Reset(void) MDFN_COLD;

void VCE_SetVDCUnlimitedSprites(bool nospritelimit);
void VCE_SetShowHorizOS(bool show);

/* The colors are 512 or 1024 times red, green and blue. The second half is for
 * black and white. NULL for the default. */
void VCE_SetPixelFormat(const uint8_t *CustomColorMap, uint32_t CustomColorMapLen);

void VCE_StartFrame(MDFN_Surface *surface, MDFN_Rect *DisplayRect, bool skip);

/* Runs everything for a part of a frame. Returns whether that was the last. */
bool VCE_RunPartial(void);
void VCE_EndFrame(MDFN_Rect *DisplayRect);

void VCE_ResetTS(int32_t ts_base);

/* When there is something to do for the CD, in clocks from now */
void VCE_SetCDEvent(int32_t cycles);

void VCE_Write(uint32_t A, uint8_t V);
uint8_t VCE_Read(uint32_t A);

/* Of a VDC or, in a SuperGrafx, the VPC. Bit 31 of an address is for writes by
 * ST0, ST1 and ST2. */
void VCE_WriteVDC(uint32_t A, uint8_t V);

/* An access to $0000 to $07FF of the I/O page, if that changes nothing about
 * when the next event is. Otherwise these do nothing and return false. */
bool VCE_ReadNow(uint32_t A, uint8_t *value);
bool VCE_WriteNow(uint32_t A, uint8_t V);

uint8_t VCE_ReadVDC(uint32_t A);

int VCE_StateAction(StateMem *sm, int load, int data_only);

#endif
