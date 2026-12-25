/******************************************************************************/
/* Mednafen - Multi-system Emulator                                           */
/******************************************************************************/
/* cd_image_chd.c:
**  Copyright (C) 2017 Romain Tisserand
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rchd.h>

#include "cd_image_priv.h"

/* A sector and its subchannels, whatever the format */
#define FRAME_SIZE (2352 + 96)

typedef struct
{
   cd_tracks_t tracks;
   /* The image is read through the frontend's file system, or comes from
    * memory if it was cached */
   cd_file_t file;
   rchd_t *chd;
   uint32_t frames_per_hunk;
   int64_t hunk;           /* The one that chd holds decoded, -1 if none */
} chd_image_t;

/* Does what a pending open or read asks for, until it is done */
static int pump(chd_image_t *c, int opening)
{
   for (;;)
   {
      rchd_request_t rq;
      size_t avail, got;
      uint8_t *buf;
      int err = opening ? rchd_open_step(c->chd, &rq)
         : rchd_read_step(c->chd, &rq);

      if (err == RCHD_OK)
         return 1;
      if (err != RCHD_PENDING)
         return 0;

      if (c->file.mem)
      {
         if (     rq.offset >= (uint64_t)c->file.size
               || rq.length > (uint64_t)c->file.size - rq.offset
               || rchd_feed_borrow(c->chd, rq.offset, rq.source,
                     c->file.mem + rq.offset, rq.length) != RCHD_OK)
            return 0;
         continue;
      }

      /* Straight into the decoder's input */
      buf = rchd_feed_buffer(c->chd, &avail);
      if (!buf || avail > rq.length)
         return 0;
      got = cd_file_read(&c->file, buf, avail, (int64_t)rq.offset);
      if (!got || rchd_feed(c->chd, buf, got) != RCHD_OK)
         return 0;
   }
}

/* In the decoded hunk, until the next call */
static const uint8_t *chd_lend(cd_tracks_t *t, const cd_track_t *track,
      int32_t sector, uint8_t *dest, uint8_t *sub)
{
   chd_image_t *c     = (chd_image_t*)t;
   const int64_t at   = track->offset + sector;
   const int64_t hunk = at / c->frames_per_hunk;

   (void)dest;
   (void)sub;

   if (hunk != c->hunk)
   {
      c->hunk = -1;
      if (     at < 0
            || rchd_read_hunk_begin(c->chd, (uint32_t)hunk, NULL) != RCHD_OK
            || !pump(c, 0))
      {
         log_cb(RETRO_LOG_ERROR, "Cannot read sector %d of the CHD image\n",
               (int)(track->lba + sector));
         return NULL;
      }
      c->hunk = hunk;
   }
   return rchd_hunk_cache(c->chd) + (at % c->frames_per_hunk) * FRAME_SIZE;
}

static void chd_close(cd_image_t *cd)
{
   chd_image_t *c = (chd_image_t*)cd;
   /* Before what it may have borrowed from */
   rchd_free(c->chd);
   cd_file_close(&c->file);
   free(c);
}

/* Returns 1 for a track, 0 at the end, and -1 for one of another kind */
static int read_track(chd_image_t *c, int32_t n, int32_t *lba,
      int32_t *offset)
{
   size_t len;
   int i;
   int id           = 0, frames = 0, pregap = 0, postgap = 0;
   char type[64]    = "", subtype[32] = "", pgtype[32] = "", pgsub[32] = "";
   char tmp[512];
   TOC_Track *entry  = &c->tracks.image.toc.tracks[n];
   cd_track_t *track = &c->tracks.track[n];
   const rchd_metadata_t *meta = rchd_metadata_find(c->chd,
         RCHD_META_CDROM_TRACK2, n - 1);

   /* The tag of versions 3 and 4 stops after the frames */
   if (!meta)
      meta = rchd_metadata_find(c->chd, RCHD_META_CDROM_TRACK, n - 1);
   if (!meta)
      return 0;

   len      = meta->length < sizeof(tmp) - 1 ? meta->length : sizeof(tmp) - 1;
   memcpy(tmp, meta->data, len);
   tmp[len] = '\0';

   sscanf(tmp, "TRACK:%d TYPE:%63s SUBTYPE:%31s FRAMES:%d PREGAP:%d "
         "PGTYPE:%31s PGSUB:%31s POSTGAP:%d",
         &id, type, subtype, &frames, &pregap, pgtype, pgsub, &postgap);

   if (!strcmp(type, "AUDIO"))
      track->format = CD_FORMAT_AUDIO;
   else if (!strcmp(type, "MODE1"))
      track->format = CD_FORMAT_MODE1;
   else if (!strcmp(type, "MODE1_RAW"))
      track->format = CD_FORMAT_MODE1_RAW;
   else if (!strcmp(type, "MODE2_RAW"))
      track->format = CD_FORMAT_MODE2_RAW;
   else
   {
      log_cb(RETRO_LOG_ERROR, "CHD track type %s is not supported\n", type);
      return -1;
   }
   if (strcmp(subtype, "NONE"))
   {
      log_cb(RETRO_LOG_ERROR, "CHD track subtype %s is not supported\n",
            subtype);
      return -1;
   }

   track->msb_first    = track->format == CD_FORMAT_AUDIO;
   track->subq_control = track->format == CD_FORMAT_AUDIO
      ? 0 : SUBQ_CTRLF_DATA;
   /* V: the pregap is in the image */
   track->pregap       = n == 1 ? 150 : pgtype[0] == 'V' ? 0 : pregap;
   track->pregap_dv    = pgtype[0] == 'V' ? pregap : 0;
   track->postgap      = postgap;
   track->sectors      = frames - track->pregap_dv;
   for (i = 2; i < 100; i++)
      track->index[i]  = -1;

   *lba               += track->pregap + track->pregap_dv;
   track->lba          = *lba;
   *lba               += track->sectors + postgap;

   /* Tracks start at a multiple of four frames */
   track->offset       = *offset + track->pregap_dv;
   *offset             = (int32_t)track->offset + track->sectors + postgap
      + ((frames + 3) & ~3) - frames;

   entry->adr          = ADR_CURPOS;
   entry->control      = track->subq_control;
   entry->lba          = (uint32_t)track->lba;
   entry->valid        = 1;

   log_cb(RETRO_LOG_DEBUG, "CHD track %d: lba %d, pregap %d and %d, "
         "postgap %d, %d sectors: %s\n", (int)n, (int)track->lba,
         (int)track->pregap, (int)track->pregap_dv, (int)track->postgap,
         (int)track->sectors, tmp);

   c->tracks.total_sectors += n == 1 ? frames : frames + track->pregap;
   return 1;
}

cd_image_t *cd_chd_open(const char *path, int cache)
{
   const rchd_info_t *info;
   int32_t n;
   int found      = 0;
   int32_t lba    = -150;
   int32_t offset = 0;
   chd_image_t *c = (chd_image_t*)calloc(1, sizeof(*c));
   TOC *toc;

   if (!c)
      return NULL;

   cd_tracks_init(&c->tracks);
   c->tracks.lend        = chd_lend;
   c->tracks.image.close = chd_close;
   c->hunk               = -1;

   if (     !cd_file_open(&c->file, path, cache)
         || !(c->chd = rchd_new()) || !pump(c, 1))
   {
      log_cb(RETRO_LOG_ERROR, "Failed to load CHD image: %s\n", path);
      goto error;
   }

   info = rchd_info(c->chd);
   if (     info->has_parent || info->hunk_bytes < FRAME_SIZE
         || info->hunk_bytes % FRAME_SIZE)
   {
      log_cb(RETRO_LOG_ERROR, "Not a standalone CD image: %s\n", path);
      goto error;
   }
   c->frames_per_hunk = info->hunk_bytes / FRAME_SIZE;

   for (n = 1; n <= 99; n++)
      if ((found = read_track(c, n, &lba, &offset)) <= 0)
         break;
   if (found < 0)
      goto error;
   if (n == 1)
   {
      log_cb(RETRO_LOG_ERROR, "No tracks found in CHD image: %s\n", path);
      goto error;
   }

   c->tracks.first          = 1;
   c->tracks.last           = n - 1;
   toc                      = &c->tracks.image.toc;
   toc->first_track         = 1;
   toc->last_track          = (uint8_t)(n - 1);
   toc->tracks[100].adr     = ADR_CURPOS;
   toc->tracks[100].lba     = (uint32_t)c->tracks.total_sectors;
   toc->tracks[100].valid   = 1;

   cd_tracks_finish(&c->tracks);
   return &c->tracks.image;

error:
   chd_close(&c->tracks.image);
   return NULL;
}
