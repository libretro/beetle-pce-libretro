#ifndef __PCE_CHEATS_H
#define __PCE_CHEATS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A byte that a cheat code holds at a value */
typedef struct
{
   uint32_t addr;       /* physical, 21 bits */
   unsigned index;      /* of the cheat it belongs to */
   uint8_t  value;
} cheat_patch_t;

/* Replaces what is at an index by a code, or by nothing if it is NULL.
 * A code is ADDRESS:VALUE in hexadecimal, or several of them with + between.
 * Addresses are physical, 1f07a7 for one, or a bank and where the program
 * sees it, f827a7 for the same.
 * Returns 0, and leaves nothing there, if the code cannot be read. */
int cheats_set(unsigned index, const char *code);

void cheats_clear(void);

/* In the order they were set, until the next change */
const cheat_patch_t *cheats_get(size_t *count);

#ifdef __cplusplus
}
#endif

#endif
