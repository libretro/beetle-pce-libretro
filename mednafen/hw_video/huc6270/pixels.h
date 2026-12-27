#ifndef __MDFN_HUC6270_PIXELS_H
#define __MDFN_HUC6270_PIXELS_H

/* Loops over lines of 16-bit pixels. Bits 0-3 are the color, and 0 there is
 * transparent; 4-7 the palette, 8 is set for a sprite and 9 for one in front
 * of the background.
 *
 * All go forward by 8 pixels, and round the count up to that. */

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define PIXELS_SSE2
#include <emmintrin.h>
#elif defined(__ARM_NEON__) || defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
#define PIXELS_NEON
#include <arm_neon.h>
#endif

/* How MixVDCs() picks between the two chips where both are on */
enum pixels_mix
{
   PIXELS_FIRST = 0,       /* The first, unless it is transparent */
   PIXELS_SPRITES_2,       /* As above, but sprites of the second are in front
                              of the background of the first */
   PIXELS_BACKGROUND_2     /* And here the background of the second is in front
                              of sprites of the first */
};

#if defined(PIXELS_SSE2)
#define PIXELS_LOAD(p)     _mm_loadu_si128((const __m128i*)(p))
#define PIXELS_STORE(p, v) _mm_storeu_si128((__m128i*)(p), v)
#define PIXELS_SELECT(m, a, b) \
   _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b))
#endif

/* Eight pixels of a tile, one per byte, and which bits of these to take.
 * palette is a multiple of 16. */
static INLINE void pixels_tile(uint16_t *out, const uint64_t *row,
      const uint64_t *mask, unsigned palette)
{
#if defined(PIXELS_SSE2)
#define PIXELS_8(n) { n, n, n, n, n, n, n, n }
   static const uint16_t palettes[16][8] =
   {
      PIXELS_8(0x00), PIXELS_8(0x10), PIXELS_8(0x20), PIXELS_8(0x30),
      PIXELS_8(0x40), PIXELS_8(0x50), PIXELS_8(0x60), PIXELS_8(0x70),
      PIXELS_8(0x80), PIXELS_8(0x90), PIXELS_8(0xa0), PIXELS_8(0xb0),
      PIXELS_8(0xc0), PIXELS_8(0xd0), PIXELS_8(0xe0), PIXELS_8(0xf0)
   };
#undef PIXELS_8
   /* That is as many bytes, too. */
   const __m128i set = PIXELS_LOAD((const uint8_t*)palettes + palette);

   PIXELS_STORE(out, _mm_or_si128(set, _mm_unpacklo_epi8(_mm_and_si128(
                  _mm_loadl_epi64((const __m128i*)row),
                  _mm_loadl_epi64((const __m128i*)mask)),
               _mm_setzero_si128())));
#elif defined(PIXELS_NEON)
   vst1q_u16(out, vorrq_u16(vmovl_u8(vand_u8(vld1_u8((const uint8_t*)row),
                  vld1_u8((const uint8_t*)mask))),
            vdupq_n_u16((uint16_t)palette)));
#else
   unsigned i;
   uint8_t pix[8];
   const uint64_t bits = *row & *mask;
   memcpy(pix, &bits, 8);
   for (i = 0; i < 8; i++)
      out[i] = (uint16_t)(pix[i] | palette);
#endif
}

/* The pixels of a sprite that are not transparent. Each half has 8 of them, as
 * they would be in memory, one byte for each. */
static INLINE void pixels_sprite(uint16_t *out, uint64_t left, uint64_t right,
      uint16_t attr)
{
#if defined(PIXELS_SSE2)
   /* Not by way of memory, as reading back what was just written in other sizes
    * takes long. */
#if defined(__x86_64__) || defined(_M_X64)
#define PIXELS_HALF(half) _mm_cvtsi64_si128((int64_t)(half))
#else
#define PIXELS_HALF(half) \
   _mm_unpacklo_epi32(_mm_cvtsi32_si128((int)(uint32_t)(half)), \
         _mm_cvtsi32_si128((int)(uint32_t)((half) >> 32)))
#endif
   const __m128i zero = _mm_setzero_si128();
   const __m128i set  = _mm_set1_epi16((short)attr);
   const __m128i a    = _mm_unpacklo_epi8(PIXELS_HALF(left), zero);
   const __m128i b    = _mm_unpacklo_epi8(PIXELS_HALF(right), zero);
   const __m128i ma   = _mm_cmpeq_epi16(a, zero);
   const __m128i mb   = _mm_cmpeq_epi16(b, zero);
#undef PIXELS_HALF
   PIXELS_STORE(out, PIXELS_SELECT(ma, PIXELS_LOAD(out),
            _mm_or_si128(a, set)));
   PIXELS_STORE(out + 8, PIXELS_SELECT(mb, PIXELS_LOAD(out + 8),
            _mm_or_si128(b, set)));
#elif defined(PIXELS_NEON)
   const uint16x8_t set = vdupq_n_u16(attr);
   const uint16x8_t a   = vmovl_u8(vcreate_u8(left));
   const uint16x8_t b   = vmovl_u8(vcreate_u8(right));
   vst1q_u16(out, vbslq_u16(vtstq_u16(a, a), vorrq_u16(a, set),
            vld1q_u16(out)));
   vst1q_u16(out + 8, vbslq_u16(vtstq_u16(b, b), vorrq_u16(b, set),
            vld1q_u16(out + 8)));
#else
   unsigned i;
   uint8_t pix[16];
   memcpy(pix, &left, 8);
   memcpy(pix + 8, &right, 8);
   for (i = 0; i < 16; i++)
      out[i] = pix[i] ? (uint16_t)(pix[i] | attr) : out[i];
#endif
}

/* Lays the sprites of a line over the background */
static INLINE void pixels_overlay(uint16_t *line, const uint16_t *sprites,
      int32_t count)
{
   int32_t i;
#if defined(PIXELS_SSE2)
   const __m128i zero  = _mm_setzero_si128();
   const __m128i color = _mm_set1_epi16(0x000f);
   const __m128i front = _mm_set1_epi16(0x0200);
   const __m128i keep  = _mm_set1_epi16(0x01ff);
   for (i = 0; i < count; i += 8)
   {
      const __m128i spr = PIXELS_LOAD(sprites + i);
      const __m128i bg  = PIXELS_LOAD(line + i);
      /* Covered, unless the background has nothing there or is behind */
      const __m128i top = _mm_or_si128(
            _mm_cmpeq_epi16(_mm_and_si128(bg, color), zero),
            _mm_cmpeq_epi16(_mm_and_si128(spr, front), front));
      const __m128i m   = _mm_andnot_si128(
            _mm_cmpeq_epi16(_mm_and_si128(spr, color), zero), top);
      PIXELS_STORE(line + i, PIXELS_SELECT(m, _mm_and_si128(spr, keep), bg));
   }
#elif defined(PIXELS_NEON)
   const uint16x8_t color = vdupq_n_u16(0x000f);
   const uint16x8_t front = vdupq_n_u16(0x0200);
   const uint16x8_t keep  = vdupq_n_u16(0x01ff);
   for (i = 0; i < count; i += 8)
   {
      const uint16x8_t spr = vld1q_u16(sprites + i);
      const uint16x8_t bg  = vld1q_u16(line + i);
      const uint16x8_t top = vorrq_u16(vmvnq_u16(vtstq_u16(bg, color)),
            vtstq_u16(spr, front));
      const uint16x8_t m   = vandq_u16(vtstq_u16(spr, color), top);
      vst1q_u16(line + i, vbslq_u16(m, vandq_u16(spr, keep), bg));
   }
#else
   for (i = 0; i < count; i++)
   {
      const uint16_t spr = sprites[i];
      const uint16_t bg  = line[i];
      line[i] = ((spr & 0x0f) && (!(bg & 0x0f) || (spr & 0x200)))
         ? (uint16_t)(spr & 0x1ff) : bg;
   }
#endif
}

/* What only one chip puts out. Its transparent pixels become 0 if clear. */
static INLINE void pixels_single(uint16_t *out, const uint16_t *in,
      int32_t count, int clear)
{
   int32_t i;
#if defined(PIXELS_SSE2)
   const __m128i zero  = _mm_setzero_si128();
   const __m128i color = _mm_set1_epi16(clear ? 0x000f : 0);
   const __m128i keep  = _mm_set1_epi16(0x01ff);
   const __m128i all   = _mm_set1_epi16(clear ? 0 : -1);
   for (i = 0; i < count; i += 8)
   {
      const __m128i a = PIXELS_LOAD(in + i);
      const __m128i m = _mm_andnot_si128(all,
            _mm_cmpeq_epi16(_mm_and_si128(a, color), zero));
      PIXELS_STORE(out + i, _mm_andnot_si128(m, _mm_and_si128(a, keep)));
   }
#elif defined(PIXELS_NEON)
   const uint16x8_t color = vdupq_n_u16(0x000f);
   const uint16x8_t keep  = vdupq_n_u16(0x01ff);
   const uint16x8_t all   = vdupq_n_u16(clear ? 0 : 0xffff);
   for (i = 0; i < count; i += 8)
   {
      const uint16x8_t a = vld1q_u16(in + i);
      const uint16x8_t m = vorrq_u16(vtstq_u16(a, color), all);
      vst1q_u16(out + i, vandq_u16(vandq_u16(a, keep), m));
   }
#else
   for (i = 0; i < count; i++)
      out[i] = (clear && !(in[i] & 0xf)) ? 0 : in[i] & 0x1ff;
#endif
}

/* Both chips. It is always the second where the first is transparent. */
static INLINE void pixels_mix(uint16_t *out, const uint16_t *a,
      const uint16_t *b, int32_t count, enum pixels_mix mode)
{
   int32_t i;
#if defined(PIXELS_SSE2)
   const __m128i zero   = _mm_setzero_si128();
   const __m128i color  = _mm_set1_epi16(0x000f);
   const __m128i sprite = _mm_set1_epi16(0x0100);
   const __m128i keep   = _mm_set1_epi16(0x01ff);
#define PIXELS_MIX(behind) \
   for (i = 0; i < count; i += 8) \
   { \
      const __m128i pa = PIXELS_LOAD(a + i); \
      const __m128i pb = PIXELS_LOAD(b + i); \
      const __m128i m  = _mm_or_si128( \
            _mm_cmpeq_epi16(_mm_and_si128(pa, color), zero), behind); \
      PIXELS_STORE(out + i, _mm_and_si128(PIXELS_SELECT(m, pb, pa), keep)); \
   }
   /* One is a sprite, the other is not, and the second is not transparent */
#define PIXELS_BEHIND(s, n) \
   _mm_andnot_si128(_mm_cmpeq_epi16(_mm_and_si128(pb, color), zero), \
         _mm_cmpeq_epi16(_mm_andnot_si128(n, _mm_and_si128(s, sprite)), \
            sprite))
   if (mode == PIXELS_FIRST)
      PIXELS_MIX(zero)
   else if (mode == PIXELS_SPRITES_2)
      PIXELS_MIX(PIXELS_BEHIND(pb, pa))
   else
      PIXELS_MIX(PIXELS_BEHIND(pa, pb))
#elif defined(PIXELS_NEON)
   const uint16x8_t color  = vdupq_n_u16(0x000f);
   const uint16x8_t sprite = vdupq_n_u16(0x0100);
   const uint16x8_t keep   = vdupq_n_u16(0x01ff);
#define PIXELS_MIX(behind) \
   for (i = 0; i < count; i += 8) \
   { \
      const uint16x8_t pa = vld1q_u16(a + i); \
      const uint16x8_t pb = vld1q_u16(b + i); \
      const uint16x8_t m  = vbicq_u16(vtstq_u16(pa, color), behind); \
      vst1q_u16(out + i, vandq_u16(vbslq_u16(m, pa, pb), keep)); \
   }
#define PIXELS_BEHIND(s, n) \
   vandq_u16(vtstq_u16(pb, color), vtstq_u16(vbicq_u16(s, n), sprite))
   if (mode == PIXELS_FIRST)
      PIXELS_MIX(vdupq_n_u16(0))
   else if (mode == PIXELS_SPRITES_2)
      PIXELS_MIX(PIXELS_BEHIND(pb, pa))
   else
      PIXELS_MIX(PIXELS_BEHIND(pa, pb))
#else
#define PIXELS_MIX(behind) \
   for (i = 0; i < count; i++) \
      out[i] = (((a[i] & 0xf) && !(behind)) ? a[i] : b[i]) & 0x1ff;
#define PIXELS_BEHIND(s, n) ((s[i] & ~n[i] & 0x100) && (b[i] & 0xf))
   if (mode == PIXELS_FIRST)
      PIXELS_MIX(0)
   else if (mode == PIXELS_SPRITES_2)
      PIXELS_MIX(PIXELS_BEHIND(b, a))
   else
      PIXELS_MIX(PIXELS_BEHIND(a, b))
#endif
#undef PIXELS_MIX
#undef PIXELS_BEHIND
}

#endif
