#ifndef __MDFN_PCE_SYSCARD_PSG_H
#define __MDFN_PCE_SYSCARD_PSG_H

#include "../mednafen-types.h"
#include "../state.h"

/* The sound driver of the built-in system card, PSG_BIOS */

void SysCardPSG_Power(void);

/* A function by its number in _DH. Returns what goes into A. */
uint8_t SysCardPSG_Call(uint8_t function, uint8_t al, uint8_t ah);

/* From the interrupt that it runs by. Returns how many cycles that took. */
int SysCardPSG_Run(void);

int SysCardPSG_StateAction(StateMem *sm, int load, int data_only);

/* In syscard.c: memory as the program sees it, that of a bank, and the I/O
 * page */
uint8_t SysCard_Read(uint32_t address);
uint8_t SysCard_ReadBank(unsigned bank, uint32_t address);
void SysCard_Write(uint32_t address, uint8_t value);
void SysCard_Out(uint32_t port, uint8_t value);

#endif
