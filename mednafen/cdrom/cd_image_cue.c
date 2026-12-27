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

/* CUE sheets, and the TOC files of cdrdao.
 *
 * Not supported: INDEX 02 and up do not start another track, and a POSTGAP
 * does not count as an index. A PREGAP for the first track comes on top of the
 * two seconds that it always has. Of TOC files, only what is common. */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <array/array_storage.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include "../mednafen-endian.h"
#include "cd_image_priv.h"
#include "vorbis_file.h"

#define MAX_FILES 99
#define MAX_ARGS  4

/* A file that tracks are in */
typedef struct
{
   cd_file_t file;
   char *name;
   vorbis_file_t *vorbis;  /* NULL if samples or sectors are read directly */
   uint64_t vorbis_pos;
   int64_t start;          /* What there is of them, past a WAV header */
   int64_t end;
   int wav;
} cue_file_t;

typedef struct
{
   cd_tracks_t tracks;
   struct retro_array_size subq_size;
   int32_t num_files;
   cue_file_t files[MAX_FILES];
   cd_window_t window;
} cue_image_t;

typedef struct
{
   cue_image_t *cue;
   const char *path;
   int cache;
   int active;             /* The track that current is for, -1 if none */
   int count;              /* Tracks of a TOC file */
   cd_track_t current;
   char *command;
   unsigned argc;
   char *args[MAX_ARGS];   /* Those that are not there are empty */
} parser_t;

static const char *const toc_formats[CD_FORMAT_COUNT] =
{
   "AUDIO", "MODE1", "MODE1_RAW", "MODE2", "MODE2_FORM1", "MODE2_FORM2",
   "MODE2_RAW", "CDI_RAW"
};

static const char *const cue_formats[CD_FORMAT_COUNT] =
{
   "AUDIO", "MODE1/2048", "MODE1/2352", "MODE2/2336", "MODE2/2048",
   "MODE2/2324", "MODE2/2352", "CDI/2352"
};

static uint32_t get_le32(const uint8_t *p)
{
   return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Files */

static size_t vorbis_read_at(void *ud, void *data, size_t len, int64_t pos)
{
   return cd_file_read((cd_file_t*)ud, data, len, pos);
}

/* The samples of a WAV file. Other files are taken as they are. */
static void find_wav_data(cue_file_t *file)
{
   uint8_t hdr[16];
   int known   = 0;
   int64_t pos = 12;

   if (     cd_file_read(&file->file, hdr, 12, 0) != 12
         || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4))
      return;

   while (cd_file_read(&file->file, hdr, 8, pos) == 8)
   {
      const uint32_t size = get_le32(hdr + 4);

      pos += 8;

      if (     !memcmp(hdr, "fmt ", 4) && size >= 16
            && cd_file_read(&file->file, hdr, 16, pos) == 16)
         known = (hdr[2] | (hdr[3] << 8)) == 2 && get_le32(hdr + 4) == 44100
            && (hdr[14] | (hdr[15] << 8)) == 16;
      else if (!memcmp(hdr, "data", 4))
      {
         if (!known)
            log_cb(RETRO_LOG_WARN, "\"%s\" is not 16-bit stereo at "
                  "44100 Hz, it will not sound right.\n", file->name);
         file->wav    = 1;
         file->start  = pos;
         if (size < file->end - pos)
            file->end = pos + size;
         return;
      }

      pos += (int64_t)size + (size & 1);
   }
}

/* Takes over the name. Files stay open, and are shared by the tracks in them.
 * Returns NULL if the file cannot be used. */
static cue_file_t *open_file(parser_t *p, char *name, int decode)
{
   cue_file_t *file;
   cue_image_t *cue = p->cue;

   if (!name)
      return NULL;

   if (cue->num_files == MAX_FILES)
   {
      log_cb(RETRO_LOG_ERROR, "Too many files.\n");
      free(name);
      return NULL;
   }

   file       = &cue->files[cue->num_files++];
   file->name = name;

   if (!cd_file_open(&file->file, name, p->cache))
   {
      log_cb(RETRO_LOG_ERROR, "Cannot open \"%s\".\n", name);
      return NULL;
   }

   file->end  = file->file.size;
   find_wav_data(file);

   if (     decode && !file->wav
         && !(file->vorbis = vorbis_file_open(vorbis_read_at, &file->file,
               file->file.mem, file->file.size)))
   {
      log_cb(RETRO_LOG_ERROR, "Unsupported audio track file format: %s\n",
            name);
      return NULL;
   }

   return file;
}

static int32_t count_sectors(const cd_track_t *track)
{
   const cue_file_t *file = (const cue_file_t*)track->file;
   int64_t size           = file->end;
   int64_t sector_size    = cd_format_size[track->format];

   if (track->format == CD_FORMAT_AUDIO && file->vorbis)
      size         = (int64_t)vorbis_file_frames(file->vorbis) * 4;
   if (track->subchannels)
      sector_size += 96;

   size -= track->offset;
   return size > 0 ? (int32_t)(size / sector_size) : 0;
}

static const uint8_t *cue_lend(cd_tracks_t *t, const cd_track_t *track,
      int32_t sector, uint8_t *dest, uint8_t *sub)
{
   cue_file_t *file    = (cue_file_t*)track->file;
   const unsigned len  = cd_format_size[track->format];
   const unsigned size = len + (track->subchannels ? 96 : 0);
   const uint8_t *data;
   int64_t pos;

   if (file->vorbis)
   {
      /* Decoded where it is to be: that is as good a place as any */
      const uint64_t frame = track->offset / 4 + (int64_t)sector * 588;
      size_t frames        = 0;

      if (     file->vorbis_pos == frame
            || vorbis_file_seek(file->vorbis, frame))
      {
         frames            = vorbis_file_read(file->vorbis,
               (int16_t*)dest, 588);
         file->vorbis_pos  = frame + frames;
      }
      memset(dest + frames * 4, 0, (588 - frames) * 4);
#ifdef MSB_FIRST
      Endian_A16_Swap(dest, 588 * 2);
#endif
      return dest;
   }

   /* With its subchannels, which dest has room for as well */
   pos  = track->offset + (int64_t)sector * size;
   data = cd_file_lend(&file->file, &((cue_image_t*)t)->window, dest, size,
         pos, file->end);
   if (size > len)
   {
      if (sub && data + len != sub)
         memcpy(sub, data + len, 96);
      if (data == dest && dest + len != sub)
         memset(dest + len, 0, 96);
   }
   return data;
}

static void cue_close(cd_image_t *cd)
{
   int32_t i;
   cue_image_t *cue = (cue_image_t*)cd;

   for (i = 0; i < cue->num_files; i++)
   {
      if (cue->files[i].vorbis)
         vorbis_file_close(cue->files[i].vorbis);
      cd_file_close(&cue->files[i].file);
      free(cue->files[i].name);
   }
   free(cue->tracks.subq);
   free(cue);
}

/* Lines */

static int is_blank(char c)
{
   return c == ' ' || c == '\t';
}

/* Splits a line in place. Quotes hold an argument together, but not the
 * command. */
static void split_line(parser_t *p, char *line)
{
   unsigned i;
   char *empty  = line + strlen(line);

   p->argc      = 0;
   p->command   = line;
   while (*line && !is_blank(*line))
      line++;
   if (*line)
      *line++   = '\0';
   while (is_blank(*line))
      line++;
   string_to_upper(p->command);

   while (*line && p->argc < MAX_ARGS)
   {
      int quoted         = 0;
      char *out          = line;
      p->args[p->argc++] = line;

      for (; *line; line++)
      {
         if (*line == '"')
         {
            if (quoted)
            {
               line++;
               break;
            }
            quoted = 1;
         }
         else if (is_blank(*line) && !quoted)
            break;
         else
            *out++ = *line;
      }
      while (is_blank(*line))
         line++;
      /* No further than where the next one starts */
      *out = '\0';
   }

   for (i = p->argc; i < MAX_ARGS; i++)
      p->args[i] = empty;
}

static int parse_msf(const char *s, int32_t *sectors)
{
   unsigned m, sec, f;

   if (sscanf(s, "%u:%u:%u", &m, &sec, &f) != 3)
   {
      log_cb(RETRO_LOG_ERROR, "M:S:F time \"%s\" is malformed.\n", s);
      return 0;
   }
   if (m > 99 || sec > 59 || f > 74)
   {
      log_cb(RETRO_LOG_ERROR,
            "M:S:F time \"%s\" contains component(s) out of range.\n", s);
      return 0;
   }
   *sectors = (int32_t)((m * 60 + sec) * 75 + f);
   return 1;
}

static int parse_format(parser_t *p, const char *s,
      const char *const *names)
{
   unsigned i;
   for (i = 0; i < CD_FORMAT_COUNT; i++)
      if (string_is_equal_noncase(s, names[i]))
      {
         p->current.format = (uint8_t)i;
         return 1;
      }
   log_cb(RETRO_LOG_ERROR, "Invalid track format: %s\n", s);
   return 0;
}

static void store_track(parser_t *p)
{
   if (p->active >= 0)
      p->cue->tracks.track[p->active] = p->current;
}

static int start_track(parser_t *p, int number)
{
   int i;

   if (number < 1 || number > 99)
   {
      log_cb(RETRO_LOG_ERROR, "Invalid track number: %d\n", number);
      return 0;
   }

   p->active = number;
   if (number < p->cue->tracks.first)
      p->cue->tracks.first = number;
   if (number > p->cue->tracks.last)
      p->cue->tracks.last  = number;
   for (i = 2; i < 100; i++)
      p->current.index[i]  = -1;
   return 1;
}

static int need_track(const parser_t *p)
{
   if (p->active >= 0)
      return 1;
   log_cb(RETRO_LOG_ERROR,
         "Command %s is outside of a TRACK definition!\n", p->command);
   return 0;
}

/* TOC files */

static int parse_toc_file(parser_t *p, const char *offset, const char *msf,
      const char *length)
{
   int32_t i;
   int m, s, f;
   long value;
   char *name;
   int64_t pos       = 0;
   cue_file_t *file  = NULL;
   cd_track_t *track = &p->current;

   if (!need_track(p))
      return 0;
   if (!(name = cd_path_beside(p->path, p->args[0])))
      return 0;

   track->first_in_file = 0;
   for (i = 0; i < p->cue->num_files; i++)
      if (!strcmp(p->cue->files[i].name, name))
         file = &p->cue->files[i];

   if (file)
      free(name);
   else
   {
      if (!(file = open_file(p, name, string_is_equal_noncase(
                     path_get_extension(p->args[0]), "wav"))))
         return 0;
      track->first_in_file = 1;
   }

   track->file = file;
   if (file->wav || file->vorbis)
      track->msb_first = 0;

   if (offset && sscanf(offset, "%ld", &value) == 1)
      pos  = value;
   if (msf && sscanf(msf, "%d:%d:%d", &m, &s, &f) == 3)
      pos += (int64_t)((m * 60 + s) * 75 + f) * (cd_format_size[track->format]
            + (track->subchannels ? 96 : 0));
   if (pos < 0)
   {
      log_cb(RETRO_LOG_ERROR,
            "Offset specified in TOC file for track %d is negative!\n",
            p->active);
      return 0;
   }

   track->offset  = file->start + pos;
   track->sectors = count_sectors(track);

   value = track->sectors;
   if (sscanf(length, "%d:%d:%d", &m, &s, &f) == 3)
      value = (m * 60 + s) * 75 + f;
   else if (track->format == CD_FORMAT_AUDIO)
   {
      char *end;
      long samples = strtol(length, &end, 10);
      if (end != length)
         value = samples / 588;
   }

   if (value > track->sectors)
   {
      log_cb(RETRO_LOG_ERROR, "Length specified in TOC file for track %d "
            "is too large by %ld sectors!\n", p->active,
            value - track->sectors);
      return 0;
   }
   track->sectors = value > 0 ? (int32_t)value : 0;
   return 1;
}

static int parse_toc_line(parser_t *p)
{
   const char *cmd   = p->command;
   cd_track_t *track = &p->current;
   uint8_t *control  = &track->subq_control;
   /* After the name, there may be a position in bytes */
   const int hash    = p->args[1][0] == '#';

   if (!strcmp(cmd, "TRACK"))
   {
      if (p->active >= 0)
      {
         store_track(p);
         memset(track, 0, sizeof(*track));
      }
      if (!start_track(p, ++p->count)
            || !parse_format(p, p->args[0], toc_formats))
         return 0;
      /* As cdrdao has it */
      if (track->format == CD_FORMAT_AUDIO)
         track->msb_first = 1;
      if (string_is_equal_noncase(p->args[1], "RW"))
         log_cb(RETRO_LOG_ERROR, "\"RW\" format subchannel data not "
               "supported, only \"RW_RAW\" is!\n");
      track->subchannels = string_is_equal_noncase(p->args[1], "RW")
         || string_is_equal_noncase(p->args[1], "RW_RAW");
   }
   else if (!strcmp(cmd, "FILE") || !strcmp(cmd, "AUDIOFILE"))
      return parse_toc_file(p, hash ? p->args[1] + 1 : NULL,
            p->args[1 + hash], p->args[2 + hash]);
   else if (!strcmp(cmd, "DATAFILE"))
      return parse_toc_file(p, hash ? p->args[1] + 1 : NULL, NULL,
            p->args[1 + hash]);
   else if (!strcmp(cmd, "PREGAP") || !strcmp(cmd, "START"))
      return need_track(p) && parse_msf(p->args[0], &track->pregap);
   else if (!strcmp(cmd, "TWO_CHANNEL_AUDIO"))
      *control &= ~SUBQ_CTRLF_4CH;
   else if (!strcmp(cmd, "FOUR_CHANNEL_AUDIO"))
      *control |= SUBQ_CTRLF_4CH;
   else if (!strcmp(cmd, "COPY"))
      *control |= SUBQ_CTRLF_DCP;
   else if (!strcmp(cmd, "PRE_EMPHASIS"))
      *control |= SUBQ_CTRLF_PRE;
   else if (!strcmp(cmd, "NO"))
   {
      if (string_is_equal_noncase(p->args[0], "COPY"))
         *control &= ~SUBQ_CTRLF_DCP;
      else if (string_is_equal_noncase(p->args[0], "PRE_EMPHASIS"))
         *control &= ~SUBQ_CTRLF_PRE;
      else
      {
         log_cb(RETRO_LOG_ERROR,
               "Unsupported argument to \"NO\" directive: %s\n", p->args[0]);
         return 0;
      }
   }
   else if (!strcmp(cmd, "CD_DA") || !strcmp(cmd, "CD_ROM"))
      p->cue->tracks.disc_type = DISC_TYPE_CDDA_OR_M1;
   else if (!strcmp(cmd, "CD_ROM_XA"))
      p->cue->tracks.disc_type = DISC_TYPE_CD_XA;
   else if (!strcmp(cmd, "FIFO") || !strcmp(cmd, "INDEX"))
   {
      log_cb(RETRO_LOG_ERROR, "Unsupported directive: %s\n", cmd);
      return 0;
   }
   return 1;
}

/* CUE sheets */

static int parse_cue_file(parser_t *p)
{
   static const char *const types[] = {
      "BINARY", "WAVE", "WAV", "OGG", "VORBIS", "PCM", "MPC", "MP+"
   };
   unsigned i;

   store_track(p);
   if (p->active >= 0)
      memset(&p->current, 0, sizeof(p->current));
   p->active = -1;

   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
      if (string_is_equal_noncase(p->args[1], types[i]))
         break;
   if (i == sizeof(types) / sizeof(types[0]))
   {
      log_cb(RETRO_LOG_ERROR, "Unsupported track format: %s\n", p->args[1]);
      return 0;
   }

   /* The first three are read as they are */
   if (!(p->current.file = open_file(p, cd_path_beside(p->path, p->args[0]),
               i >= 3)))
      return 0;
   p->current.first_in_file = 1;
   return 1;
}

static int parse_cue_flags(parser_t *p)
{
   unsigned i;
   uint8_t *control = &p->current.subq_control;

   *control &= ~(SUBQ_CTRLF_PRE | SUBQ_CTRLF_DCP | SUBQ_CTRLF_4CH);
   for (i = 0; i < p->argc; i++)
   {
      if (!strcmp(p->args[i], "DCP"))
         *control |= SUBQ_CTRLF_DCP;
      else if (!strcmp(p->args[i], "4CH"))
         *control |= SUBQ_CTRLF_4CH;
      else if (!strcmp(p->args[i], "PRE"))
         *control |= SUBQ_CTRLF_PRE;
      /* This would have the copy bit alternate at 9.375 Hz */
      else if (strcmp(p->args[i], "SCMS"))
      {
         log_cb(RETRO_LOG_ERROR, "Unknown CUE sheet \"FLAGS\" directive "
               "flag \"%s\".\n", p->args[i]);
         return 0;
      }
   }
   return 1;
}

static int parse_cue_line(parser_t *p)
{
   static const char *const ignored[] = {
      "CDTEXTFILE", "CATALOG", "ISRC", "TITLE", "PERFORMER", "SONGWRITER"
   };
   unsigned i;
   const char *cmd   = p->command;
   cd_track_t *track = &p->current;

   if (!strcmp(cmd, "FILE"))
      return parse_cue_file(p);
   if (!strcmp(cmd, "TRACK"))
   {
      if (p->active >= 0)
      {
         store_track(p);
         track->first_in_file = 0;
         track->pregap        = 0;
         track->pregap_dv     = 0;
         track->postgap       = 0;
         track->index[0]      = -1;
         track->index[1]      = 0;
      }
      return start_track(p, atoi(p->args[0]))
         && parse_format(p, p->args[1], cue_formats);
   }
   if (!strcmp(cmd, "INDEX"))
   {
      int32_t at;
      if (p->active < 0)
         return 1;
      if (!parse_msf(p->args[1], &at))
         return 0;
      if (sscanf(p->args[0], "%u", &i) != 1 || i >= 100)
      {
         log_cb(RETRO_LOG_ERROR, "Malformed \"INDEX\" directive: %s\n",
               p->args[0]);
         return 0;
      }
      track->index[i] = at;
      return 1;
   }
   if (!strcmp(cmd, "PREGAP"))
      return p->active < 0 || parse_msf(p->args[0], &track->pregap);
   if (!strcmp(cmd, "POSTGAP"))
      return p->active < 0 || parse_msf(p->args[0], &track->postgap);
   if (!strcmp(cmd, "FLAGS"))
      return parse_cue_flags(p);
   if (!strcmp(cmd, "REM"))
      return 1;

   for (i = 0; i < sizeof(ignored) / sizeof(ignored[0]); i++)
      if (!strcmp(cmd, ignored[i]))
      {
         log_cb(RETRO_LOG_WARN,
               "Unsupported CUE sheet directive: \"%s\".\n", cmd);
         return 1;
      }

   log_cb(RETRO_LOG_ERROR, "Unknown CUE sheet directive \"%s\".\n", cmd);
   return 0;
}

static int parse_sheet(parser_t *p, char *text, size_t len, int is_toc)
{
   char *next;
   char *end = text + len;

   if (!is_toc && len >= 3 && !memcmp(text, "\xef\xbb\xbf", 3))
   {
      log_cb(RETRO_LOG_WARN, "UTF-8 BOM detected at start of CUE sheet.\n");
      text += 3;
   }

   for (; text < end; text = next)
   {
      char *comment;
      char *line = text;

      while (text < end && *text != '\r' && *text != '\n' && *text)
         text++;
      *text = '\0';
      next  = text + 1;

      if (is_toc && (comment = strstr(line, "//")))
         *comment = '\0';
      string_trim_whitespace_right(line);
      while (is_blank(*line))
         line++;
      if (!*line)
         continue;

      split_line(p, line);
      if (!(is_toc ? parse_toc_line(p) : parse_cue_line(p)))
         return 0;
   }

   store_track(p);
   return 1;
}

/* The disc */

/* Subchannels that a rip could not get from the image, next to it */
static int load_sbi(cue_image_t *cue, const char *path)
{
   uint8_t *data   = NULL;
   int64_t len     = 0;
   int64_t pos     = 4;
   char *name      = cd_path_sibling(path, "sbi");
   cd_tracks_t *t  = &cue->tracks;
   int ok          = 0;

   /* Most have none */
   if (!name || !filestream_exists(name)
         || !filestream_read_file(name, (void**)&data, &len))
   {
      free(name);
      return 1;
   }

   if (len < 4 || memcmp(data, "SBI\0", 4))
      log_cb(RETRO_LOG_ERROR, "Not a valid SBI file: %s\n", name);
   else
      ok = 1;

   for (; ok && pos + 14 <= len; pos += 14)
   {
      cd_subq_t *subq;
      const uint8_t *entry = data + pos;

      if (     !BCD_is_valid(entry[0]) || !BCD_is_valid(entry[1])
            || !BCD_is_valid(entry[2]) || entry[3] != 1
            || !RETRO_ARRAY_RESERVE(cd_subq_t, t->subq, cue->subq_size,
               t->num_subq + 1))
      {
         log_cb(RETRO_LOG_ERROR, "Bad entry in SBI file: %s\n", name);
         ok = 0;
         break;
      }

      subq        = &t->subq[t->num_subq++];
      subq->aba   = AMSF_to_ABA(BCD_to_U8(entry[0]), BCD_to_U8(entry[1]),
            BCD_to_U8(entry[2]));
      memcpy(subq->q, entry + 4, 10);
      /* It is meant to be wrong */
      subq_generate_checksum(subq->q);
      subq->q[10] ^= 0xff;
      subq->q[11] ^= 0xff;
   }

   if (ok)
      log_cb(RETRO_LOG_INFO, "Loaded Q subchannel replacements for %u "
            "sectors.\n", (unsigned)t->num_subq);
   free(data);
   free(name);
   return ok;
}

static int place_tracks(cd_tracks_t *t, int is_toc)
{
   int32_t n;
   int64_t offset = 0;
   int32_t lba    = -150;

   if (t->first > t->last)
   {
      log_cb(RETRO_LOG_ERROR, "No tracks found!\n");
      return 0;
   }

   t->track[t->first].pregap += 150;

   for (n = t->first; n <= t->last; n++)
   {
      cd_track_t *track      = &t->track[n];
      const cue_file_t *file = (const cue_file_t*)track->file;
      const int32_t size     = cd_format_size[track->format];

      if (!file)
      {
         log_cb(RETRO_LOG_ERROR, "Missing track %d.\n", (int)n);
         return 0;
      }

      if (track->format == CD_FORMAT_AUDIO)
         track->subq_control &= ~SUBQ_CTRLF_DATA;
      else
         track->subq_control |= SUBQ_CTRLF_DATA;

      lba += track->pregap;

      if (!is_toc)
      {
         /* A TOC file says what it is */
         if (track->format == CD_FORMAT_CDI_RAW)
            t->disc_type = DISC_TYPE_CD_I;
         else if (track->format >= CD_FORMAT_MODE2
               && t->disc_type != DISC_TYPE_CD_I)
            t->disc_type = DISC_TYPE_CD_XA;

         if (track->first_in_file)
            offset = file->start;

         track->pregap_dv    = 0;
         if (track->index[0] != -1 && track->index[1] > track->index[0])
            track->pregap_dv = track->index[1] - track->index[0];

         lba           += track->pregap_dv;
         offset        += (int64_t)track->pregap_dv * size;
         track->offset  = offset;
         track->sectors = count_sectors(track);

         /* Up to the next one in the same file */
         if (n < t->last && !track[1].first_in_file)
         {
            track->sectors = track[1].index[track[1].index[0] == -1 ? 1 : 0]
               - track->index[1];
            /* Indexes that go backwards leave nothing */
            if (track->sectors < 0)
               track->sectors = 0;
         }
         offset += (int64_t)track->sectors * size;
      }

      track->lba = lba;
      lba       += track->sectors + track->postgap;
   }

   t->total_sectors = lba;
   return 1;
}

static void make_toc(cd_tracks_t *t)
{
   int32_t n;
   TOC *toc         = &t->image.toc;
   TOC_Track *entry = NULL;

   toc->first_track = (uint8_t)t->first;
   toc->last_track  = (uint8_t)t->last;
   toc->disc_type   = t->disc_type;

   for (n = t->first; n <= t->last; n++)
   {
      if (t->track[n].format == CD_FORMAT_CDI_RAW)
      {
         toc->first_track   = (uint8_t)(n < 99 ? n + 1 : 99);
         if (toc->last_track < toc->first_track)
            toc->last_track = toc->first_track;
      }
      entry          = &toc->tracks[n];
      entry->lba     = (uint32_t)t->track[n].lba;
      entry->adr     = ADR_CURPOS;
      entry->control = t->track[n].subq_control;
      entry->valid   = 1;
   }

   toc->tracks[100]     = *entry;
   toc->tracks[100].lba = (uint32_t)t->total_sectors;
}

cd_image_t *cd_cue_open(const char *path, int cache)
{
   int64_t len      = 0;
   void *text       = NULL;
   int is_toc       = string_is_equal_noncase(path_get_extension(path),
         "toc");
   parser_t *p      = (parser_t*)calloc(1, sizeof(*p));
   cue_image_t *cue = (cue_image_t*)calloc(1, sizeof(*cue));
   int ok           = p && cue;

   if (ok)
   {
      cd_tracks_init(&cue->tracks);
      cue->tracks.image.close = cue_close;
      cue->tracks.lend        = cue_lend;
      cue->tracks.first       = 99;
      p->cue                  = cue;
      p->path                 = path;
      p->cache                = cache;
      p->active               = -1;

      if (!(ok = filestream_read_file(path, &text, &len) != 0))
         log_cb(RETRO_LOG_ERROR, "Cannot open \"%s\".\n", path);
   }

   ok = ok && parse_sheet(p, (char*)text, (size_t)len, is_toc)
      && place_tracks(&cue->tracks, is_toc)
      && (is_toc || load_sbi(cue, path));
   free(text);
   free(p);

   if (!ok)
   {
      if (cue)
         cue_close(&cue->tracks.image);
      return NULL;
   }

   make_toc(&cue->tracks);
   cd_tracks_finish(&cue->tracks);
   return &cue->tracks.image;
}
