#ifndef __MDFN_CDROM_CD_IMAGE_H
#define __MDFN_CDROM_CD_IMAGE_H

#include <stdint.h>

#include "CDUtility.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A disc image: cue, toc, ccd or chd */
typedef struct cd_image cd_image_t;

/* For all reads: the 2352 bytes of a sector, and 96 of subchannels */
#define CD_SECTOR_SIZE (2352 + 96)

/* With cache, all of it is read into memory. Returns NULL if it cannot be
 * used. */
cd_image_t *cd_image_open(const char *path, int cache);

void cd_image_close(cd_image_t *cd);

/* Lent until the image is closed */
const TOC *cd_image_toc(const cd_image_t *cd);

/* Always fills the buffer, if need be with zero */
void cd_image_read_raw(cd_image_t *cd, uint8_t *buf, int32_t lba);

/* Lends the 2048 bytes of user data of a mode 1 or mode 2 form 1 sector, until
 * the next read. They may be in buf, but only the subchannels are sure to be.
 * Returns the mode, 0 if the sector is of another kind or damaged beyond
 * correction, or -1 if it is not on the disc. */
int cd_image_read_data(cd_image_t *cd, uint8_t *buf, int32_t lba,
      const uint8_t **data);

#ifdef __cplusplus
}
#endif

#endif
