#ifndef __MDFN_PCE_INPUT_H
#define __MDFN_PCE_INPUT_H

#include "../mednafen-types.h"
#include "../state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* type is "gamepad", "mouse", "tsushinkb", or anything else for none. ptr is
 * where the driver code keeps what it holds down:
 * gamepad:   16 bits, little endian
 * mouse:     how far it moved, twice 16 bits, and a byte of buttons
 * tsushinkb: 16 bytes of keys */
void PCEINPUT_SetInput(unsigned port, const char *type, const uint8_t *ptr);
void PCEINPUT_Power(void);

uint8_t INPUT_Read(void);
void INPUT_Write(int32_t timestamp, uint8_t V);
void INPUT_Frame(bool start_frame);
void INPUT_AdjustTS(int32_t delta_timestamp);
int INPUT_StateAction(StateMem *sm, int32_t timestamp, int load, int data_only);

#ifdef __cplusplus
}
#endif

#endif
