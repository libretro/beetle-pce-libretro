#ifndef __MDFN_CDROM_CD_IMAGE_PRIV_H
#define __MDFN_CDROM_CD_IMAGE_PRIV_H

/* What the readers of the image formats share. */

#include <stddef.h>
#include <stdint.h>

#include <libretro.h>
#include <streams/file_stream.h>

#include "cd_image.h"

/* A file, or all that was in it */
typedef struct
{
   RFILE *fp;
   uint8_t *mem;
   int64_t size;
} cd_file_t;

/* Sectors are read one after the other, and with one call for some of them. */
#define CD_WINDOW_SIZE (8 * (2352 + 96))

/* A part of a file, for all of those that an image has */
typedef struct
{
   const cd_file_t *file;  /* NULL if there is nothing in it */
   int64_t pos;
   int64_t next;           /* Where a read would go on */
   size_t len;
   uint8_t data[CD_WINDOW_SIZE];
} cd_window_t;

struct cd_image
{
   void (*close)(cd_image_t *cd);
   void (*read_raw)(cd_image_t *cd, uint8_t *buf, int32_t lba);

   /* Lends a data sector: all of it, or only the user data if bare is set.
    * Fills in the subchannels at the end of buf, and may use the rest. NULL
    * if the image has it in no such form. */
   const uint8_t *(*lend_data)(cd_image_t *cd, uint8_t *buf, int32_t lba,
         int *bare);

   TOC toc;
};

/* How an image keeps the sectors of a track */
enum cd_format
{
   CD_FORMAT_AUDIO = 0,
   CD_FORMAT_MODE1,
   CD_FORMAT_MODE1_RAW,
   CD_FORMAT_MODE2,
   CD_FORMAT_MODE2_FORM1,
   CD_FORMAT_MODE2_FORM2,
   CD_FORMAT_MODE2_RAW,
   CD_FORMAT_CDI_RAW,
   CD_FORMAT_COUNT
};

/* In bytes */
extern const uint16_t cd_format_size[CD_FORMAT_COUNT];

typedef struct
{
   const void *file;       /* Belongs to the reader */
   int64_t offset;
   int32_t lba;
   int32_t pregap;         /* Not in the image */
   int32_t pregap_dv;      /* In the image */
   int32_t postgap;
   int32_t sectors;        /* Without the gaps */
   int32_t index[100];     /* Until cd_tracks_finish(), -1 if not there */
   uint8_t format;
   uint8_t subq_control;
   uint8_t subchannels;    /* In the image, after each sector */
   uint8_t msb_first;      /* Audio is */
   uint8_t first_in_file;
} cd_track_t;

/* Q of a sector that is not what it should be */
typedef struct
{
   uint32_t aba;
   uint8_t q[12];
} cd_subq_t;

/* An image that is made up of tracks. Readers put their own after it. */
typedef struct cd_tracks
{
   cd_image_t image;

   /* Lends a sector of a track, in the format of the track. It may be put in
    * dest, and the subchannels in sub if the track has them. NULL if it
    * cannot be read. */
   const uint8_t *(*lend)(struct cd_tracks *t, const cd_track_t *track,
         int32_t sector, uint8_t *dest, uint8_t *sub);

   cd_subq_t *subq;
   size_t num_subq;

   int32_t first;
   int32_t last;
   int32_t total_sectors;
   uint8_t disc_type;
   cd_track_t track[100];  /* 0 is not used */
} cd_tracks_t;

/* Sets the functions of the image that need only what is here */
void cd_tracks_init(cd_tracks_t *t);

/* Makes positions of the indexes, once the tracks have theirs */
void cd_tracks_finish(cd_tracks_t *t);

/* Returns 0 if there is nothing to read */
int cd_file_open(cd_file_t *file, const char *path, int cache);

void cd_file_close(cd_file_t *file);

size_t cd_file_read(cd_file_t *file, void *buf, size_t len, int64_t pos);

/* What the file has up to end, and zero after that. In buf, if it cannot be
 * lent. Comes from the window if there is one, and is lent until the next call
 * for it then. */
const uint8_t *cd_file_lend(cd_file_t *file, cd_window_t *window,
      uint8_t *buf, size_t len, int64_t pos, int64_t end);

/* A path in a file, that is relative to where the file is. To be freed. */
char *cd_path_beside(const char *file, const char *path);

/* The file with another extension of three letters, in the same case. To be
 * freed. */
char *cd_path_sibling(const char *file, const char *ext);

/* The readers */
cd_image_t *cd_cue_open(const char *path, int cache);
cd_image_t *cd_ccd_open(const char *path, int cache);
cd_image_t *cd_chd_open(const char *path, int cache);

extern retro_log_printf_t log_cb;

#endif
