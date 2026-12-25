#ifndef __MDFN_CDROM_VORBIS_FILE_H
#define __MDFN_CDROM_VORBIS_FILE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Ogg Vorbis file as 16-bit stereo, with sample-exact seeking */
typedef struct vorbis_file vorbis_file_t;

/* Reads up to len bytes at an absolute position; returns how many, 0 at the
 * end or on error */
typedef size_t (*vorbis_file_read_t)(void *ud, void *data, size_t len,
      int64_t offset);

/* mem, if not NULL, is the whole file: it is decoded where it lies, and must
 * outlive the vorbis_file_t. Otherwise the file is read through read.
 * Returns NULL if it is not mono or stereo Ogg Vorbis. */
vorbis_file_t *vorbis_file_open(vorbis_file_read_t read, void *ud,
      const uint8_t *mem, int64_t size);
void vorbis_file_close(vorbis_file_t *v);

/* Length in frames */
uint64_t vorbis_file_frames(const vorbis_file_t *v);

/* Returns 0 if the position cannot be reached */
int vorbis_file_seek(vorbis_file_t *v, uint64_t frame);

/* Returns the frames written, short only at the end or on an error */
size_t vorbis_file_read(vorbis_file_t *v, int16_t *out, size_t frames);

#ifdef __cplusplus
}
#endif

#endif
