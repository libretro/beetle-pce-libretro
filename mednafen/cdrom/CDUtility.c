/* Mednafen - Multi-system Emulator
 *
 *  Subchannel Q CRC Code:  Copyright (C) 1998  Andreas Mueller <mueller@daneb.ping.de>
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

#include <string.h>

#include "CDUtility.h"

/* CRC-16 of the Q subchannel */
static const uint16_t subq_crctab[256] = 
{
   0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50A5, 0x60C6, 0x70E7, 0x8108,
   0x9129, 0xA14A, 0xB16B, 0xC18C, 0xD1AD, 0xE1CE, 0xF1EF, 0x1231, 0x0210,
   0x3273, 0x2252, 0x52B5, 0x4294, 0x72F7, 0x62D6, 0x9339, 0x8318, 0xB37B,
   0xA35A, 0xD3BD, 0xC39C, 0xF3FF, 0xE3DE, 0x2462, 0x3443, 0x0420, 0x1401,
   0x64E6, 0x74C7, 0x44A4, 0x5485, 0xA56A, 0xB54B, 0x8528, 0x9509, 0xE5EE,
   0xF5CF, 0xC5AC, 0xD58D, 0x3653, 0x2672, 0x1611, 0x0630, 0x76D7, 0x66F6,
   0x5695, 0x46B4, 0xB75B, 0xA77A, 0x9719, 0x8738, 0xF7DF, 0xE7FE, 0xD79D,
   0xC7BC, 0x48C4, 0x58E5, 0x6886, 0x78A7, 0x0840, 0x1861, 0x2802, 0x3823,
   0xC9CC, 0xD9ED, 0xE98E, 0xF9AF, 0x8948, 0x9969, 0xA90A, 0xB92B, 0x5AF5,
   0x4AD4, 0x7AB7, 0x6A96, 0x1A71, 0x0A50, 0x3A33, 0x2A12, 0xDBFD, 0xCBDC,
   0xFBBF, 0xEB9E, 0x9B79, 0x8B58, 0xBB3B, 0xAB1A, 0x6CA6, 0x7C87, 0x4CE4,
   0x5CC5, 0x2C22, 0x3C03, 0x0C60, 0x1C41, 0xEDAE, 0xFD8F, 0xCDEC, 0xDDCD,
   0xAD2A, 0xBD0B, 0x8D68, 0x9D49, 0x7E97, 0x6EB6, 0x5ED5, 0x4EF4, 0x3E13,
   0x2E32, 0x1E51, 0x0E70, 0xFF9F, 0xEFBE, 0xDFDD, 0xCFFC, 0xBF1B, 0xAF3A,
   0x9F59, 0x8F78, 0x9188, 0x81A9, 0xB1CA, 0xA1EB, 0xD10C, 0xC12D, 0xF14E,
   0xE16F, 0x1080, 0x00A1, 0x30C2, 0x20E3, 0x5004, 0x4025, 0x7046, 0x6067,
   0x83B9, 0x9398, 0xA3FB, 0xB3DA, 0xC33D, 0xD31C, 0xE37F, 0xF35E, 0x02B1,
   0x1290, 0x22F3, 0x32D2, 0x4235, 0x5214, 0x6277, 0x7256, 0xB5EA, 0xA5CB,
   0x95A8, 0x8589, 0xF56E, 0xE54F, 0xD52C, 0xC50D, 0x34E2, 0x24C3, 0x14A0,
   0x0481, 0x7466, 0x6447, 0x5424, 0x4405, 0xA7DB, 0xB7FA, 0x8799, 0x97B8,
   0xE75F, 0xF77E, 0xC71D, 0xD73C, 0x26D3, 0x36F2, 0x0691, 0x16B0, 0x6657,
   0x7676, 0x4615, 0x5634, 0xD94C, 0xC96D, 0xF90E, 0xE92F, 0x99C8, 0x89E9,
   0xB98A, 0xA9AB, 0x5844, 0x4865, 0x7806, 0x6827, 0x18C0, 0x08E1, 0x3882,
   0x28A3, 0xCB7D, 0xDB5C, 0xEB3F, 0xFB1E, 0x8BF9, 0x9BD8, 0xABBB, 0xBB9A,
   0x4A75, 0x5A54, 0x6A37, 0x7A16, 0x0AF1, 0x1AD0, 0x2AB3, 0x3A92, 0xFD2E,
   0xED0F, 0xDD6C, 0xCD4D, 0xBDAA, 0xAD8B, 0x9DE8, 0x8DC9, 0x7C26, 0x6C07,
   0x5C64, 0x4C45, 0x3CA2, 0x2C83, 0x1CE0, 0x0CC1, 0xEF1F, 0xFF3E, 0xCF5D,
   0xDF7C, 0xAF9B, 0xBFBA, 0x8FD9, 0x9FF8, 0x6E17, 0x7E36, 0x4E55, 0x5E74,
   0x2E93, 0x3EB2, 0x0ED1, 0x1EF0
};

static uint16_t subq_crc(const uint8_t *q)
{
   unsigned i;
   uint16_t crc = 0;

   for (i = 0; i < 10; i++)
      crc = (uint16_t)(subq_crctab[(crc >> 8) ^ q[i]] ^ (crc << 8));
   return (uint16_t)~crc;
}

int subq_check_checksum(const uint8_t *q)
{
   return subq_crc(q) == ((q[10] << 8) | q[11]);
}

void subq_generate_checksum(uint8_t *q)
{
   uint16_t crc = subq_crc(q);
   q[10]        = (uint8_t)(crc >> 8);
   q[11]        = (uint8_t)crc;
}

void subpw_interleave(const uint8_t *in_buf, uint8_t *out_buf)
{
   unsigned d, i;

   /* Each group of eight bytes out is a bit from each of eight bytes in: an
    * 8x8 transpose */
   for(d = 0; d < 12; d++)
   {
      uint64_t t;
      uint64_t x = 0;

      for(i = 0; i < 8; i++)
         x = (x << 8) | in_buf[i * 12 + d];

      t  = (x ^ (x >>  7)) & 0x00AA00AA00AA00AAULL;
      x ^= t ^ (t <<  7);
      t  = (x ^ (x >> 14)) & 0x0000CCCC0000CCCCULL;
      x ^= t ^ (t << 14);
      t  = (x ^ (x >> 28)) & 0x00000000F0F0F0F0ULL;
      x ^= t ^ (t << 28);

      for(i = 0; i < 8; i++)
         out_buf[d * 8 + i] = (uint8_t)(x >> (56 - i * 8));
   }
}

void subq_position(uint8_t *q, uint8_t control, uint8_t track, uint8_t index,
      uint32_t relative, int32_t lba)
{
   uint32_t aba = LBA_to_ABA(lba);

   q[0] = (uint8_t)(ADR_CURPOS | (control << 4));
   q[1] = track;
   q[2] = index;
   q[3] = U8_to_BCD((uint8_t)(relative / 75 / 60));
   q[4] = U8_to_BCD((uint8_t)((relative / 75) % 60));
   q[5] = U8_to_BCD((uint8_t)(relative % 75));
   q[6] = 0;
   q[7] = U8_to_BCD((uint8_t)(aba / 75 / 60));
   q[8] = U8_to_BCD((uint8_t)((aba / 75) % 60));
   q[9] = U8_to_BCD((uint8_t)(aba % 75));
   subq_generate_checksum(q);
}

void subpw_from_q(const uint8_t *q, int pause, uint8_t *pw)
{
   unsigned i;
   const uint8_t p = pause ? 0x80 : 0;

   for (i = 0; i < 96; i++)
      pw[i] = (uint8_t)(((q[i >> 3] >> (7 - (i & 7))) & 1) << 6) | p;
}

/* The subchannels at the end say whether it is a data sector. Mode 0xff is a
 * guess from the type of the disc. */
static void synth_sector(uint8_t mode, const TOC *toc, int32_t lba,
      uint8_t *buf)
{
   memset(buf, 0, 2352);

   if (!(buf[2352 + 1] & 0x40))
      return;

   if (mode == 0xff)
      mode = (toc->disc_type == DISC_TYPE_CD_XA
            || toc->disc_type == DISC_TYPE_CD_I) ? 2 : 1;

   if (mode == 1)
      encode_mode1_sector(LBA_to_ABA(lba), buf);
   else if (mode == 2)
   {
      buf[12 +  6] = 0x20;
      buf[12 + 10] = 0x20;
      encode_mode2_form2_sector(LBA_to_ABA(lba), buf);
   }
   else
      encode_mode0_sector(LBA_to_ABA(lba), buf);
}

/* The control field of the leadout is not always set right, so that of the
 * last track counts as well. Noise after an audio track is benign, but audio
 * after a data track is not. */
void synth_leadout_sector_lba(uint8_t mode, const TOC *toc, int32_t lba,
      uint8_t *buf)
{
   uint8_t q[12];
   uint8_t control = toc->tracks[100].control;

   if (toc->tracks[toc->last_track].valid)
      control |= toc->tracks[toc->last_track].control & SUBQ_CTRLF_DATA;
   else if (toc->disc_type == DISC_TYPE_CD_I)
      control |= SUBQ_CTRLF_DATA;

   subq_position(q, control, 0xaa, 0x01, lba - toc->tracks[100].lba, lba);
   subpw_from_q(q, 1, buf + 2352);
   synth_sector(mode, toc, lba, buf);
}

/* ISO/IEC 10149:1995 (E): 20.2 */
void synth_udapp_sector_lba(uint8_t mode, const TOC *toc, int32_t lba,
      uint8_t *buf)
{
   uint8_t q[12];
   uint8_t control = 0;

   if (toc->disc_type == DISC_TYPE_CD_I && toc->first_track > 1)
      control = SUBQ_CTRLF_DATA;
   else if (toc->tracks[toc->first_track].valid)
      control = toc->tracks[toc->first_track].control;

   subq_position(q, control, U8_to_BCD(toc->first_track), 0x00,
         lba < 0 ? -1 - lba : lba, lba);
   subpw_from_q(q, 1, buf + 2352);
   synth_sector(mode, toc, lba, buf);
}

int toc_find_track(const TOC *toc, uint32_t lba)
{
   int track;
   int last = 0;

   for (track = 1; track <= 100; track++)
   {
      if (!toc->tracks[track].valid)
         continue;
      if (lba < toc->tracks[track].lba)
         break;
      last = track;
   }
   return last;
}
