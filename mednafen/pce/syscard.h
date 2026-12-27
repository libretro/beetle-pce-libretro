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

/* After all of a state is loaded that comes from the other kind of card, a real
 * one or this one. Goes on with the one that is there now. Returns 0 if the
 * other was in the middle of something. */
int SysCard_ChangeCard(int to_ours);

/* For its drivers: memory as the program sees it, that of a bank, and the I/O
 * page */
uint8_t SysCard_Read(uint32_t address);
uint8_t SysCard_ReadBank(unsigned bank, uint32_t address);
void SysCard_Write(uint32_t address, uint8_t value);
uint8_t SysCard_In(uint32_t port);
void SysCard_Out(uint32_t port, uint8_t value);

/* The 16 or 12 lines of a character by its Shift-JIS code, with the left dot on
 * top. Returns 0 if there is none. */
int SysCard_Glyph(uint32_t code, int small, uint16_t *lines);

#endif
