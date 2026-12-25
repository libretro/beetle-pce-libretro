/* Mednafen - Multi-system Emulator
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */


#ifndef __MDFN_PCE_MCGENJIN_H
#define __MDFN_PCE_MCGENJIN_H

#include <stddef.h>

#include "../mednafen-types.h"
#include "../state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* data has at least 8 KiB. lend says that it outlives this, and is a power of
 * 2 in size. Returns 0 if out of memory. */
int MCGenjin_Load(const uint8_t *data, size_t size, bool lend);
void MCGenjin_Free(void);

void MCGenjin_Power(void);
int MCGenjin_StateAction(StateMem *sm, int load, int data_only);

/* The nonvolatile RAM of both chips, NULL if there is none */
uint8_t *MCGenjin_GetNV(size_t *size);

/* Banks $00 to $7F */
uint8_t MDFN_FASTCALL MCGenjin_Read(uint32_t A);
void MDFN_FASTCALL MCGenjin_Write(uint32_t A, uint8_t V);

#ifdef __cplusplus
}
#endif

#endif
