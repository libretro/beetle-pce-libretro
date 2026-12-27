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

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <string/stdstring.h>

#include "../settings.h"
#include "cd_image_priv.h"

#define LBA_MIN (-150)
#define LBA_MAX (100 * 75 * 60 - 150 - 1)

const uint16_t cd_format_size[CD_FORMAT_COUNT] =
{
   2352, 2048, 2352, 2336, 2048, 2324, 2352, 2352
};

/* Where that goes in a sector */
static const uint8_t format_offset[CD_FORMAT_COUNT] =
{
   0, 16, 0, 16, 24, 24, 0, 0
};

/* Images */

cd_image_t *cd_image_open(const char *path, int cache)
{
   const char *ext = path_get_extension(path);

   if (string_is_equal_noncase(ext, "ccd"))
      return cd_ccd_open(path, cache);
#ifdef HAVE_CHD
   if (string_is_equal_noncase(ext, "chd"))
      return cd_chd_open(path, cache);
#endif
   return cd_cue_open(path, cache);
}

void cd_image_close(cd_image_t *cd)
{
   if (cd)
      cd->close(cd);
}

const TOC *cd_image_toc(const cd_image_t *cd)
{
   return &cd->toc;
}

void cd_image_read_raw(cd_image_t *cd, uint8_t *buf, int32_t lba)
{
   if (lba < LBA_MIN || lba > LBA_MAX)
      memset(buf, 0, CD_SECTOR_SIZE);
   else
      cd->read_raw(cd, buf, lba);
}

int cd_image_read_data(cd_image_t *cd, uint8_t *buf, int32_t lba,
      const uint8_t **data)
{
   const uint8_t *sector;
   int mode;
   int bare = 0;

   if (lba < LBA_MIN || lba > LBA_MAX)
      return -1;

   if ((sector = cd->lend_data(cd, buf, lba, &bare)))
   {
      if (bare)
      {
         *data = sector;
         return 1;
      }

      mode = sector[15];
      if ((mode == 1 || mode == 2) && (setting_pce_cdignoreerrors
               || sector_lec_check(sector, mode == 2)))
      {
         *data = sector + (mode == 2 ? 24 : 16);
         return mode;
      }

      /* Corrected in a copy */
      if (sector != buf)
         memcpy(buf, sector, 2352);
   }
   else
      cd->read_raw(cd, buf, lba);

   mode = buf[15];
   if (mode != 1 && mode != 2)
      return 0;

   /* If they are to be ignored, nothing is corrected either: the codes may be
    * those from before the data was changed. */
   if (!setting_pce_cdignoreerrors && !sector_lec_validate(buf, mode == 2))
      return 0;

   *data = buf + (mode == 2 ? 24 : 16);
   return mode;
}

/* Files */

int cd_file_open(cd_file_t *file, const char *path, int cache)
{
   file->mem  = NULL;
   file->size = 0;
   file->fp   = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!file->fp)
      return 0;

   /* Far more than a disc holds. A directory can report such a size. */
   file->size = filestream_get_size(file->fp);
   if (file->size <= 0 || file->size > INT_MAX)
   {
      cd_file_close(file);
      return 0;
   }

   if (cache)
   {
      if (   !(file->mem = (uint8_t*)malloc((size_t)file->size))
          || filestream_read(file->fp, file->mem, file->size) != file->size)
      {
         cd_file_close(file);
         return 0;
      }
      filestream_close(file->fp);
      file->fp = NULL;
   }

   return 1;
}

void cd_file_close(cd_file_t *file)
{
   if (file->fp)
      filestream_close(file->fp);
   free(file->mem);
   file->fp   = NULL;
   file->mem  = NULL;
   file->size = 0;
}

size_t cd_file_read(cd_file_t *file, void *buf, size_t len, int64_t pos)
{
   int64_t got;

   if (pos < 0 || pos >= file->size)
      return 0;
   if ((int64_t)len > file->size - pos)
      len = (size_t)(file->size - pos);

   if (file->mem)
   {
      memcpy(buf, file->mem + pos, len);
      return len;
   }

   /* One call where the file system can do it */
   if ((got = filestream_read_at(file->fp, buf, len, pos)) < 0)
   {
      if (filestream_seek(file->fp, pos, RETRO_VFS_SEEK_POSITION_START) < 0)
         return 0;
      got = filestream_read(file->fp, buf, len);
   }
   return got > 0 ? (size_t)got : 0;
}

/* NULL if it is not in the window, and is not to be */
static const uint8_t *window_lend(cd_file_t *file, cd_window_t *window,
      size_t len, int64_t pos)
{
   const int going_on = window->file == file && pos == window->next;

   if (     window->file != file || pos < window->pos
         || pos + (int64_t)len > window->pos + (int64_t)window->len)
   {
      window->file    = file;
      window->next    = pos + (int64_t)len;
      window->len     = 0;
      /* After a jump, the next one may be somewhere else as well. */
      if (!going_on || len > sizeof(window->data))
         return NULL;
      window->pos     = pos;
      window->len     = cd_file_read(file, window->data,
            sizeof(window->data), pos);
      if (window->len < len)
      {
         window->len  = 0;
         return NULL;
      }
   }

   window->next       = pos + (int64_t)len;
   return window->data + (size_t)(pos - window->pos);
}

const uint8_t *cd_file_lend(cd_file_t *file, cd_window_t *window,
      uint8_t *buf, size_t len, int64_t pos, int64_t end)
{
   size_t got  = 0;
   size_t want = len;

   if (pos >= 0 && pos < end)
   {
      if ((int64_t)want > end - pos)
         want = (size_t)(end - pos);
      if (want == len && end <= file->size)
      {
         const uint8_t *lent;

         if (file->mem)
            return file->mem + pos;
         if (window && (lent = window_lend(file, window, len, pos)))
            return lent;
      }
      got     = cd_file_read(file, buf, want, pos);
   }
   memset(buf + got, 0, len - got);
   return buf;
}

/* Paths */

static int is_absolute(const char *path)
{
   if (path[0] == '/' || path[0] == '\\' || strstr(path, "://"))
      return 1;
#if defined(_WIN32) || defined(DOS)
   if (path[0] && path[1] == ':')
      return 1;
#endif
   return path_is_absolute(path);
}

char *cd_path_beside(const char *file, const char *path)
{
   const char *slash = is_absolute(path) ? NULL : find_last_slash(file);
   size_t dir_len    = slash ? (size_t)(slash + 1 - file) : 0;
   size_t size       = strlen(path) + 1;
   char *full        = (char*)malloc(dir_len + size);
   if (full)
   {
      memcpy(full, file, dir_len);
      memcpy(full + dir_len, path, size);
   }
   return full;
}

char *cd_path_sibling(const char *file, const char *ext)
{
   unsigned i;
   const char *old = path_get_extension(file);
   size_t len      = *old ? (size_t)(old - file) : strlen(file) + 1;
   char *path      = (char*)malloc(len + 4);

   if (!path)
      return NULL;

   memcpy(path, file, len);
   path[len - 1] = '.';
   for (i = 0; i < 3; i++)
   {
      path[len + i] = ext[i];
      if (*old && *old >= 'A' && *old <= 'Z')
         path[len + i] += 'A' - 'a';
      if (*old)
         old++;
   }
   path[len + 3] = '\0';
   return path;
}

/* Tracks */

/* They and the gaps around them leave no holes */
static const cd_track_t *find_track(const cd_tracks_t *t, int32_t lba)
{
   int32_t i;

   for (i = t->first; i < t->last; i++)
   {
      const cd_track_t *track = &t->track[i];
      if (     lba >= track->lba - track->pregap_dv - track->pregap
            && lba <  track->lba + track->sectors + track->postgap)
         break;
   }
   return &t->track[i];
}

/* More than two seconds before the start of a data track, and after an audio
 * track, it is still that one that counts */
static const cd_track_t *gap_track(const cd_tracks_t *t,
      const cd_track_t *track, int32_t lba)
{
   if (     lba - track->lba < -150
         && track > &t->track[t->first]
         &&  (track[0].subq_control  & SUBQ_CTRLF_DATA)
         && !(track[-1].subq_control & SUBQ_CTRLF_DATA))
      return track - 1;
   return track;
}

static void make_sub(const cd_tracks_t *t, const cd_track_t *track,
      int32_t lba, uint8_t *pw)
{
   uint8_t q[12];
   int i;
   size_t n;
   int index = 0;

   for (i = 1; i < 100; i++)
      if (lba >= track->index[i])
         index = i;

   subq_position(q, gap_track(t, track, lba)->subq_control,
         U8_to_BCD((uint8_t)(track - t->track)), U8_to_BCD((uint8_t)index),
         lba < track->lba ? track->lba - 1 - lba : lba - track->lba, lba);

   for (n = t->num_subq; n-- > 0; )
      if (t->subq[n].aba == LBA_to_ABA(lba))
      {
         memcpy(q, t->subq[n].q, 12);
         break;
      }

   subpw_from_q(q, lba < track->lba || lba >= track->lba + track->sectors,
         pw);
}

static int in_track(const cd_track_t *track, int32_t lba)
{
   return lba >= track->lba - track->pregap_dv
      &&  lba <  track->lba + track->sectors;
}

/* Puts a header and parity to what the format leaves out */
static void encode(uint8_t format, uint8_t *buf, int32_t lba)
{
   switch (format)
   {
      case CD_FORMAT_MODE1:
         encode_mode1_sector(LBA_to_ABA(lba), buf);
         break;
      case CD_FORMAT_MODE2:
         encode_mode2_sector(LBA_to_ABA(lba), buf);
         break;
      default:
         break;
   }
}

static void copy_audio_swapped(uint8_t *out, const uint8_t *in)
{
   unsigned i;
   for (i = 0; i < 2352; i += 2)
   {
      const uint8_t first = in[i];
      out[i]              = in[i + 1];
      out[i + 1]          = first;
   }
}

static void tracks_read_raw(cd_image_t *cd, uint8_t *buf, int32_t lba)
{
   const cd_track_t *track;
   const uint8_t *sector;
   uint8_t *dest;
   cd_tracks_t *t = (cd_tracks_t*)cd;

   if (lba >= t->total_sectors)
   {
      uint8_t mode = t->disc_type == DISC_TYPE_CD_XA ? 2 : 1;
      switch (t->track[t->last].format)
      {
         case CD_FORMAT_AUDIO:
            break;
         case CD_FORMAT_MODE1:
         case CD_FORMAT_MODE1_RAW:
            mode = 1;
            break;
         default:
            mode = 2;
            break;
      }
      synth_leadout_sector_lba(mode, &cd->toc, lba, buf);
      return;
   }

   track = find_track(t, lba);
   make_sub(t, track, lba, buf + 2352);

   if (!in_track(track, lba))
   {
      memset(buf, 0, 2352);
      switch (gap_track(t, track, lba)->format)
      {
         case CD_FORMAT_AUDIO:
            break;
         case CD_FORMAT_MODE1:
         case CD_FORMAT_MODE1_RAW:
            encode_mode1_sector(LBA_to_ABA(lba), buf);
            break;
         default:
            buf[12 +  6] = 0x20;
            buf[12 + 10] = 0x20;
            encode_mode2_form2_sector(LBA_to_ABA(lba), buf);
            break;
      }
      return;
   }

   /* These keep no header, and it is not made up for them either */
   if (     track->format == CD_FORMAT_MODE2_FORM1
         || track->format == CD_FORMAT_MODE2_FORM2)
      memset(buf, 0, 2352);

   dest = buf + format_offset[track->format];
   if (!(sector = t->lend(t, track, lba - track->lba, dest, buf + 2352)))
   {
      memset(buf, 0, 2352);
      return;
   }

   if (track->format == CD_FORMAT_AUDIO && track->msb_first)
      copy_audio_swapped(dest, sector);
   else if (sector != dest)
      memcpy(dest, sector, cd_format_size[track->format]);
   encode(track->format, buf, lba);
}

static const uint8_t *tracks_lend_data(cd_image_t *cd, uint8_t *buf,
      int32_t lba, int *bare)
{
   const cd_track_t *track;
   cd_tracks_t *t = (cd_tracks_t*)cd;

   if (lba >= t->total_sectors)
      return NULL;

   track = find_track(t, lba);
   if (track->subchannels || !in_track(track, lba))
      return NULL;

   switch (track->format)
   {
      case CD_FORMAT_MODE1:
         *bare = 1;
         break;
      case CD_FORMAT_MODE1_RAW:
      case CD_FORMAT_MODE2_RAW:
      case CD_FORMAT_CDI_RAW:
         break;
      default:
         return NULL;
   }

   make_sub(t, track, lba, buf + 2352);
   return t->lend(t, track, lba - track->lba, buf, NULL);
}

void cd_tracks_init(cd_tracks_t *t)
{
   t->image.read_raw  = tracks_read_raw;
   t->image.lend_data = tracks_lend_data;
}

void cd_tracks_finish(cd_tracks_t *t)
{
   int32_t n, i;

   for (n = t->first; n <= t->last; n++)
   {
      cd_track_t *track  = &t->track[n];
      const int32_t base = track->index[1];

      track->index[0]    = INT_MAX;
      for (i = 1; i < 100; i++)
      {
         if (track->index[i] == -1)
            track->index[i]  = INT_MAX;
         else
            track->index[i] += track->lba - base;
      }
   }
}
