/* CD-ROM error detection and correction, as in ECMA-130 annexes A and B */

#include <string.h>

#include "sector_lec.h"

#define HEADER       12
#define DATA_WORDS   1118   /* that Q covers: header, data, EDC and P */

#define P_VECTORS    43
#define P_LENGTH     26
#define Q_VECTORS    26
#define Q_LENGTH     45

#define PASSES       4

static const uint32_t edc_table[256] =
{
   0x00000000, 0x90910101, 0x91210201, 0x01b00300, 0x92410401, 0x02d00500,
   0x03600600, 0x93f10701, 0x94810801, 0x04100900, 0x05a00a00, 0x95310b01,
   0x06c00c00, 0x96510d01, 0x97e10e01, 0x07700f00, 0x99011001, 0x09901100,
   0x08201200, 0x98b11301, 0x0b401400, 0x9bd11501, 0x9a611601, 0x0af01700,
   0x0d801800, 0x9d111901, 0x9ca11a01, 0x0c301b00, 0x9fc11c01, 0x0f501d00,
   0x0ee01e00, 0x9e711f01, 0x82012001, 0x12902100, 0x13202200, 0x83b12301,
   0x10402400, 0x80d12501, 0x81612601, 0x11f02700, 0x16802800, 0x86112901,
   0x87a12a01, 0x17302b00, 0x84c12c01, 0x14502d00, 0x15e02e00, 0x85712f01,
   0x1b003000, 0x8b913101, 0x8a213201, 0x1ab03300, 0x89413401, 0x19d03500,
   0x18603600, 0x88f13701, 0x8f813801, 0x1f103900, 0x1ea03a00, 0x8e313b01,
   0x1dc03c00, 0x8d513d01, 0x8ce13e01, 0x1c703f00, 0xb4014001, 0x24904100,
   0x25204200, 0xb5b14301, 0x26404400, 0xb6d14501, 0xb7614601, 0x27f04700,
   0x20804800, 0xb0114901, 0xb1a14a01, 0x21304b00, 0xb2c14c01, 0x22504d00,
   0x23e04e00, 0xb3714f01, 0x2d005000, 0xbd915101, 0xbc215201, 0x2cb05300,
   0xbf415401, 0x2fd05500, 0x2e605600, 0xbef15701, 0xb9815801, 0x29105900,
   0x28a05a00, 0xb8315b01, 0x2bc05c00, 0xbb515d01, 0xbae15e01, 0x2a705f00,
   0x36006000, 0xa6916101, 0xa7216201, 0x37b06300, 0xa4416401, 0x34d06500,
   0x35606600, 0xa5f16701, 0xa2816801, 0x32106900, 0x33a06a00, 0xa3316b01,
   0x30c06c00, 0xa0516d01, 0xa1e16e01, 0x31706f00, 0xaf017001, 0x3f907100,
   0x3e207200, 0xaeb17301, 0x3d407400, 0xadd17501, 0xac617601, 0x3cf07700,
   0x3b807800, 0xab117901, 0xaaa17a01, 0x3a307b00, 0xa9c17c01, 0x39507d00,
   0x38e07e00, 0xa8717f01, 0xd8018001, 0x48908100, 0x49208200, 0xd9b18301,
   0x4a408400, 0xdad18501, 0xdb618601, 0x4bf08700, 0x4c808800, 0xdc118901,
   0xdda18a01, 0x4d308b00, 0xdec18c01, 0x4e508d00, 0x4fe08e00, 0xdf718f01,
   0x41009000, 0xd1919101, 0xd0219201, 0x40b09300, 0xd3419401, 0x43d09500,
   0x42609600, 0xd2f19701, 0xd5819801, 0x45109900, 0x44a09a00, 0xd4319b01,
   0x47c09c00, 0xd7519d01, 0xd6e19e01, 0x46709f00, 0x5a00a000, 0xca91a101,
   0xcb21a201, 0x5bb0a300, 0xc841a401, 0x58d0a500, 0x5960a600, 0xc9f1a701,
   0xce81a801, 0x5e10a900, 0x5fa0aa00, 0xcf31ab01, 0x5cc0ac00, 0xcc51ad01,
   0xcde1ae01, 0x5d70af00, 0xc301b001, 0x5390b100, 0x5220b200, 0xc2b1b301,
   0x5140b400, 0xc1d1b501, 0xc061b601, 0x50f0b700, 0x5780b800, 0xc711b901,
   0xc6a1ba01, 0x5630bb00, 0xc5c1bc01, 0x5550bd00, 0x54e0be00, 0xc471bf01,
   0x6c00c000, 0xfc91c101, 0xfd21c201, 0x6db0c300, 0xfe41c401, 0x6ed0c500,
   0x6f60c600, 0xfff1c701, 0xf881c801, 0x6810c900, 0x69a0ca00, 0xf931cb01,
   0x6ac0cc00, 0xfa51cd01, 0xfbe1ce01, 0x6b70cf00, 0xf501d001, 0x6590d100,
   0x6420d200, 0xf4b1d301, 0x6740d400, 0xf7d1d501, 0xf661d601, 0x66f0d700,
   0x6180d800, 0xf111d901, 0xf0a1da01, 0x6030db00, 0xf3c1dc01, 0x6350dd00,
   0x62e0de00, 0xf271df01, 0xee01e001, 0x7e90e100, 0x7f20e200, 0xefb1e301,
   0x7c40e400, 0xecd1e501, 0xed61e601, 0x7df0e700, 0x7a80e800, 0xea11e901,
   0xeba1ea01, 0x7b30eb00, 0xe8c1ec01, 0x7850ed00, 0x79e0ee00, 0xe971ef01,
   0x7700f000, 0xe791f101, 0xe621f201, 0x76b0f300, 0xe541f401, 0x75d0f500,
   0x7460f600, 0xe4f1f701, 0xe381f801, 0x7310f900, 0x72a0fa00, 0xe231fb01,
   0x71c0fc00, 0xe151fd01, 0xe0e1fe01, 0x7070ff00
};

/* Powers and logarithms of the generator of GF(2^8), modulo 0x11d */
static uint8_t gf_exp[255 * 2];
static uint8_t gf_log[256];

static void gf_init(void)
{
   unsigned i;
   unsigned x = 1;

   if (gf_exp[0])
      return;

   for (i = 0; i < 255; i++)
   {
      gf_exp[i + 255] = (uint8_t)x;
      gf_exp[i]       = (uint8_t)x;
      gf_log[x]       = (uint8_t)i;
      x             <<= 1;
      if (x & 0x100)
         x           ^= 0x11d;
   }
}

static uint32_t edc_calc(const uint8_t *p, const uint8_t *end)
{
   uint32_t crc = 0;

   while (p != end)
      crc = (crc >> 8) ^ edc_table[(crc ^ *p++) & 0xff];

   return crc;
}

int sector_lec_check(const uint8_t *sector, int xa)
{
   const uint8_t *end = sector + (xa ? 2072 : 2064);
   uint32_t       crc = edc_calc(sector + (xa ? 16 : 0), end);

   return crc == ((uint32_t)end[0]        | ((uint32_t)end[1] << 8)
               | ((uint32_t)end[2] << 16) | ((uint32_t)end[3] << 24));
}

/* Where the bytes of a Q vector are */
static void locate_q(uint16_t *at, unsigned v)
{
   unsigned i;
   unsigned word = (v >> 1) * 43;

   for (i = 0; i < Q_LENGTH - 2; i++)
   {
      at[i] = (uint16_t)(HEADER + word * 2 + (v & 1));
      word += 44;
      if (word >= DATA_WORDS)
         word -= DATA_WORDS;
   }
   at[i]     = (uint16_t)(HEADER + DATA_WORDS * 2 + v);
   at[i + 1] = (uint16_t)(at[i] + Q_VECTORS * 2);
}

static void locate_p(uint16_t *at, unsigned v)
{
   unsigned i;

   for (i = 0; i < P_LENGTH; i++)
      at[i] = (uint16_t)(HEADER + i * P_VECTORS * 2 + v);
}

/* Fills in the last two bytes of a vector */
static void encode_vector(uint8_t *sector, const uint16_t *at,
      unsigned length)
{
   unsigned i, a;
   unsigned s0 = 0;
   unsigned s1 = 0;

   for (i = 0; i < length - 2; i++)
   {
      uint8_t b = sector[at[i]];
      if (b)
      {
         s0    ^= b;
         s1    ^= gf_exp[gf_log[b] + length - 1 - i];
      }
   }

   /* a + b = s0, 2 * a + b = s1, and 2 + 1 = 3 */
   a                  = s0 ^ s1;
   a                  = a ? gf_exp[gf_log[a] + 255 - gf_log[3]] : 0;
   sector[at[i]]      = (uint8_t)a;
   sector[at[i + 1]]  = (uint8_t)(a ^ s0);
}

/* Corrects a vector, given where its bytes are. One wrong byte can be found
 * and corrected, two if it is known which ones they are.
 * Returns how many were corrected, or -1. */
static int correct_vector(uint8_t *sector, const uint16_t *at,
      unsigned length, const uint8_t *suspect)
{
   unsigned i;
   unsigned s0    = 0;
   unsigned s1    = 0;
   unsigned count = 0;
   unsigned known[2];

   for (i = 0; i < length; i++)
   {
      uint8_t b = sector[at[i]];
      if (b)
      {
         s0    ^= b;
         s1    ^= gf_exp[gf_log[b] + length - 1 - i];
      }
   }

   if (!(s0 | s1))
      return 0;

   if (s0 && s1)
   {
      i = (gf_log[s1] + 255 - gf_log[s0]) % 255;
      if (i < length)
      {
         sector[at[length - 1 - i]] ^= s0;
         return 1;
      }
   }

   if (!suspect)
      return -1;

   for (i = 0; i < length; i++)
   {
      if (suspect[at[i]])
      {
         if (count == 2)
            return -1;
         known[count++] = i;
      }
   }

   if (count == 2)
   {
      /* a + b = s0, a * xa + b * xb = s1 */
      unsigned la = length - 1 - known[0];
      unsigned lb = length - 1 - known[1];
      unsigned n  = s1 ^ (s0 ? gf_exp[gf_log[s0] + lb] : 0);
      unsigned a  = n ? gf_exp[gf_log[n] + 255
         - gf_log[gf_exp[la] ^ gf_exp[lb]]] : 0;

      sector[at[known[0]]] ^= a;
      sector[at[known[1]]] ^= a ^ s0;
      return 2;
   }

   return -1;
}

/* Returns whether anything was corrected */
static int correct_pass(uint8_t *sector)
{
   uint8_t  suspect[2352];
   uint16_t at[Q_LENGTH];
   unsigned v, i;
   int      corrected = 0;

   memset(suspect, 0, sizeof(suspect));

   for (v = 0; v < Q_VECTORS * 2; v++)
   {
      int ret;

      locate_q(at, v);
      if ((ret = correct_vector(sector, at, Q_LENGTH, NULL)) > 0)
         corrected = 1;
      else if (ret < 0)
      {
         for (i = 0; i < Q_LENGTH; i++)
            suspect[at[i]] = 1;
      }
   }

   for (v = 0; v < P_VECTORS * 2; v++)
   {
      locate_p(at, v);
      if (correct_vector(sector, at, P_LENGTH, suspect) > 0)
         corrected = 1;
   }

   return corrected;
}

int sector_lec_validate(uint8_t *sector, int xa)
{
   uint8_t  header[4];
   unsigned i;
   int      ok = sector_lec_check(sector, xa);

   /* A drive stops as soon as the EDC is right, whatever the parity says */
   if (ok)
      return 1;

   gf_init();

   /* The parity of a mode 2 sector is that of one without a header */
   if (xa)
   {
      memcpy(header, sector + HEADER, 4);
      memset(sector + HEADER, 0, 4);
   }

   for (i = 0; i < PASSES && !ok; i++)
   {
      if (!correct_pass(sector))
         break;
      ok = sector_lec_check(sector, xa);
   }

   if (xa)
      memcpy(sector + HEADER, header, 4);

   return ok;
}

static uint8_t to_bcd(unsigned v)
{
   return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static void put_edc(const uint8_t *from, uint8_t *to)
{
   uint32_t crc = edc_calc(from, to);

   to[0]        = (uint8_t)crc;
   to[1]        = (uint8_t)(crc >> 8);
   to[2]        = (uint8_t)(crc >> 16);
   to[3]        = (uint8_t)(crc >> 24);
}

static void put_header(uint8_t *sector, uint32_t aba, uint8_t mode)
{
   sector[0]  = 0x00;
   memset(sector + 1, 0xff, 10);
   sector[11] = 0x00;
   sector[12] = to_bcd(aba / (60 * 75));
   sector[13] = to_bcd((aba / 75) % 60);
   sector[14] = to_bcd(aba % 75);
   sector[15] = mode;
}

void encode_mode0_sector(uint32_t aba, uint8_t *sector)
{
   put_header(sector, aba, 0);
   memset(sector + 16, 0, 2336);
}

void encode_mode1_sector(uint32_t aba, uint8_t *sector)
{
   uint16_t at[Q_LENGTH];
   unsigned v;

   gf_init();
   put_header(sector, aba, 1);
   put_edc(sector, sector + 2064);
   memset(sector + 2068, 0, 8);

   for (v = 0; v < P_VECTORS * 2; v++)
   {
      locate_p(at, v);
      encode_vector(sector, at, P_LENGTH);
   }
   for (v = 0; v < Q_VECTORS * 2; v++)
   {
      locate_q(at, v);
      encode_vector(sector, at, Q_LENGTH);
   }
}

void encode_mode2_sector(uint32_t aba, uint8_t *sector)
{
   put_header(sector, aba, 2);
}

void encode_mode2_form2_sector(uint32_t aba, uint8_t *sector)
{
   put_header(sector, aba, 2);
   put_edc(sector + 16, sector + 2348);
}
