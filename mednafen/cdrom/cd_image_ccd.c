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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string/stdstring.h>

#include "cd_image_priv.h"

/* A TOC has no more than 99 tracks and three other entries */
#define MAX_ENTRIES 256

/* Subchannels are read a few sectors at a time */
#define SUB_SECTORS 64

typedef struct
{
   int32_t plba;
   uint32_t session;
   uint8_t point;
   uint8_t adr;
   uint8_t control;
   uint8_t pmin;
   uint8_t psec;
} ccd_entry_t;

typedef struct
{
   uint32_t toc_entries;
   uint32_t sessions;
   uint32_t scrambled;
   ccd_entry_t entry[MAX_ENTRIES];
} ccd_sheet_t;

typedef struct
{
   cd_image_t image;
   cd_file_t img;
   cd_file_t sub;
   int32_t num_sectors;
   int32_t sub_first;
   int32_t sub_count;
   uint8_t sub_window[SUB_SECTORS * 96];
   cd_window_t window;     /* For the sectors */
} ccd_image_t;

/* The control sheet */

/* Decimal, or hexadecimal after 0x. 0 if there is anything else. */
static unsigned long read_number(const char *s)
{
   char *end;
   int base            = 10;
   unsigned long value;

   if (s[0] == '0' && s[1] == 'x' && s[2])
   {
      base = 16;
      s   += 2;
   }
   value = strtoul(s, &end, base);
   return (*s && !*end) ? value : 0;
}

static void set_disc_value(ccd_sheet_t *sheet, const char *key,
      const char *value)
{
   if (string_is_equal_noncase(key, "TOCENTRIES"))
      sheet->toc_entries = (uint32_t)read_number(value);
   else if (string_is_equal_noncase(key, "SESSIONS"))
      sheet->sessions    = (uint32_t)read_number(value);
   else if (string_is_equal_noncase(key, "DATATRACKSSCRAMBLED"))
      sheet->scrambled   = (uint32_t)read_number(value);
}

static void set_entry_value(ccd_entry_t *entry, const char *key,
      const char *value)
{
   if (string_is_equal_noncase(key, "SESSION"))
      entry->session = (uint32_t)read_number(value);
   else if (string_is_equal_noncase(key, "POINT"))
      entry->point   = (uint8_t)read_number(value);
   else if (string_is_equal_noncase(key, "ADR"))
      entry->adr     = (uint8_t)read_number(value);
   else if (string_is_equal_noncase(key, "CONTROL"))
      entry->control = (uint8_t)read_number(value);
   else if (string_is_equal_noncase(key, "PMIN"))
      entry->pmin    = (uint8_t)read_number(value);
   else if (string_is_equal_noncase(key, "PSEC"))
      entry->psec    = (uint8_t)read_number(value);
   else if (string_is_equal_noncase(key, "PLBA"))
      entry->plba    = (int32_t)read_number(value);
}

static int parse_sheet(ccd_sheet_t *sheet, char *text, size_t len)
{
   char *next;
   char *line         = text;
   char *end          = text + len;
   int in_disc        = 0;
   ccd_entry_t *entry = NULL;

   for (; line < end; line = next)
   {
      size_t n = 0;

      while (line + n < end && line[n] != '\r' && line[n] != '\n' && line[n])
         n++;
      line[n]  = '\0';
      next     = line + n + 1;

      string_trim_whitespace_right(line);
      while (*line == ' ' || *line == '\t')
         line++;
      n        = strlen(line);

      if (!n)
         continue;

      if (*line == '[')
      {
         if (n < 3 || line[n - 1] != ']')
         {
            log_cb(RETRO_LOG_ERROR, "Malformed section specifier: %s\n", line);
            return 0;
         }
         line[n - 1] = '\0';
         line++;

         in_disc     = string_is_equal_noncase(line, "DISC");
         entry       = NULL;
         if (n > 8 && line[5] == ' ')
            line[5]  = '\0';
         if (n > 8 && string_is_equal_noncase(line, "ENTRY"))
         {
            char *last;
            unsigned long i = strtoul(line + 6, &last, 10);
            if (i < MAX_ENTRIES && !*last)
               entry        = &sheet->entry[i];
         }
      }
      else
      {
         char *value = strchr(line, '=');

         if (!value || strchr(value + 1, '='))
         {
            log_cb(RETRO_LOG_ERROR, "Malformed value pair specifier: %s\n",
                  line);
            return 0;
         }
         *value++ = '\0';
         string_trim_whitespace_right(line);
         while (*value == ' ' || *value == '\t')
            value++;

         if (in_disc)
            set_disc_value(sheet, line, value);
         else if (entry)
            set_entry_value(entry, line, value);
      }
   }
   return 1;
}

static int make_toc(TOC *toc, const ccd_sheet_t *sheet)
{
   uint32_t i;

   if (sheet->sessions != 1)
   {
      log_cb(RETRO_LOG_ERROR, "Unsupported number of sessions: %u\n",
            (unsigned)sheet->sessions);
      return 0;
   }
   if (sheet->scrambled)
   {
      log_cb(RETRO_LOG_ERROR,
            "Scrambled CCD data tracks currently not supported.\n");
      return 0;
   }
   if (sheet->toc_entries > MAX_ENTRIES)
   {
      log_cb(RETRO_LOG_ERROR, "Too many TOC entries: %u\n",
            (unsigned)sheet->toc_entries);
      return 0;
   }

   for (i = 0; i < sheet->toc_entries; i++)
   {
      const ccd_entry_t *entry = &sheet->entry[i];
      TOC_Track *track         = NULL;

      if (entry->session != 1)
      {
         log_cb(RETRO_LOG_ERROR,
               "Unsupported TOC entry Session value: %u\n",
               (unsigned)entry->session);
         return 0;
      }

      /* Reference: ECMA-394, page 5-14 */
      if (entry->point >= 1 && entry->point <= 99)
         track = &toc->tracks[entry->point];
      else switch (entry->point)
      {
         case 0xa0:
            toc->first_track = entry->pmin;
            toc->disc_type   = entry->psec;
            break;
         case 0xa1:
            toc->last_track  = entry->pmin;
            break;
         case 0xa2:
            track = &toc->tracks[100];
            break;
         default:
            log_cb(RETRO_LOG_ERROR,
                  "Unsupported TOC entry Point value: %u\n",
                  (unsigned)entry->point);
            return 0;
      }

      if (track)
      {
         track->adr     = entry->adr;
         track->control = entry->control;
         track->lba     = (uint32_t)entry->plba;
         track->valid   = 1;
      }
   }

   if (toc->first_track > 99 || toc->last_track > 99)
   {
      log_cb(RETRO_LOG_ERROR, "Track number out of range in TOC.\n");
      return 0;
   }
   return 1;
}

/* Sectors */

/* Lent until the next call */
static const uint8_t *lend_sub(ccd_image_t *ccd, int32_t sector)
{
   if (ccd->sub.mem)
      return ccd->sub.mem + (size_t)sector * 96;

   if (     sector <  ccd->sub_first
         || sector >= ccd->sub_first + ccd->sub_count)
   {
      ccd->sub_first    = sector;
      ccd->sub_count    = SUB_SECTORS;
      if (ccd->sub_count > ccd->num_sectors - sector)
         ccd->sub_count = ccd->num_sectors - sector;
      cd_file_lend(&ccd->sub, NULL, ccd->sub_window,
            (size_t)ccd->sub_count * 96, (int64_t)sector * 96,
            ccd->sub.size);
   }
   return ccd->sub_window + (sector - ccd->sub_first) * 96;
}

/* There are bad rips around, where Q passes its checksum and is wrong all the
 * same. They cause all sorts of problems, so say so. Does not find every
 * error, and is of no use to repair one. */
static void check_subq(const ccd_image_t *ccd)
{
   int32_t s;
   int32_t prev_lba   = INT_MAX;
   uint8_t prev_track = 0;
   const char *error  = NULL;

   for (s = 0; s < ccd->num_sectors && !error; s++)
   {
      int32_t lba;
      uint8_t track;
      const uint8_t *q = ccd->sub.mem + (size_t)s * 96 + 12;

      if ((q[0] & 0x0f) != ADR_CURPOS || !subq_check_checksum(q))
         continue;

      lba              = AMSF_to_LBA(BCD_to_U8(q[7]), BCD_to_U8(q[8]),
            BCD_to_U8(q[9]));
      track            = BCD_to_U8(q[1]);

      if (     !BCD_is_valid(q[1]) || !BCD_is_valid(q[2])
            || !BCD_is_valid(q[3]) || !BCD_is_valid(q[4])
            || !BCD_is_valid(q[5]) || !BCD_is_valid(q[7])
            || !BCD_is_valid(q[8]) || !BCD_is_valid(q[9])
            || q[4] > 0x59 || q[5] > 0x74 || q[8] > 0x59 || q[9] > 0x74)
         error = "bad BCD or out of range";
      else if (prev_lba != INT_MAX && abs(lba - prev_lba) > 100)
         error = "excessively large jump in position";
      else if (abs(lba - s) > 100)
         error = "position is out of tolerance";
      else if (track < prev_track)
         error = "bad track number";

      prev_lba   = lba;
      prev_track = track;
   }

   if (error)
      log_cb(RETRO_LOG_ERROR, "Garbage subchannel Q data at sector %d: %s\n",
            (int)(s - 1), error);
}

static void ccd_read_raw(cd_image_t *cd, uint8_t *buf, int32_t lba)
{
   const uint8_t *sector;
   ccd_image_t *ccd = (ccd_image_t*)cd;

   if (lba < 0)
      synth_udapp_sector_lba(0xff, &cd->toc, lba, buf);
   else if (lba >= ccd->num_sectors)
      synth_leadout_sector_lba(0xff, &cd->toc, lba, buf);
   else
   {
      sector = cd_file_lend(&ccd->img, &ccd->window, buf, 2352,
            (int64_t)lba * 2352, ccd->img.size);
      if (sector != buf)
         memcpy(buf, sector, 2352);
      subpw_interleave(lend_sub(ccd, lba), buf + 2352);
   }
}

static const uint8_t *ccd_lend_data(cd_image_t *cd, uint8_t *buf,
      int32_t lba, int *bare)
{
   ccd_image_t *ccd = (ccd_image_t*)cd;

   (void)bare;
   if (lba < 0 || lba >= ccd->num_sectors)
      return NULL;
   subpw_interleave(lend_sub(ccd, lba), buf + 2352);
   return cd_file_lend(&ccd->img, &ccd->window, buf, 2352,
         (int64_t)lba * 2352, ccd->img.size);
}

static void ccd_close(cd_image_t *cd)
{
   ccd_image_t *ccd = (ccd_image_t*)cd;
   cd_file_close(&ccd->img);
   cd_file_close(&ccd->sub);
   free(ccd);
}

static int open_beside(cd_file_t *file, const char *path, const char *ext,
      int cache)
{
   char *name = cd_path_sibling(path, ext);
   int ok     = name && cd_file_open(file, name, cache);
   if (!ok)
      log_cb(RETRO_LOG_ERROR, "Cannot open \"%s\".\n", name ? name : ext);
   free(name);
   return ok;
}

cd_image_t *cd_ccd_open(const char *path, int cache)
{
   int64_t len        = 0;
   void *text         = NULL;
   ccd_sheet_t *sheet = (ccd_sheet_t*)calloc(1, sizeof(*sheet));
   ccd_image_t *ccd   = (ccd_image_t*)calloc(1, sizeof(*ccd));
   int ok             = sheet && ccd;

   if (ok && !filestream_read_file(path, &text, &len))
   {
      log_cb(RETRO_LOG_ERROR, "Cannot open \"%s\".\n", path);
      ok = 0;
   }

   ok = ok && parse_sheet(sheet, (char*)text, (size_t)len)
      && make_toc(&ccd->image.toc, sheet);
   free(text);
   free(sheet);

   ok = ok && open_beside(&ccd->img, path, "img", cache);
   if (ok && ccd->img.size % 2352)
   {
      log_cb(RETRO_LOG_ERROR,
            "CCD image size is not evenly divisible by 2352.\n");
      ok = 0;
   }

   ok = ok && open_beside(&ccd->sub, path, "sub", cache);
   if (ok)
   {
      ccd->num_sectors = (int32_t)(ccd->img.size / 2352);
      if (ccd->sub.size != (int64_t)ccd->num_sectors * 96)
      {
         log_cb(RETRO_LOG_ERROR, "CCD SUB file size mismatch.\n");
         ok = 0;
      }
   }

   if (!ok)
   {
      if (ccd)
         ccd_close(&ccd->image);
      return NULL;
   }

   /* Not worth it to read all of the file */
   if (ccd->sub.mem)
      check_subq(ccd);

   ccd->image.close     = ccd_close;
   ccd->image.read_raw  = ccd_read_raw;
   ccd->image.lend_data = ccd_lend_data;
   return &ccd->image;
}
