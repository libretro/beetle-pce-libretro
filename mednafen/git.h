#ifndef _GIT_H
#define _GIT_H

#include <libretro.h>

#include "file.h"
#include "state.h"
#include "video.h"

/* Miscellaneous system/simple commands(power, reset, dip switch toggles, coin insert, etc.) */
/* (for DoSimpleCommand() ) */
enum
{
 MDFN_MSC_RESET = 0x01,
 MDFN_MSC_POWER = 0x02
};

typedef struct
{
	/* Pitch(32-bit) must be equal to width and >= the "fb_width" specified in the MDFNGI struct for the emulated system. */
	/* Height must be >= to the "fb_height" specified in the MDFNGI struct for the emulated system. */
	/* The framebuffer pointed to by surface->pixels is written to by the system emulation code. */
	MDFN_Surface *surface;

	/* Will be set to TRUE if the video pixel format has changed since the last call to Emulate(), FALSE otherwise. */
	bool VideoFormatChanged;

	/* Set by the system emulation code every frame, to denote the horizontal and vertical offsets of the image, and the size */
	/* of the image. */
	MDFN_Rect DisplayRect;

	/* Pointer to an array of uint8, 3 * CustomPaletteEntries. */
	/* CustomPalette must be NULL and CustomPaletteEntries mujst be 0 if no custom palette is specified/available; */
	/* otherwise, CustomPalette must be non-NULL and CustomPaletteEntries must be equal to a non-zero "num_entries" member of a CustomPalette_Spec */
	/* entry of MDFNGI::CPInfo. */
	/* Set and used internally if driver-side code hasn't specified a non-NULL value for CustomPalette.  If driver side uses it, driver side should */
	/* set VideoFormatChanged to true whenever the custom palette changes. */
	const uint8 *CustomPalette;
	uint32 CustomPaletteNumEntries;

	/* Set(optionally) by emulation code.  If InterlaceOn is true, then assume field height is 1/2 DisplayRect.h, and */
	/* only every other line in surface (with the start line defined by InterlacedField) has valid data */
	/* (it's up to internal Mednafen code to deinterlace it). */
	bool InterlaceOn;
	bool InterlaceField;

	/* Skip rendering this frame if true.  Set by the driver code. */
	int skip;

	/* Where to put the sound, set by the driver code.  NULL if nobody will hear this frame. */
	int16 *SoundBuf;

	/* Maximum size of the sound buffer, in frames.  Set by the driver code. */
	int32 SoundBufMaxSize;

	/* Number of frames currently in internal sound buffer.  Set by the system emulation code, to be read by the driver code. */
	int32 SoundBufSize;

} EmulateSpecStruct;

/* Rounds up to the nearest power of 2 */
static INLINE uint32 round_up_pow2(uint32 v)
{
   v--;
   v |= v >> 1;
   v |= v >> 2;
   v |= v >> 4;
   v |= v >> 8;
   v |= v >> 16;
   v++;

   v += (v == 0);

   return(v);
}

#ifdef __cplusplus
extern "C" {
#endif

int StateAction(StateMem *sm, int load, int data_only);

extern retro_log_printf_t log_cb;

#ifdef __cplusplus
}
#endif

#endif
