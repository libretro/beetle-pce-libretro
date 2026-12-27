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


#include <string.h>

#include "../mednafen.h"
#include "scsicd.h"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define SCSICD_SSE2
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(__ARM_NEON__)
#define SCSICD_NEON
#include <arm_neon.h>
#elif defined(_M_ARM64)
#define SCSICD_NEON
#include <arm64_neon.h>
#endif

#define LED_CD 1

/* A sector goes in when it is empty */
#define DIN_SIZE 2048

typedef struct
{
   uint8_t data[DIN_SIZE];
   uint32_t read_pos;
   uint32_t in_count;
} din_t;

/* These numbers are in states */
enum
{
   PHASE_BUS_FREE   = 0,
   PHASE_COMMAND    = 1,
   PHASE_DATA_IN    = 2,
   PHASE_STATUS     = 4,
   PHASE_MESSAGE_IN = 5
};

enum
{
   CDDASTATUS_PAUSED  = -1,
   CDDASTATUS_STOPPED = 0,
   CDDASTATUS_PLAYING = 1
};

enum
{
   PLAYMODE_SILENT = 0,
   PLAYMODE_NORMAL,
   PLAYMODE_INTERRUPT,
   PLAYMODE_LOOP
};

/* Of the subchannel Q data. 2 is the catalog number and 3 the ISRC. */
#define QMODE_TIME 1

typedef struct
{
   bool last_RST_signal;

   uint8_t message_pending;
   bool status_sent, message_sent;

   /* For REQUEST SENSE */
   uint8_t key_pending, asc_pending, ascq_pending, fru_pending;

   uint8_t command_buffer[256];
   uint8_t command_buffer_pos;

   /* Whether everything to transfer has reached the FIFO */
   bool data_transfer_done;

   bool DiscChanged;

   uint8_t SubQBuf[4][0xC];     /* The most recent of each mode */
   uint8_t SubQBuf_Last[0xC];   /* The most recent of any mode */
   uint8_t SubPWBuf[96];
} scsicd_t;

typedef struct
{
   uint8_t PlayMode;
   int8_t CDDAStatus;

   int16_t CDDASectorBuffer[1176 + 48]; /* The samples and 96 bytes of subchannels */
   uint32_t CDDAReadPos;                /* 588 is at the end */

   int64_t CDDADiv;             /* Clocks to the next sample, 20 bit fraction */
   int64_t CDDADivAcc;
   int32_t volume;              /* 32768 is 1.0 */

   int16_t OversampleBuffer[2][0x10 * 2];       /* Both halves are the same */
   uint32_t OversamplePos;

   int16_t sr[2];
   float DeemphState[2][2];
} cdda_t;

scsicd_bus_t cd_bus;

static scsicd_t cd;
static cdda_t cdda;
static din_t din_fifo;

static uint32_t CD_DATA_TRANSFER_RATE;
static uint32_t System_Clock;
static mixer_t *mixer;

static cd_image_t *Cur_Disc;
static bool TrayOpen;
static TOC toc;

static int32_t lastts;
static int64_t monotonic_timestamp;
static int64_t pce_lastsapsp_timestamp;

static uint32_t read_sec_start;
static uint32_t read_sec;
static uint32_t read_sec_end;

static int32_t CDReadTimer;
static uint32_t SectorAddr;
static uint32_t SectorCount;

static uint32_t CurrentPhase;

static void din_flush(void)
{
   din_fifo.read_pos = 0;
   din_fifo.in_count = 0;
}

/* The caller makes sure that there is room */
static void din_write(const uint8_t *data, uint32_t len)
{
   const uint32_t pos = (din_fifo.read_pos + din_fifo.in_count) & (DIN_SIZE - 1);
   uint32_t run       = DIN_SIZE - pos;

   if (run > len)
      run = len;

   memcpy(din_fifo.data + pos, data, run);
   memcpy(din_fifo.data, data + run, len - run);
   din_fifo.in_count += len;
}

static uint8_t din_read(void)
{
   const uint8_t ret = din_fifo.data[din_fifo.read_pos];

   din_fifo.read_pos = (din_fifo.read_pos + 1) & (DIN_SIZE - 1);
   din_fifo.in_count--;
   return ret;
}

static void SetREQ(int set)
{
   SCSICD_Signal(SCSICD_REQ_mask, set);
}

static void ChangePhase(uint32_t new_phase)
{
   static const uint8_t signals[6] =
   {
      0,
      SCSICD_BSY_mask | SCSICD_CD_mask | SCSICD_REQ_mask,
      SCSICD_BSY_mask | SCSICD_IO_mask,
      0,
      SCSICD_BSY_mask | SCSICD_CD_mask | SCSICD_IO_mask | SCSICD_REQ_mask,
      SCSICD_BSY_mask | SCSICD_CD_mask | SCSICD_IO_mask | SCSICD_REQ_mask | SCSICD_MSG_mask
   };

   cd_bus.signals = (cd_bus.signals & ~(uint32_t)(SCSICD_BSY_mask
            | SCSICD_CD_mask | SCSICD_IO_mask | SCSICD_REQ_mask
            | SCSICD_MSG_mask)) | signals[new_phase];
   CurrentPhase   = new_phase;

   if (new_phase == PHASE_BUS_FREE)
      CDIRQ(SCSICD_IRQ_DATA_TRANSFER_DONE, 0);
}

static void cdda_clear_filters(void)
{
   memset(cdda.sr, 0, sizeof(cdda.sr));
   memset(cdda.OversampleBuffer, 0, sizeof(cdda.OversampleBuffer));
   memset(cdda.DeemphState, 0, sizeof(cdda.DeemphState));
}

static NO_INLINE void VirtualReset(void)
{
   din_flush();

   CDReadTimer             = 0;
   pce_lastsapsp_timestamp = monotonic_timestamp;

   SectorAddr              = 0;
   SectorCount             = 0;
   read_sec_start          = 0;
   read_sec                = 0;
   read_sec_end            = ~(uint32_t)0;

   cdda.PlayMode           = PLAYMODE_SILENT;
   cdda.CDDAReadPos        = 0;
   cdda.CDDAStatus         = CDDASTATUS_STOPPED;
   cdda.CDDADiv            = 0;
   cdda.OversamplePos      = 0;
   cdda_clear_filters();

   ChangePhase(PHASE_BUS_FREE);
}

void SCSICD_Power(int32_t system_timestamp)
{
   memset(&cd, 0, sizeof(cd));
   memset(&cd_bus, 0, sizeof(cd_bus));

   monotonic_timestamp = system_timestamp;

   if (Cur_Disc && !TrayOpen)
      toc = *cd_image_toc(Cur_Disc);

   VirtualReset();
}

static void GenSubQFromSubPW(void)
{
   unsigned i;
   uint8_t q[0xC];

   for (i = 0; i < 0xC; i++)
   {
      const uint8_t *pw = cd.SubPWBuf + i * 8;

      q[i] = ((pw[0] & 0x40) << 1) |  (pw[1] & 0x40)
           | ((pw[2] & 0x40) >> 1) | ((pw[3] & 0x40) >> 2)
           | ((pw[4] & 0x40) >> 3) | ((pw[5] & 0x40) >> 4)
           | ((pw[6] & 0x40) >> 5) | ((pw[7] & 0x40) >> 6);
   }

   if (subq_check_checksum(q))
   {
      const uint8_t adr = q[0] & 0xF;

      memcpy(cd.SubQBuf_Last, q, 0xC);

      if (adr <= 0x3)
         memcpy(cd.SubQBuf[adr], q, 0xC);
   }
}

#define SENSEKEY_NOT_READY       0x2
#define SENSEKEY_MEDIUM_ERROR    0x3
#define SENSEKEY_ILLEGAL_REQUEST 0x5
#define SENSEKEY_UNIT_ATTENTION  0x6

/* The additional sense code. Those of NEC have no qualifier. */
#define NSE_NO_DISC              0x0B   /* The tray is closed */
#define NSE_TRAY_OPEN            0x0D
#define NSE_HEADER_READ_ERROR    0x16
#define NSE_NOT_DATA_TRACK       0x1D
#define NSE_INVALID_COMMAND      0x20
#define NSE_INVALID_PARAMETER    0x22
#define NSE_END_OF_VOLUME        0x25
#define NSE_DISC_CHANGED         0x28
#define NSE_AUDIO_NOT_PLAYING    0x2C

#define ASC_UNRECOVERED_READ     0x11
#define ASCQ_LEC_UNCORRECTABLE   0x05

static void SendStatus(uint8_t status)
{
   if (din_fifo.in_count)
      din_flush();

   cd.message_pending = 0x00;
   cd.status_sent     = false;
   cd.message_sent    = false;
   cd_bus.DB          = status;

   ChangePhase(PHASE_STATUS);
}

static void SendGood(void)
{
   SendStatus(0x00);
}

static void SendError(uint8_t key, uint8_t asc, uint8_t ascq)
{
   cd.key_pending  = key;
   cd.asc_pending  = asc;
   cd.ascq_pending = ascq;
   cd.fru_pending  = 0x00;

   SendStatus(0x01);
}

static void DoSimpleDataIn(const uint8_t *data_in, uint32_t len)
{
   din_write(data_in, len);
   cd.data_transfer_done = true;
   ChangePhase(PHASE_DATA_IN);
}

void SCSICD_SetDisc(bool new_tray_open, cd_image_t *disc,
      bool no_emu_side_effects)
{
   Cur_Disc = disc;

   if (TrayOpen && !new_tray_open && disc)
   {
      toc = *cd_image_toc(disc);

      if (!no_emu_side_effects)
      {
         memset(cd.SubQBuf, 0, sizeof(cd.SubQBuf));
         memset(cd.SubQBuf_Last, 0, sizeof(cd.SubQBuf_Last));
         cd.DiscChanged = true;
      }
   }

   TrayOpen = new_tray_open;
}

static void DoTESTUNITREADY(const uint8_t *cdb)
{
   SendGood();
}

static void DoREQUESTSENSE(const uint8_t *cdb)
{
   uint8_t sense[18];

   memset(sense, 0, sizeof(sense));
   sense[0]        = 0x70;      /* Not SCSI compliant */
   sense[2]        = cd.key_pending;
   sense[7]        = 0x0A;
   sense[12]       = cd.asc_pending;
   sense[13]       = cd.ascq_pending;
   sense[14]       = cd.fru_pending;

   DoSimpleDataIn(sense, sizeof(sense));

   cd.key_pending  = 0;
   cd.asc_pending  = 0;
   cd.ascq_pending = 0;
   cd.fru_pending  = 0;
}

static int32_t sector_clocks(unsigned sectors)
{
   return (int32_t)((uint64_t)sectors * 2048 * System_Clock
         / CD_DATA_TRANSFER_RATE);
}

static void DoREAD6(const uint8_t *cdb)
{
   int track;
   const uint32_t sa = ((cdb[1] & 0x1F) << 16) | (cdb[2] << 8) | cdb[3];
   /* TODO: Confirm that the PCE also takes 0 for 256; the PC-FX does. */
   const uint32_t sc = cdb[4] ? cdb[4] : 256;

   /* The lead-out itself is let through, another off-by-one of the drive */
   if (     sa > toc.tracks[100].lba
         || !(track = toc_find_track(&toc, sa)))
   {
      SendError(SENSEKEY_ILLEGAL_REQUEST, NSE_END_OF_VOLUME, 0);
      return;
   }

   if (!(toc.tracks[track].control & 0x4))
   {
      SendError(SENSEKEY_MEDIUM_ERROR, NSE_NOT_DATA_TRACK, 0);
      return;
   }

   SectorAddr      = sa;
   SectorCount     = sc;
   CDReadTimer     = sector_clocks(3);
   cdda.CDDAStatus = CDDASTATUS_STOPPED;
}

/* What $D8 and $D9 give as a position */
static uint32_t cdb_position(const uint8_t *cdb)
{
   int track;

   switch (cdb[9] & 0xC0)
   {
      case 0x40:
         return AMSF_to_LBA(BCD_to_U8(cdb[2]), BCD_to_U8(cdb[3]),
               BCD_to_U8(cdb[4]));

      case 0x80:
         track = BCD_to_U8(cdb[2]);
         if (!track)
            track = 1;
         else if (track > toc.last_track)
            track = 100;
         return toc.tracks[track].lba;
   }

   return ((uint32_t)cdb[3] << 16) | (cdb[4] << 8) | cdb[5];
}

/* $D8, Set Audio Playback Start Position */
static void DoSAPSP(const uint8_t *cdb)
{
   const uint32_t start  = cdb_position(cdb);
   const int64_t elapsed = monotonic_timestamp - pce_lastsapsp_timestamp;

   pce_lastsapsp_timestamp = monotonic_timestamp;

   /* Playback goes on if it is told the same again within 190 ms */
   if (     cdda.CDDAStatus != CDDASTATUS_PLAYING
         || start != read_sec_start
         || elapsed * 1000 / System_Clock >= 190)
   {
      read_sec         = start;
      read_sec_start   = start;
      read_sec_end     = toc.tracks[100].lba;
      cdda.CDDAReadPos = 588;

      if (cdb[1])
      {
         cdda.PlayMode   = PLAYMODE_NORMAL;
         cdda.CDDAStatus = CDDASTATUS_PLAYING;
      }
      else
      {
         cdda.PlayMode   = PLAYMODE_SILENT;
         cdda.CDDAStatus = CDDASTATUS_PAUSED;
      }
   }

   SendGood();
   CDIRQ(SCSICD_IRQ_DATA_TRANSFER_DONE, 1);
}

/* $D9, Set Audio Playback End Position */
static void DoSAPEP(const uint8_t *cdb)
{
   /* TODO: Confirm these, and check the mode mask. */
   static const uint8_t modes[4] =
   {
      PLAYMODE_SILENT, PLAYMODE_LOOP, PLAYMODE_INTERRUPT, PLAYMODE_NORMAL
   };

   read_sec_end    = cdb_position(cdb);
   cdda.PlayMode   = modes[(cdb[1] < 3) ? cdb[1] : 3];
   cdda.CDDAStatus = cdb[1] ? CDDASTATUS_PLAYING : CDDASTATUS_STOPPED;

   SendGood();
}

/* $DA */
static void DoPAUSE(const uint8_t *cdb)
{
   if (cdda.CDDAStatus == CDDASTATUS_STOPPED)
   {
      SendError(SENSEKEY_ILLEGAL_REQUEST, NSE_AUDIO_NOT_PLAYING, 0);
      return;
   }

   cdda.CDDAStatus = CDDASTATUS_PAUSED;
   SendGood();
}

/* $DD, Read Subchannel Q */
static void DoREADSUBQ(const uint8_t *cdb)
{
   uint8_t data_in[10];
   const uint8_t *q = cd.SubQBuf[QMODE_TIME];

   data_in[0] = (cdda.CDDAStatus == CDDASTATUS_PAUSED) ? 2
      : (cdda.CDDAStatus == CDDASTATUS_PLAYING) ? 0 : 3;
   data_in[1] = 0;
   memcpy(data_in + 2, q + 1, 5);       /* Track, index, relative MSF */
   memcpy(data_in + 7, q + 7, 3);       /* Absolute MSF */

   DoSimpleDataIn(data_in, sizeof(data_in));
}

/* $DE, Get Directory Info.
 * The lengths of the answers, and what mode 3 does, are not confirmed. */
static void DoGETDIRINFO(const uint8_t *cdb)
{
   int track = 100;
   uint8_t m, s, f;
   uint8_t data_in[4];

   if (cdb[1] == 2)
   {
      if (cdb[2] != 0xAA)
         track = BCD_to_U8(cdb[2]);

      if (!track)
         track = 1;
      else if (track > 99 && cdb[2] != 0xAA)
      {
         SendError(SENSEKEY_ILLEGAL_REQUEST, NSE_INVALID_PARAMETER, 0);
         return;
      }
   }
   else if (cdb[1] != 1)
   {
      data_in[0] = U8_to_BCD(toc.first_track);
      data_in[1] = U8_to_BCD(toc.last_track);
      DoSimpleDataIn(data_in, 2);
      return;
   }

   LBA_to_AMSF(toc.tracks[track].lba, &m, &s, &f);

   data_in[0] = U8_to_BCD(m);
   data_in[1] = U8_to_BCD(s);
   data_in[2] = U8_to_BCD(f);
   data_in[3] = toc.tracks[track].control;
   DoSimpleDataIn(data_in, (cdb[1] == 1) ? 3 : 4);
}

typedef struct
{
   uint8_t cmd;
   uint8_t requires_medium;
   void (*func)(const uint8_t *cdb);
} command_t;

static const command_t commands[] =
{
   { 0x00, 1, DoTESTUNITREADY },
   { 0x03, 0, DoREQUESTSENSE },
   { 0x08, 1, DoREAD6 },
   { 0xD8, 1, DoSAPSP },
   { 0xD9, 1, DoSAPEP },
   { 0xDA, 1, DoPAUSE },
   { 0xDD, 1, DoREADSUBQ },
   { 0xDE, 1, DoGETDIRINFO },
   { 0xFF, 0, NULL }
};

static NO_INLINE void RunCommand(const uint8_t *cdb)
{
   const command_t *command = commands;
   const int was_playing    = (cdda.CDDAStatus == CDDASTATUS_PLAYING);

   while (command->func && command->cmd != cdb[0])
      command++;

   if (!command->func)
      SendError(SENSEKEY_ILLEGAL_REQUEST, NSE_INVALID_COMMAND, 0);
   else if (command->requires_medium && TrayOpen)
      SendError(SENSEKEY_NOT_READY, NSE_TRAY_OPEN, 0);
   else if (command->requires_medium && !Cur_Disc)
      SendError(SENSEKEY_NOT_READY, NSE_NO_DISC, 0);
   else if (command->requires_medium && cd.DiscChanged)
   {
      SendError(SENSEKEY_UNIT_ATTENTION, NSE_DISC_CHANGED, 0);
      cd.DiscChanged = false;
   }
   else
   {
      command->func(cdb);

      if (!was_playing && cdda.CDDAStatus == CDDASTATUS_PLAYING)
         cdda_clear_filters();
   }
}

void SCSICD_ResetTS(uint32_t ts_base)
{
   lastts = ts_base;
}

void SCSICD_GetCDDAValues(int16_t *left, int16_t *right)
{
   *left  = cdda.CDDAStatus ? cdda.sr[0] : 0;
   *right = cdda.CDDAStatus ? cdda.sr[1] : 0;
}

/* The sum of the absolute values of either is 59076, which times -32768 still
 * fits in 32 bits. */
static const int16_t OversampleFilter[2][0x10] =
{
   {   -82,  217, -463,  877, -1562, 2783, -5661, 29464,  9724, -3844, 2074, -1176,  645, -323, 138, -43 },
   {   -43,  138, -323,  645, -1176, 2074, -3844,  9724, 29464, -5661, 2783, -1562,  877, -463, 217, -82 }
};

/* The low 32 bits of t / 3, without the 64-bit division that a 32-bit CPU
 * calls a function for: take off the remainder, and what is left can be
 * divided exactly by multiplying. */
static INLINE uint32_t div3(uint64_t t)
{
   const uint32_t lo = (uint32_t)t;
   const uint32_t hi = (uint32_t)(t >> 32);

   return (lo - (lo % 3 + hi % 3) % 3) * 0xAAAAAAABU;
}

/* Reads the next sector to play. Returns 0 if playback has come to an end. */
static int cdda_next_sector(void)
{
   uint8_t *sector = (uint8_t*)cdda.CDDASectorBuffer;

   if (read_sec >= read_sec_end)
   {
      if (cdda.PlayMode == PLAYMODE_LOOP)
         read_sec = read_sec_start;
      else
      {
         cdda.CDDAStatus = CDDASTATUS_STOPPED;
         if (cdda.PlayMode == PLAYMODE_INTERRUPT)
            CDIRQ(SCSICD_IRQ_DATA_TRANSFER_DONE, 1);
         return 0;
      }
   }

   if (read_sec >= toc.tracks[100].lba || TrayOpen || !Cur_Disc)
   {
      cdda.CDDAStatus = CDDASTATUS_STOPPED;
      return 0;
   }

   cdda.CDDAReadPos = 0;

   cd_image_read_raw(Cur_Disc, sector, read_sec++);
   memcpy(cd.SubPWBuf, sector + 2352, 96);
#ifdef MSB_FIRST
   Endian_A16_Swap(sector, 588 * 2);
#endif
   GenSubQFromSubPW();

   /* Without pre-emphasis, its filter starts over */
   if (!(cd.SubQBuf_Last[0] & 0x10))
      memset(cdda.DeemphState, 0, sizeof(cdda.DeemphState));

   return 1;
}

static INLINE void cdda_oversample(int32_t *out, const int16_t *f,
      const int16_t *l, const int16_t *r)
{
#if defined(SCSICD_SSE2)
   const __m128i f0 = _mm_loadu_si128((const __m128i*)f);
   const __m128i f1 = _mm_loadu_si128((const __m128i*)(f + 8));
   const __m128i a  = _mm_add_epi32(
         _mm_madd_epi16(f0, _mm_loadu_si128((const __m128i*)l)),
         _mm_madd_epi16(f1, _mm_loadu_si128((const __m128i*)(l + 8))));
   const __m128i b  = _mm_add_epi32(
         _mm_madd_epi16(f0, _mm_loadu_si128((const __m128i*)r)),
         _mm_madd_epi16(f1, _mm_loadu_si128((const __m128i*)(r + 8))));
   const __m128i s  = _mm_add_epi32(_mm_unpacklo_epi32(a, b),
         _mm_unpackhi_epi32(a, b));

   _mm_storel_epi64((__m128i*)out, _mm_add_epi32(s, _mm_srli_si128(s, 8)));
#elif defined(SCSICD_NEON)
   const int16x8_t f0 = vld1q_s16(f);
   const int16x8_t f1 = vld1q_s16(f + 8);
   const int16x8_t l0 = vld1q_s16(l);
   const int16x8_t l1 = vld1q_s16(l + 8);
   const int16x8_t r0 = vld1q_s16(r);
   const int16x8_t r1 = vld1q_s16(r + 8);
   int32x4_t a        = vmull_s16(vget_low_s16(f0), vget_low_s16(l0));
   int32x4_t b        = vmull_s16(vget_low_s16(f0), vget_low_s16(r0));

   a = vmlal_s16(a, vget_high_s16(f0), vget_high_s16(l0));
   b = vmlal_s16(b, vget_high_s16(f0), vget_high_s16(r0));
   a = vmlal_s16(a, vget_low_s16(f1), vget_low_s16(l1));
   b = vmlal_s16(b, vget_low_s16(f1), vget_low_s16(r1));
   a = vmlal_s16(a, vget_high_s16(f1), vget_high_s16(l1));
   b = vmlal_s16(b, vget_high_s16(f1), vget_high_s16(r1));

   vst1_s32(out, vpadd_s32(vadd_s32(vget_low_s32(a), vget_high_s32(a)),
            vadd_s32(vget_low_s32(b), vget_high_s32(b))));
#else
   unsigned i;
   int32_t a = 0, b = 0;

   for (i = 0; i < 0x10; i++)
   {
      a += f[i] * l[i];
      b += f[i] * r[i];
   }

   out[0] = a;
   out[1] = b;
#endif
}

/* With both filters, one after the other */
static INLINE void cdda_oversample_both(int32_t *out, const int16_t *l,
      const int16_t *r)
{
#if defined(SCSICD_SSE2)
#define FILTER(n)  _mm_loadu_si128((const __m128i*)OversampleFilter[0] + (n))
#define SUM(a, b, n) _mm_add_epi32(_mm_madd_epi16(a, FILTER(n)), \
      _mm_madd_epi16(b, FILTER((n) + 1)))
   const __m128i l0 = _mm_loadu_si128((const __m128i*)l);
   const __m128i l1 = _mm_loadu_si128((const __m128i*)(l + 8));
   const __m128i r0 = _mm_loadu_si128((const __m128i*)r);
   const __m128i r1 = _mm_loadu_si128((const __m128i*)(r + 8));
   const __m128i a  = SUM(l0, l1, 0);
   const __m128i b  = SUM(r0, r1, 0);
   const __m128i c  = SUM(l0, l1, 2);
   const __m128i d  = SUM(r0, r1, 2);
   const __m128i ab = _mm_add_epi32(_mm_unpacklo_epi32(a, b),
         _mm_unpackhi_epi32(a, b));
   const __m128i cd = _mm_add_epi32(_mm_unpacklo_epi32(c, d),
         _mm_unpackhi_epi32(c, d));

   _mm_storeu_si128((__m128i*)out, _mm_add_epi32(_mm_unpacklo_epi64(ab, cd),
            _mm_unpackhi_epi64(ab, cd)));
#undef SUM
#undef FILTER
#else
   cdda_oversample(out, OversampleFilter[0], l, r);
   cdda_oversample(out + 2, OversampleFilter[1], l, r);
#endif
}

/* Not totally correct, but much better than nothing, and no known disc for the
 * PC Engine uses pre-emphasis. */
static void cdda_deemphasis(int32_t *sample)
{
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      float *state = cdda.DeemphState[i];
      float v      = sample[i] * 0.35971507338824012f;

      state[1]     = (state[0] - 0.4316395666f * v) + (0.7955522347f * state[1]);
      state[0]     = v;
      v            = state[1];

      /* The largest that also fits in an integer */
      if (!(v < 2147483520.0f))
         v = 2147483520.0f;
      if (v < -2147483648.0f)
         v = -2147483648.0f;

      sample[i]    = (int32_t)v;
   }
}

/* The mixer runs at 1/12th of the clock, and takes a fraction of 16 bits. That
 * is this much with the 20 bits here. */
#define TIME_UNIT (12 << 4)

/* Samples of the disc that are done at a time */
#define CDDA_BLOCK 16

static INLINE int32_t cdda_scale(int32_t sample, int32_t volume)
{
   return (int32_t)(((int64_t)sample * volume) >> 16);
}

/* Subchannels come with every sixth sample. */
static INLINE void cdda_subchannel(uint32_t read_pos)
{
   if (!(read_pos % 6))
   {
      const int subindex = (int)(read_pos / 6) - 2;

      StuffSubchannel((subindex >= 0) ? cd.SubPWBuf[subindex] : 0, subindex);
   }
}

/* Data is not put out as audio, going by the last valid sub-Q */
static INLINE bool cdda_audible(void)
{
   return !(cd.SubQBuf_Last[0] & 0x40) && cdda.PlayMode != PLAYMODE_SILENT;
}

/* Puts out both halves of so many samples of the disc, all from one sector, and
 * without pre-emphasis. The times are those of the halves. */
static void cdda_run_block(unsigned count, const uint32_t *times)
{
   /* What came before, and the new ones */
   int16_t history[2][0x10 + CDDA_BLOCK];
   int32_t out[4];
   unsigned i, ch;
   const unsigned at     = cdda.OversamplePos >> 1;
   const int32_t volume  = cdda.volume;
   const int16_t *from   = cdda.CDDASectorBuffer + cdda.CDDAReadPos * 2;

   for (i = 0; i < count; i++)
      cdda_subchannel(cdda.CDDAReadPos + i);

   for (ch = 0; ch < 2; ch++)
   {
      int16_t *to    = history[ch] + 0xF;
      int16_t *ring  = cdda.OversampleBuffer[ch];

      memcpy(history[ch], ring + ((at + 1) & 0xF), 0x10 * sizeof(int16_t));

      if (cdda_audible())
      {
         for (i = 0; i < count; i++)
            to[i]    = from[i * 2 + ch];
         cdda.sr[ch] = to[count - 1];
      }
      else
         for (i = 0; i < count; i++)
            to[i]    = cdda.sr[ch];

      for (i = 0; i < count; i++)
      {
         const unsigned place = (at + i) & 0xF;
         ring[place]          = to[i];
         ring[place + 0x10]   = to[i];
      }
   }

   for (i = 0; i < count; i++)
   {
      int32_t a, b, c, d;

      cdda_oversample_both(out, history[0] + i, history[1] + i);
      a = cdda_scale(out[0], volume);
      b = cdda_scale(out[1], volume);
      c = cdda_scale(out[2], volume);
      d = cdda_scale(out[3], volume);
      if (a | b | c | d)
         mixer_add_cdda_pair(mixer, times + i * 2, a, b, c, d);
   }

   cdda.CDDAReadPos    += count;
   cdda.OversamplePos   = (cdda.OversamplePos + count * 2) & 0x1F;
}

/* Not inline, and neither are the next ones that take long: SCSICD_Run() is
 * called for each byte, and would save registers for them every time. */
static NO_INLINE void RunCDDA(uint32_t system_timestamp, int32_t run_time)
{
   uint64_t t;
   uint32_t time, rest;
   const uint32_t step_time = (uint32_t)cdda.CDDADivAcc / TIME_UNIT;
   const uint32_t step_rest = (uint32_t)cdda.CDDADivAcc % TIME_UNIT;

   cdda.CDDADiv -= (int64_t)run_time << 20;
   if (cdda.CDDADiv > 0)
      return;

   /* The first one takes a division, and the others go on from there. */
   t             = ((uint64_t)system_timestamp << 20) + cdda.CDDADiv;
   time          = div3(t >> 6);
   rest          = (uint32_t)t - time * TIME_UNIT;

   while (cdda.CDDADiv <= 0)
   {
      uint32_t times[CDDA_BLOCK * 2];
      int32_t sample[2];
      unsigned count     = 0;
      unsigned most      = 1;
      const unsigned pos = cdda.OversamplePos;

      if (!(pos & 1))
      {
         if (cdda.CDDAReadPos == 588 && !cdda_next_sector())
         {
            cdda.CDDADiv += cdda.CDDADivAcc;
            return;
         }

         if (!(cd.SubQBuf_Last[0] & 0x10))
         {
            most    = (588 - cdda.CDDAReadPos) * 2;
            if (most > CDDA_BLOCK * 2)
               most = CDDA_BLOCK * 2;
         }
      }

      /* Those that are due by now */
      do
      {
         times[count++] = time;
         cdda.CDDADiv  += cdda.CDDADivAcc;
         time          += step_time;
         rest          += step_rest;
         if (rest >= TIME_UNIT)
         {
            rest       -= TIME_UNIT;
            time++;
         }
      } while (cdda.CDDADiv <= 0 && count < most);

      if (count > 1)
      {
         cdda_run_block(count / 2, times);
         if (!(count & 1))
            continue;

         /* The first half of one more */
         times[0] = times[count - 1];
      }

      {
         const unsigned now = cdda.OversamplePos;
         const unsigned at  = now >> 1;

         if (!(now & 1))
         {
            const uint32_t read_pos = cdda.CDDAReadPos++;

            cdda_subchannel(read_pos);

            if (cdda_audible())
            {
               cdda.sr[0] = cdda.CDDASectorBuffer[read_pos * 2];
               cdda.sr[1] = cdda.CDDASectorBuffer[read_pos * 2 + 1];
            }

            cdda.OversampleBuffer[0][at]        = cdda.sr[0];
            cdda.OversampleBuffer[0][at + 0x10] = cdda.sr[0];
            cdda.OversampleBuffer[1][at]        = cdda.sr[1];
            cdda.OversampleBuffer[1][at + 0x10] = cdda.sr[1];
         }

         cdda_oversample(sample, OversampleFilter[now & 1],
               cdda.OversampleBuffer[0] + ((at + 1) & 0xF),
               cdda.OversampleBuffer[1] + ((at + 1) & 0xF));

         sample[0] = cdda_scale(sample[0], cdda.volume);
         sample[1] = cdda_scale(sample[1], cdda.volume);

         if (MDFN_UNLIKELY(cd.SubQBuf_Last[0] & 0x10))
            cdda_deemphasis(sample);

         if (sample[0] | sample[1])
            mixer_add_cdda(mixer, times[0], sample[0], sample[1]);

         cdda.OversamplePos = (now + 1) & 0x1F;
      }
   }
}

static NO_INLINE void ReadSector(void)
{
   int mode;
   const uint8_t *data;
   uint8_t sector[CD_SECTOR_SIZE];

   if (din_fifo.in_count)
   {
      CDReadTimer += sector_clocks(1);
      return;
   }

   if (TrayOpen)
   {
      din_flush();
      cd.data_transfer_done = false;
      SendError(SENSEKEY_NOT_READY, NSE_TRAY_OPEN, 0);
      return;
   }

   if (!Cur_Disc)
   {
      SendError(SENSEKEY_NOT_READY, NSE_NO_DISC, 0);
      return;
   }

   if (SectorAddr >= toc.tracks[100].lba)
   {
      SendError(SENSEKEY_ILLEGAL_REQUEST, NSE_END_OF_VOLUME, 0);
      return;
   }

   if ((mode = cd_image_read_data(Cur_Disc, sector, SectorAddr, &data)) <= 0)
   {
      cd.data_transfer_done = false;

      if (mode)
         SendError(SENSEKEY_ILLEGAL_REQUEST, 0, 0);
      else
      {
         din_flush();
         MDFN_DispMessage("Uncorrectable data at sector %d", (int)SectorAddr);
         SendError(SENSEKEY_MEDIUM_ERROR, ASC_UNRECOVERED_READ,
               ASCQ_LEC_UNCORRECTABLE);
      }
      return;
   }

   memcpy(cd.SubPWBuf, sector + 2352, 96);
   GenSubQFromSubPW();

   din_write(data, 2048);
   CDIRQ(SCSICD_IRQ_DATA_TRANSFER_READY, 1);

   SectorAddr++;
   SectorCount--;

   if (CurrentPhase != PHASE_DATA_IN)
      ChangePhase(PHASE_DATA_IN);

   cd.data_transfer_done = !SectorCount;
   if (SectorCount)
      CDReadTimer += sector_clocks(1);
}

static void RunPhase(void)
{
   const uint32_t req = cd_bus.signals & SCSICD_REQ_mask;
   const uint32_t ack = cd_bus.signals & SCSICD_ACK_mask;

   if (CurrentPhase == PHASE_BUS_FREE)
   {
      if (cd_bus.signals & SCSICD_SEL_mask)
         ChangePhase(PHASE_COMMAND);
      return;
   }

   /* Every byte goes the same way: REQ from the drive, ACK from the console,
    * REQ goes, ACK goes, and then the next one. */
   if (req && ack)
   {
      SetREQ(0);

      switch (CurrentPhase)
      {
         case PHASE_COMMAND:
            cd.command_buffer[cd.command_buffer_pos++] = cd_bus.DB;
            break;

         case PHASE_STATUS:
            cd.status_sent = true;
            break;

         case PHASE_MESSAGE_IN:
            cd.message_sent = true;
            break;
      }
      return;
   }

   if (req || ack)
      return;

   switch (CurrentPhase)
   {
      case PHASE_COMMAND:
         if (cd.command_buffer_pos)
         {
            /* By the upper half of the first byte */
            static const uint8_t lengths[16] =
            {
               6, 6, 10, 10, 10, 10, 10, 10, 10, 10, 12, 12, 10, 10, 10, 10
            };

            if (cd.command_buffer_pos == lengths[cd.command_buffer[0] >> 4])
            {
               RunCommand(cd.command_buffer);
               cd.command_buffer_pos = 0;
            }
            else
               SetREQ(1);
         }
         break;

      case PHASE_DATA_IN:
         if (din_fifo.in_count)
         {
            cd_bus.DB = din_read();
            SetREQ(1);
            break;
         }

         CDIRQ(SCSICD_IRQ_DATA_TRANSFER_READY, 0);

         if (cd.data_transfer_done)
         {
            SendGood();
            cd.data_transfer_done = false;
            CDIRQ(SCSICD_IRQ_DATA_TRANSFER_DONE, 1);
         }
         break;

      case PHASE_STATUS:
         if (cd.status_sent)
         {
            cd.status_sent = false;
            cd_bus.DB      = cd.message_pending;
            ChangePhase(PHASE_MESSAGE_IN);
         }
         break;

      case PHASE_MESSAGE_IN:
         if (cd.message_sent)
         {
            cd.message_sent = false;
            ChangePhase(PHASE_BUS_FREE);
         }
         break;
   }
}

uint32_t SCSICD_DataLeft(void)
{
   return (CurrentPhase == PHASE_DATA_IN) ? din_fifo.in_count : 0;
}

/* When the drive next reads something, with nothing else going on */
int32_t SCSICD_NextSector(void)
{
   int32_t next_time = (CDReadTimer > 0) ? CDReadTimer : 0x7fffffff;

   if (cdda.CDDAStatus == CDDASTATUS_PLAYING)
   {
      const uint32_t samples  = (588 - cdda.CDDAReadPos) * 2
         + (cdda.OversamplePos & 1);
      const int32_t cdda_next = (int32_t)((cdda.CDDADiv
               + samples * cdda.CDDADivAcc + ((1 << 20) - 1)) >> 20);

      if (cdda_next < next_time)
         next_time = cdda_next;
   }

   return next_time;
}

bool SCSICD_Skip(int32_t clocks)
{
   if (CDReadTimer > 0 && CDReadTimer <= clocks)
      return false;

   if (cdda.CDDAStatus == CDDASTATUS_PLAYING)
   {
      const int64_t left = cdda.CDDADiv - ((int64_t)clocks << 20);

      if (left <= 0)
         return false;
      cdda.CDDADiv       = left;
   }

   if (CDReadTimer > 0)
      CDReadTimer       -= clocks;
   monotonic_timestamp  += clocks;
   lastts               += clocks;
   return true;
}

int32_t SCSICD_NextEvent(bool settled)
{
   int32_t next_time = (CDReadTimer > 0) ? CDReadTimer : 0x7fffffff;

   if (cdda.CDDAStatus == CDDASTATUS_PLAYING)
   {
      /* Every sixth sample of the disc comes with a byte of the subchannels,
       * and may be the first of a sector. Two are put out for each. A command
       * goes on with any sample. */
      const uint32_t samples  = (settled ? ((6 - cdda.CDDAReadPos % 6) % 6) * 2 : 0)
         + (cdda.OversamplePos & 1);
      const int32_t cdda_next = (int32_t)((cdda.CDDADiv
               + samples * cdda.CDDADivAcc + ((1 << 20) - 1)) >> 20);

      if (cdda_next > 0 && cdda_next < next_time)
         next_time = cdda_next;
   }

   return next_time;
}

int32_t SCSICD_Run(int32_t system_timestamp)
{
   const int32_t run_time = system_timestamp - lastts;
   const bool rst         = (cd_bus.signals & SCSICD_RST_mask) != 0;
   uint32_t signals;
   uint32_t phase;

   monotonic_timestamp   += run_time;
   lastts                 = system_timestamp;

   /* First, as the subchannels of a data sector tell how to play as well */
   if (cdda.CDDAStatus == CDDASTATUS_PLAYING)
      RunCDDA(system_timestamp, run_time);

   if (CDReadTimer > 0)
   {
      CDReadTimer -= run_time;
      if (CDReadTimer <= 0)
         ReadSector();
      pce_led_state[LED_CD] = !cd.data_transfer_done;
   }

   signals = cd_bus.signals;
   phase   = CurrentPhase;

   if (rst && !cd.last_RST_signal)
   {
      cd.last_RST_signal = rst;
      VirtualReset();
   }
   else
   {
      cd.last_RST_signal = rst;
      RunPhase();
   }

   cd_bus.settled = signals == cd_bus.signals && phase == CurrentPhase;

   if (cdda.CDDAStatus == CDDASTATUS_PLAYING)
      pce_led_state[LED_CD] = 1;
   else if (cdda.CDDAStatus == CDDASTATUS_PAUSED)
      pce_led_state[LED_CD] = 0;

   return SCSICD_NextEvent(cd_bus.settled);
}

void SCSICD_SetTransferRate(uint32_t TransferRate)
{
   CD_DATA_TRANSFER_RATE = TransferRate;
}

void SCSICD_Init(mixer_t *sound, uint32_t TransferRate, uint32_t SystemClock)
{
   Cur_Disc              = NULL;
   TrayOpen              = true;

   monotonic_timestamp   = 0;
   lastts                = 0;

   /* Nothing of the game before */
   memset(&cd, 0, sizeof(cd));
   memset(&cdda, 0, sizeof(cdda));
   memset(&din_fifo, 0, sizeof(din_fifo));

   System_Clock          = SystemClock;
   cdda.CDDADivAcc       = (int64_t)SystemClock * (1024 * 1024) / 88200;
   cdda.volume           = 32768;

   mixer                 = sound;
   CD_DATA_TRANSFER_RATE = TransferRate;
}

void SCSICD_SetCDDAVolume(double volume)
{
   int32_t v   = (int32_t)(65536 * volume);

   cdda.volume = ((v > 65536) ? 65536 : v) / 2;
}

int SCSICD_StateAction(StateMem *sm, int load, int data_only, const char *sname)
{
   static SFORMAT StateRegs[] =
   {
      SFVARN(cd_bus.DB, "DB"),
      SFVARN(cd_bus.signals, "Signals"),
      SFVAR(CurrentPhase),

      SFVARBN(cd.last_RST_signal, "last_RST"),
      SFVARN(cd.message_pending, "message_pending"),
      SFVARBN(cd.status_sent, "status_sent"),
      SFVARBN(cd.message_sent, "message_sent"),
      SFVARN(cd.key_pending, "key_pending"),
      SFVARN(cd.asc_pending, "asc_pending"),
      SFVARN(cd.ascq_pending, "ascq_pending"),
      SFVARN(cd.fru_pending, "fru_pending"),

      SFARRAYN(cd.command_buffer, 256, "command_buffer"),
      SFVARN(cd.command_buffer_pos, "command_buffer_pos"),

      SFARRAYN(din_fifo.data, DIN_SIZE, "din_fifo"),
      SFVARN(din_fifo.read_pos, "din_read_pos"),
      SFVARN(din_fifo.in_count, "din_in_count"),
      SFVARBN(cd.data_transfer_done, "data_transfer_done"),

      SFVARBN(cd.DiscChanged, "DiscChanged"),

      SFVAR(cdda.PlayMode),
      SFARRAY16(cdda.CDDASectorBuffer, 1176),
      SFVAR(cdda.CDDAReadPos),
      SFVAR(cdda.CDDAStatus),
      SFVAR(cdda.CDDADiv),
      SFVAR(read_sec_start),
      SFVAR(read_sec),
      SFVAR(read_sec_end),

      SFVAR(CDReadTimer),
      SFVAR(SectorAddr),
      SFVAR(SectorCount),

      SFVAR(cdda.OversamplePos),
      SFARRAY16(&cdda.sr[0], 2),
      SFARRAY16(&cdda.OversampleBuffer[0][0], 2 * 0x10 * 2),

      SFVAR(cdda.DeemphState[0][0]),
      SFVAR(cdda.DeemphState[0][1]),
      SFVAR(cdda.DeemphState[1][0]),
      SFVAR(cdda.DeemphState[1][1]),

      SFARRAYN(&cd.SubQBuf[0][0], sizeof(cd.SubQBuf), "SubQBufs"),
      SFARRAYN(cd.SubQBuf_Last, sizeof(cd.SubQBuf_Last), "SubQBufLast"),
      SFARRAYN(cd.SubPWBuf, sizeof(cd.SubPWBuf), "SubPWBuf"),

      SFVAR(monotonic_timestamp),
      SFVAR(pce_lastsapsp_timestamp),
      SFEND
   };

   const int ret = MDFNSS_StateAction(sm, load, data_only, StateRegs, sname,
         false);

   if (load)
   {
      if (din_fifo.in_count > DIN_SIZE)
         din_fifo.in_count = DIN_SIZE;
      din_fifo.read_pos &= DIN_SIZE - 1;

      if (cdda.CDDADiv < 0)
         cdda.CDDADiv = 0;

      if (cdda.CDDAReadPos > 588)
         cdda.CDDAReadPos = 588;

      cdda.OversamplePos &= 0x1F;
   }

   return ret;
}
