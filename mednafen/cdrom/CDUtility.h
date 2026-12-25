#ifndef __MDFN_CDROM_CDUTILITY_H
#define __MDFN_CDROM_CDUTILITY_H

#include <stdint.h>

#include <retro_inline.h>

#include "sector_lec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ABA - Absolute block address, the same as absolute MSF:
 *       (m * 60 + s) * 75 + f
 * LBA - Logical block address: ABA - 150, as there is a pregap of 2 seconds */

enum
{
   ADR_CURPOS      = 0x01     /* Q has the current position */
};

/* Control field of Q */
enum
{
   SUBQ_CTRLF_PRE  = 0x01,    /* With 50/15us pre-emphasis */
   SUBQ_CTRLF_DCP  = 0x02,    /* Digital copy permitted */
   SUBQ_CTRLF_DATA = 0x04,
   SUBQ_CTRLF_4CH  = 0x08     /* 4-channel audio */
};

enum
{
   DISC_TYPE_CDDA_OR_M1 = 0x00,
   DISC_TYPE_CD_I       = 0x10,
   DISC_TYPE_CD_XA      = 0x20
};

typedef struct
{
   uint32_t lba;
   uint8_t adr;
   uint8_t control;
   uint8_t valid;
} TOC_Track;

typedef struct
{
   TOC_Track tracks[100 + 1]; /* 0 is not used, and 100 is the leadout */
   uint8_t first_track;
   uint8_t last_track;
   uint8_t disc_type;
} TOC;

/* The one that the sector is in, 0 if it is before the first */
int toc_find_track(const TOC *toc, uint32_t lba);

static INLINE uint32_t AMSF_to_ABA(int32_t m, int32_t s, int32_t f)
{
   return (uint32_t)((m * 60 + s) * 75 + f);
}

static INLINE void ABA_to_AMSF(uint32_t aba, uint8_t *m, uint8_t *s,
      uint8_t *f)
{
   *m = (uint8_t)(aba / 75 / 60);
   *s = (uint8_t)((aba - *m * 75 * 60) / 75);
   *f = (uint8_t)(aba - *m * 75 * 60 - *s * 75);
}

static INLINE int32_t ABA_to_LBA(uint32_t aba)
{
   return (int32_t)(aba - 150);
}

static INLINE uint32_t LBA_to_ABA(int32_t lba)
{
   return (uint32_t)(lba + 150);
}

static INLINE int32_t AMSF_to_LBA(uint8_t m, uint8_t s, uint8_t f)
{
   return ABA_to_LBA(AMSF_to_ABA(m, s, f));
}

static INLINE void LBA_to_AMSF(int32_t lba, uint8_t *m, uint8_t *s,
      uint8_t *f)
{
   ABA_to_AMSF(LBA_to_ABA(lba), m, s, f);
}

static INLINE int BCD_is_valid(uint8_t bcd)
{
   return (bcd & 0xf0) < 0xa0 && (bcd & 0x0f) < 0x0a;
}

static INLINE uint8_t BCD_to_U8(uint8_t bcd)
{
   return (uint8_t)((bcd >> 4) * 10 + (bcd & 0x0f));
}

static INLINE uint8_t U8_to_BCD(uint8_t num)
{
   return (uint8_t)(((num / 10) << 4) + num % 10);
}

/* Sectors that no image has: 2352 bytes and 96 of subchannels. The mode only
 * counts for a data sector, and 0xff is a guess from the TOC. */

/* Before the first track, at -150 to -1 */
void synth_udapp_sector_lba(uint8_t mode, const TOC *toc, int32_t lba,
      uint8_t *buf);

/* After the last */
void synth_leadout_sector_lba(uint8_t mode, const TOC *toc, int32_t lba,
      uint8_t *buf);

/* Q is 12 bytes, the last two of which are its checksum. */

int subq_check_checksum(const uint8_t *q);
void subq_generate_checksum(uint8_t *q);

/* Fills in a position. The track and index are in BCD. */
void subq_position(uint8_t *q, uint8_t control, uint8_t track, uint8_t index,
      uint32_t relative, int32_t lba);

/* All 96 bytes, from Q and what P is */
void subpw_from_q(const uint8_t *q, int pause, uint8_t *pw);

/* The same from all eight channels, one after the other */
void subpw_interleave(const uint8_t *in_buf, uint8_t *out_buf);

#ifdef __cplusplus
}
#endif

#endif
