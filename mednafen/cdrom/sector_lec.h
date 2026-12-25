#ifndef __MDFN_CDROM_SECTOR_LEC_H
#define __MDFN_CDROM_SECTOR_LEC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Checks the EDC of a raw mode 1 or mode 2 form 1 sector of 2352 bytes, and
 * corrects it with its P and Q parity if it is damaged.
 * Returns 0 if it is damaged beyond that. */
int sector_lec_validate(uint8_t *sector, int xa);

/* Only checks. Returns 0 if the sector is damaged. */
int sector_lec_check(const uint8_t *sector, int xa);

/* Put a header, and the EDC and parity where there are any, to the user data
 * of a sector of 2352 bytes. aba is its position, counted from the start of
 * the disc. */
void encode_mode0_sector(uint32_t aba, uint8_t *sector);
void encode_mode1_sector(uint32_t aba, uint8_t *sector);       /* 2048 at 16 */
void encode_mode2_sector(uint32_t aba, uint8_t *sector);       /* 2336 at 16 */
void encode_mode2_form2_sector(uint32_t aba, uint8_t *sector); /* 2332 at 16 */

#ifdef __cplusplus
}
#endif

#endif
