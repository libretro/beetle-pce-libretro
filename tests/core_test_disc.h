/* System card image and CD image built by the harness. Track 1 is audio,
 * track 2 is 2048-byte data and track 3 is audio. */

#define T1_SECTORS   150
#define T2_SECTORS   225
#define T3_SECTORS   450
#define TRACK2_LBA   T1_SECTORS

static char disc_cue[600];
static char disc_bin[600];
static char disc_m3u[600];
static char disc_chd[600];
static char disc_bios[600];
static char disc_ogg[600];
static char disc_ogg_cue[600];
static char disc_ogg_bin[600];
static char disc_raw_cue[600];
static char disc_wav_cue[600];
static char disc_wav[600];
static char disc_ccd[600];
static char disc_img[600];
static char disc_sub[600];
static char disc_two_cue[600];
static char disc_two_bin[600];
static char disc_set[600];

static int make_work_dir(void)
{
#ifdef _WIN32
   const char *tmp = getenv("TEMP");
   sprintf(sys_dir, "%.400s\\core_test_%d", tmp ? tmp : ".", _getpid());
   if (_mkdir(sys_dir))
      return 0;
#define DIR_SEP "\\"
#else
   const char *tmp = getenv("TMPDIR");
   sprintf(sys_dir, "%.400s/core_test_%d", tmp ? tmp : "/tmp", (int)getpid());
   if (mkdir(sys_dir, 0700))
      return 0;
#define DIR_SEP "/"
#endif
   sprintf(disc_cue,  "%s%sdisc.cue",     sys_dir, DIR_SEP);
   sprintf(disc_bin,  "%s%sdisc.bin",     sys_dir, DIR_SEP);
   sprintf(disc_m3u,  "%s%sdisc.m3u",     sys_dir, DIR_SEP);
   sprintf(disc_chd,  "%s%sdisc.chd",     sys_dir, DIR_SEP);
   sprintf(disc_bios, "%s%ssyscard3.pce", sys_dir, DIR_SEP);
   sprintf(disc_ogg,  "%s%saudio.ogg",    sys_dir, DIR_SEP);
   sprintf(disc_ogg_cue, "%s%sogg.cue",   sys_dir, DIR_SEP);
   sprintf(disc_ogg_bin, "%s%sogg.bin",   sys_dir, DIR_SEP);
   sprintf(disc_raw_cue, "%s%sraw.cue",   sys_dir, DIR_SEP);
   sprintf(disc_wav_cue, "%s%swav.cue",   sys_dir, DIR_SEP);
   sprintf(disc_wav,     "%s%saudio.wav", sys_dir, DIR_SEP);
   sprintf(disc_ccd,     "%s%sclone.ccd", sys_dir, DIR_SEP);
   sprintf(disc_img,     "%s%sclone.img", sys_dir, DIR_SEP);
   sprintf(disc_sub,     "%s%sclone.sub", sys_dir, DIR_SEP);
   sprintf(disc_two_cue, "%s%stwo.cue",   sys_dir, DIR_SEP);
   sprintf(disc_two_bin, "%s%stwo.bin",   sys_dir, DIR_SEP);
   sprintf(disc_set,     "%s%sset.m3u",   sys_dir, DIR_SEP);
   return 1;
}

static void remove_work_dir(void)
{
   if (getenv("CORE_TEST_KEEP"))
   {
      printf("kept %s\n", sys_dir);
      return;
   }
   remove(disc_cue);
   remove(disc_bin);
   remove(disc_m3u);
   remove(disc_chd);
   remove(disc_bios);
   remove(disc_ogg);
   remove(disc_ogg_cue);
   remove(disc_ogg_bin);
   remove(disc_raw_cue);
   remove(disc_wav_cue);
   remove(disc_wav);
   remove(disc_ccd);
   remove(disc_img);
   remove(disc_sub);
   remove(disc_two_cue);
   remove(disc_two_bin);
   remove(disc_set);
#ifdef _WIN32
   _rmdir(sys_dir);
#else
   rmdir(sys_dir);
#endif
}

static void write_file(const char *path, const void *data, size_t size)
{
   FILE *f = fopen(path, "wb");
   if (!f || fwrite(data, 1, size, f) != size)
   {
      fprintf(stderr, "cannot write %s\n", path);
      exit(2);
   }
   fclose(f);
}

static unsigned branch_back(unsigned op, unsigned target)
{
   op2(op, (target - (pc + 2)) & 0xff);
   return pc;
}

/* Bank 0 holds the program, bank 1 a table of 16-byte command records:
 * length, response mode, delay, ten CDB bytes. */
static void build_bios(unsigned seed)
{
   unsigned i, n, loop, w, resp, cmd, status, message, irq, sel, d, bytes;
   rng_state = seed * 104729u + 3u;
   for (i = 0; i < ROM_SIZE; i++)
      rom[i] = (uint8_t)(rnd() >> 5);

   /* Commands */
   for (n = 0; n < 64; n++)
   {
      uint8_t *c   = rom + BANK + n * 16;
      unsigned lba;
      memset(c, 0, 16);
      c[0]         = 10;
      c[2]         = (uint8_t)(rnd() & 0x1f);
      switch (n < 2 ? 1 + n : rnd() % 8)
      {
         case 0:                 /* test unit ready / request sense */
            c[0] = 6;
            c[3] = (rnd() & 1) ? 0x00 : 0x03;
            break;
         case 1:                 /* play audio track 3 */
            lba  = T1_SECTORS + T2_SECTORS + rnd() % 200;
            c[3] = 0xd8;
            c[4] = 1;
            c[6] = (uint8_t)(lba >> 16);
            c[7] = (uint8_t)(lba >> 8);
            c[8] = (uint8_t)lba;
            c[2] = 0xff;
            break;
         case 2:                 /* end position, looping or not */
            lba  = T1_SECTORS + T2_SECTORS + 210 + rnd() % 200;
            c[3] = 0xd9;
            c[4] = (uint8_t)(1 + rnd() % 3);
            c[6] = (uint8_t)(lba >> 16);
            c[7] = (uint8_t)(lba >> 8);
            c[8] = (uint8_t)lba;
            c[2] = 0xff;
            break;
         case 3:                 /* pause */
            c[3] = 0xda;
            break;
         case 4:                 /* subchannel Q */
            c[3] = 0xdd;
            c[4] = 10;
            break;
         case 5:                 /* directory information */
            c[3] = 0xde;
            c[4] = (uint8_t)(rnd() % 3);
            c[5] = (uint8_t)(1 + rnd() % 3);
            break;
         default:                /* read sectors, by CPU or by ADPCM DMA */
            lba  = TRACK2_LBA + rnd() % (T2_SECTORS - 6);
            c[0] = 6;
            c[1] = (uint8_t)(rnd() & 1);
            c[3] = 0x08;
            c[4] = (uint8_t)(lba >> 16);
            c[5] = (uint8_t)(lba >> 8);
            c[6] = (uint8_t)lba;
            c[7] = (uint8_t)(1 + rnd() % 4);
            break;
      }
   }

   pc = 0;
   op1(0x78);
   op1(0xd4);
   op1(0xd8);
   op2(0xa9, 0xff); op2(0x53, 0x01);
   op2(0xa9, 0xf8); op2(0x53, 0x02);
   op2(0xa2, 0xff); op1(0x9a);
   op2(0xa9, 1); op2(0x53, 0x04);
   op2(0xa9, 0x80); op2(0x53, 0x08);
   op2(0xa9, 0x68); op2(0x53, 0x10);
   /* minimal display */
   vdc_reg(0x05, 0x0088);
   vdc_reg(0x09, 0x0010);
   vdc_reg(0x0a, 0x0202);
   vdc_reg(0x0b, 0x031f);
   vdc_reg(0x0c, 0x0f02);
   vdc_reg(0x0d, 0x00ef);
   vdc_reg(0x0e, 0x0003);
   op3(0x9c, 0x0402);
   op3(0x9c, 0x0403);
   block(0xe3, 0x4000, 0x0404, 0x0400);
   vdc_reg(0x00, 0x0000);
   op2(0x03, 0x02);
   /* ADPCM: rate, and a ramp in RAM */
   op2(0xa9, 0x0e); op3(0x8d, 0x180e);
   op2(0xa9, 0x01); op3(0x8d, 0x180f);

   op2(0x64, 0x20);
   op2(0xa9, 0x40); op2(0x85, 0x21);

   loop = pc;
   /* delay */
   op2(0xa0, 2);
   op2(0xb1, 0x20);
   op1(0xaa);
   d = pc;
   op2(0xa0, 0);
   w = pc;
   op1(0x48); op1(0x68); op1(0x48); op1(0x68); op1(0x48); op1(0x68);
   op1(0x88);
   branch_back(0xd0, w);
   op3(0xad, 0x1807);
   op3(0x8d, 0x1805);
   op3(0xad, 0x1805);
   op3(0xad, 0x1803);
   op1(0xca);
   branch_back(0xd0, d);

   /* response mode: DMA into ADPCM RAM */
   op2(0xa0, 1);
   op2(0xb1, 0x20);
   op2(0x85, 0x22);
   op2(0xf0, 0); n = pc;
   op2(0xa9, 0x80); op3(0x8d, 0x180d);
   op3(0x9c, 0x180d);
   op3(0x9c, 0x1808);
   op3(0x9c, 0x1809);
   op2(0xa9, 0x03); op3(0x8d, 0x180d);
   op2(0xa9, 0x02); op3(0x8d, 0x180b);
   rom[n - 1] = (uint8_t)(pc - n);

   /* select and send */
   sel = pc;
   op3(0xad, 0x1800);
   op2(0x29, 0x80);
   branch_back(0xd0, sel);
   op3(0x8d, 0x1800);
   op2(0xb2, 0x20);
   op1(0xaa);
   op2(0xa0, 3);
   cmd = pc;
   w   = pc;
   op3(0xad, 0x1800);
   op2(0x29, 0x40);
   branch_back(0xf0, w);
   op2(0xb1, 0x20);
   op3(0x8d, 0x1801);
   op2(0xa9, 0x80); op3(0x8d, 0x1802);
   w = pc;
   op3(0xad, 0x1800);
   op2(0x29, 0x40);
   branch_back(0xd0, w);
   op3(0x9c, 0x1802);
   op1(0xc8);
   op1(0xca);
   branch_back(0xd0, cmd);

   /* response */
   op2(0xa0, 0);
   resp = pc;
   op3(0xad, 0x1800);
   op2(0x29, 0xf8);
   op2(0xc9, 0xc8); op2(0xf0, 0); bytes   = pc;
   op2(0xc9, 0xd8); op2(0xf0, 0); status  = pc;
   op2(0xc9, 0xf8); op2(0xf0, 0); message = pc;
   branch_back(0x80, resp);

   rom[bytes - 1] = (uint8_t)(pc - bytes);
   op2(0xa5, 0x22);
   branch_back(0xd0, resp);
   op3(0xad, 0x1808);
   op3(0x99, 0x2300);
   op3(0x99, 0x6000);
   op3(0x8d, 0x0002);
   op3(0x8d, 0x0003);
   op1(0xc8);
   branch_back(0x80, resp);

   rom[status - 1] = (uint8_t)(pc - status);
   op3(0xad, 0x1801);
   op2(0xa9, 0x80); op3(0x8d, 0x1802);
   w = pc;
   op3(0xad, 0x1800);
   op2(0x29, 0x40);
   branch_back(0xd0, w);
   op3(0x9c, 0x1802);
   branch_back(0x80, resp);

   rom[message - 1] = (uint8_t)(pc - message);
   op3(0xad, 0x1801);
   op2(0xa9, 0x80); op3(0x8d, 0x1802);
   w = pc;
   op3(0xad, 0x1800);
   op2(0x29, 0x40);
   branch_back(0xd0, w);
   op3(0x9c, 0x1802);

   /* play what the DMA delivered */
   op2(0xa5, 0x22);
   op2(0xf0, 0); n = pc;
   op3(0x9c, 0x180b);
   op3(0x9c, 0x1808);
   op2(0xa9, 0x08); op3(0x8d, 0x1809);
   op2(0xa9, 0x10); op3(0x8d, 0x180d);
   op3(0x9c, 0x1808);
   op3(0x9c, 0x1809);
   op2(0xa9, 0x0c); op3(0x8d, 0x180d);
   op2(0xa9, 0x60); op3(0x8d, 0x180d);
   rom[n - 1] = (uint8_t)(pc - n);

   /* next record */
   op1(0x18);
   op2(0xa5, 0x20); op2(0x69, 16); op2(0x85, 0x20);
   op2(0x90, 2);
   op2(0xe6, 0x21);
   op2(0xa5, 0x21); op2(0xc9, 0x44); op2(0x90, 4);
   op2(0xa9, 0x40); op2(0x85, 0x21);
   op3(0x4c, 0xe000 + loop);

   irq = 0xe000 + pc;
   op1(0x40);
   vectors(irq, irq, irq, 0xe000);
}

static void write_bios(void)
{
   write_file(disc_bios, rom, ROM_SIZE);
}

static void put_be(uint8_t *p, unsigned long v, unsigned bytes)
{
   while (bytes--)
   {
      p[bytes] = (uint8_t)v;
      v      >>= 8;
   }
}

/* Uncompressed version 5 CHD of the same disc: 2448-byte frames, eight to a
 * hunk, tracks padded to four frames, big-endian audio. */
static void write_chd(const uint8_t *bin)
{
   static const unsigned sectors[3] = { T1_SECTORS, T2_SECTORS, T3_SECTORS };
   static const char *types[3]      = { "AUDIO", "MODE1", "AUDIO" };
   const unsigned hunkbytes         = 2448 * 8;
   unsigned frames                  = 0;
   unsigned t, i, hunks;
   size_t size;
   size_t meta                      = 1024;
   uint8_t *chd, *out;

   for (t = 0; t < 3; t++)
      frames += (sectors[t] + 3) & ~3u;
   hunks = (frames + 7) / 8;
   size  = (size_t)hunkbytes * (hunks + 1);
   chd   = (uint8_t*)calloc(1, size);

   memcpy(chd, "MComprHD", 8);
   put_be(chd + 8,  124, 4);
   put_be(chd + 12, 5, 4);
   put_be(chd + 32, (unsigned long)hunkbytes * hunks, 8);
   put_be(chd + 40, 124, 8);
   put_be(chd + 48, (unsigned long)meta, 8);
   put_be(chd + 56, hunkbytes, 4);
   put_be(chd + 60, 2448, 4);
   for (i = 0; i < hunks; i++)
      put_be(chd + 124 + i * 4, i + 1, 4);

   out = chd + hunkbytes;
   for (t = 0; t < 3; t++)
   {
      unsigned len = (t == 1) ? 2048 : 2352;
      char *text   = (char*)chd + meta + 16;

      sprintf(text, "TRACK:%u TYPE:%s SUBTYPE:NONE FRAMES:%u PREGAP:0 "
            "PGTYPE:MODE1 PGSUB:RW POSTGAP:0", t + 1, types[t], sectors[t]);
      memcpy(chd + meta, "CHT2", 4);
      put_be(chd + meta + 4, 1, 1);
      put_be(chd + meta + 5, (unsigned long)strlen(text) + 1, 3);
      put_be(chd + meta + 8, t < 2 ? (unsigned long)meta + 256 : 0, 8);
      meta += 256;

      for (i = 0; i < sectors[t]; i++)
      {
         unsigned j;
         for (j = 0; j < len; j++)
            out[j ^ (t == 1 ? 0 : 1)] = bin[j];
         bin += len;
         out += 2448;
      }
      out += 2448 * (((sectors[t] + 3) & ~3u) - sectors[t]);
   }
   write_file(disc_chd, chd, size);
   free(chd);
}

/* The same disc with track 3 in Ogg Vorbis, as three streams in a row */
static void write_ogg_cue(const uint8_t *bin, size_t bin_size)
{
   static const char cue[] =
      "FILE \"ogg.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2048\n"
      "    INDEX 01 00:02:00\n"
      "FILE \"audio.ogg\" OGG\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:00:00\n";
   size_t size  = sizeof(ogg_audio);
   uint8_t *ogg = (uint8_t*)malloc(size * 3);
   size_t i, j;

   for (i = 0; i < 3; i++)
   {
      uint8_t *link = ogg + size * i;
      memcpy(link, ogg_audio, size);
      /* Each has a serial number of its own */
      for (j = 0; j + 27 < size; j++)
         if (!memcmp(link + j, "OggS", 4))
            link[j + 14] = (uint8_t)(link[j + 14] + i);
   }
   write_file(disc_ogg_bin, bin, bin_size);
   write_file(disc_ogg, ogg, size * 3);
   write_file(disc_ogg_cue, cue, sizeof(cue) - 1);
   free(ogg);
}

static unsigned to_bcd(unsigned v)
{
   return ((v / 10) << 4) | (v % 10);
}

/* The Q subchannel of a sector, in the 96 bytes that .sub files keep */
static void write_sub(uint8_t *sub, unsigned lba)
{
   unsigned track = lba < TRACK2_LBA ? 0 : lba < TRACK2_LBA + T2_SECTORS
      ? 1 : 2;
   unsigned rel   = lba - (track == 0 ? 0 : track == 1 ? TRACK2_LBA
         : TRACK2_LBA + T2_SECTORS);
   unsigned aba   = lba + 150;
   unsigned crc   = 0;
   unsigned i, j;
   uint8_t *q     = sub + 12;

   memset(sub, 0, 96);
   q[0] = track == 1 ? 0x41 : 0x01;
   q[1] = (uint8_t)(track + 1);
   q[2] = 1;
   q[3] = (uint8_t)to_bcd(rel / 4500);
   q[4] = (uint8_t)to_bcd(rel / 75 % 60);
   q[5] = (uint8_t)to_bcd(rel % 75);
   q[7] = (uint8_t)to_bcd(aba / 4500);
   q[8] = (uint8_t)to_bcd(aba / 75 % 60);
   q[9] = (uint8_t)to_bcd(aba % 75);
   for (i = 0; i < 10; i++)
   {
      crc ^= (unsigned)q[i] << 8;
      for (j = 0; j < 8; j++)
         crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 0xffff;
   }
   put_be(q + 10, crc ^ 0xffff, 2);
}

/* The same disc with whole sectors of 2352 bytes, by a CloneCD control file
 * and by a cue sheet. Every data sector is damaged in a few places, within
 * what its parity can correct. */
static void write_raw(const uint8_t *bin)
{
   static const char cue[] =
      "FILE \"clone.img\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2352\n"
      "    INDEX 01 00:02:00\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:05:00\n";
   static const unsigned entries[6][5] = {
      /* point, control, minute, second, lba */
      { 0xa0, 0, 1, 0,  0 },
      { 0xa1, 0, 3, 0,  0 },
      { 0xa2, 0, 0, 13, T1_SECTORS + T2_SECTORS + T3_SECTORS },
      { 1,    0, 0, 2,  0 },
      { 2,    4, 0, 4,  TRACK2_LBA },
      { 3,    0, 0, 7,  TRACK2_LBA + T2_SECTORS }
   };
   unsigned sectors = T1_SECTORS + T2_SECTORS + T3_SECTORS;
   uint8_t *img     = (uint8_t*)malloc((size_t)sectors * 2352);
   uint8_t *sub     = (uint8_t*)malloc((size_t)sectors * 96);
   char ccd[1200];
   char *text       = ccd;
   unsigned i, j;

   for (i = 0; i < sectors; i++)
   {
      uint8_t *sector = img + (size_t)i * 2352;
      write_sub(sub + (size_t)i * 96, i);
      if (i >= TRACK2_LBA && i < TRACK2_LBA + T2_SECTORS)
      {
         memcpy(sector + 16, bin, 2048);
         bin += 2048;
         encode_mode1_sector(i + 150, sector);
         for (j = 0; j < 6; j++)
            sector[16 + (i * 131 + j * 397) % 2336] ^= (uint8_t)(1 + i + j);
      }
      else
      {
         memcpy(sector, bin, 2352);
         bin += 2352;
      }
   }

   text += sprintf(text, "[CloneCD]\nVersion=3\n[Disc]\nTocEntries=6\n"
         "Sessions=1\nDataTracksScrambled=0\n");
   for (i = 0; i < 6; i++)
      text += sprintf(text, "[Entry %u]\nSession=1\nPoint=0x%02x\nADR=0x01\n"
            "Control=0x%02x\nPMin=%u\nPSec=%u\nPLBA=%u\n", i, entries[i][0],
            entries[i][1], entries[i][2], entries[i][3], entries[i][4]);

   write_file(disc_img, img, (size_t)sectors * 2352);
   write_file(disc_sub, sub, (size_t)sectors * 96);
   write_file(disc_ccd, ccd, (size_t)(text - ccd));
   write_file(disc_raw_cue, cue, sizeof(cue) - 1);
   free(img);
   free(sub);
}

static void put_le(uint8_t *p, unsigned long v, unsigned bytes)
{
   while (bytes--)
   {
      *p++ = (uint8_t)v;
      v  >>= 8;
   }
}

/* The same disc with track 3 in a WAV file, that has more after the samples */
static void write_wav_cue(const uint8_t *samples, size_t size)
{
   static const char cue[] =
      "FILE \"ogg.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2048\n"
      "    INDEX 01 00:02:00\n"
      "FILE \"audio.wav\" WAVE\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:00:00\n";
   uint8_t *wav = (uint8_t*)calloc(1, size + 44 + 3000);

   memcpy(wav, "RIFF", 4);
   put_le(wav + 4, (unsigned long)size + 36 + 3000, 4);
   memcpy(wav + 8, "WAVEfmt ", 8);
   put_le(wav + 16, 16, 4);
   put_le(wav + 20, 1, 2);
   put_le(wav + 22, 2, 2);
   put_le(wav + 24, 44100, 4);
   put_le(wav + 28, 44100 * 4, 4);
   put_le(wav + 32, 4, 2);
   put_le(wav + 34, 16, 2);
   memcpy(wav + 36, "data", 4);
   put_le(wav + 40, (unsigned long)size, 4);
   memcpy(wav + 44, samples, size);
   memcpy(wav + 44 + size, "LIST", 4);
   put_le(wav + 48 + size, 2992, 4);

   write_file(disc_wav, wav, size + 44 + 3000);
   write_file(disc_wav_cue, cue, sizeof(cue) - 1);
   free(wav);
}

static void write_cue(int newline)
{
   static const char cue[] =
      "FILE \"disc.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2048\n"
      "    INDEX 01 00:02:00\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:05:00\n";
   write_file(disc_cue, cue, sizeof(cue) - (newline ? 1 : 2));
}

static void write_disc(unsigned seed)
{
   size_t audio1 = (size_t)T1_SECTORS * 2352;
   size_t data   = (size_t)T2_SECTORS * 2048;
   size_t audio3 = (size_t)T3_SECTORS * 2352;
   size_t size   = audio1 + data + audio3;
   size_t i;
   uint8_t *bin  = (uint8_t*)malloc(size);
   int32_t phase = 0;

   rng_state     = seed * 31u + 11u;
   for (i = 0; i < size; i++)
      bin[i] = (uint8_t)(rnd() >> 4);
   for (i = audio1 + data; i < size; i += 4)
   {
      int32_t l;
      int32_t r;
      phase      = (phase + 1500) & 0xffff;
      l          = (phase - 0x8000) / 4 + (int32_t)(rnd() & 0x3ff);
      r          = (0x8000 - phase) / 5;
      bin[i + 0] = (uint8_t)l;
      bin[i + 1] = (uint8_t)(l >> 8);
      bin[i + 2] = (uint8_t)r;
      bin[i + 3] = (uint8_t)(r >> 8);
   }
   write_file(disc_bin, bin, size);
   write_cue(1);
   write_file(disc_m3u, "disc.cue\n", 9);
   write_chd(bin);
   write_ogg_cue(bin, audio1 + data);
   write_raw(bin);
   write_wav_cue(bin + audio1 + data, audio3);
   free(bin);
}

/* A second disc, and a playlist of both and of one that is not there */
static void write_set(void)
{
   static const char cue[] =
      "FILE \"two.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2048\n"
      "    INDEX 01 00:02:00\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:05:00\n";
   static const char set[] =
      "#EXTM3U\r\n"
      "#LABEL:First\r\n"
      "disc.m3u\r\n"
      "#EXTINF:0,Second one\r\n"
      "two.cue\r\n"
      "set.m3u\r\n"
      "\r\n"
      "gone.cue";
   write_disc(2);
   remove(disc_two_bin);
   if (rename(disc_bin, disc_two_bin))
      exit(2);
   write_file(disc_two_cue, cue, sizeof(cue) - 1);
   write_file(disc_set, set, sizeof(set) - 1);
   write_disc(1);
}

/* A disc that starts by itself: track 2 begins with what the system card looks
 * for, and then has a program that calls functions of it. */

#define BOOT_LBA   150
#define BOOT_DATA  40
#define BOOT_AUDIO 300
#define BOOT_CODE  0x4000

static void boot_set(unsigned addr, unsigned val)
{
   op2(0xa9, val);
   op2(0x85, addr);
}

/* The last of the bytes from $20F8 on are for the record and the mode. */
static void boot_call(unsigned function, unsigned long ax_bx,
      unsigned long cx_dx, unsigned result)
{
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      boot_set(0xf8 + i, (unsigned)(ax_bx >> (i * 8)) & 0xff);
      boot_set(0xfc + i, (unsigned)(cx_dx >> (i * 8)) & 0xff);
   }
   op3(0x20, function);
   op2(0x85, result);
}

/* A long note for the sound driver, in the bank at $8000 */
static void boot_play(void)
{
   static const uint8_t functions[][3] =
   {
      { 0, 1, 0 },                                 /* On, by the picture */
      { 2, 2, 0 },
      { 3, 0x80, 0x80 },                           /* That of the program */
      { 4, 0x00, 0x87 },                           /* The index at $8700 */
      { 11, 0, 0 }
   };
   static const uint8_t tune[] =
   {
      0x02, 0x87,                                  /* Where it is */
      0x04, 0x05, 0x87,                            /* Only channel 3 */
      0xd0, 0, 0xdd, 0xf0, 0xe5, 0, 0xe6, 0,       /* On the left */
      0xd5, 0xa0, 250, 0xff                        /* A of 880 Hz */
   };
   unsigned i;
   for (i = 0; i < sizeof(functions) / sizeof(functions[0]); i++)
   {
      boot_set(0xf8, functions[i][1]);
      boot_set(0xf9, functions[i][2]);
      boot_set(0xff, functions[i][0]);
      op3(0x20, 0xe0d8);                           /* PSG_BIOS */
   }
   memcpy(rom + 0x700, tune, sizeof(tune));
}

/* What the graphics driver does, each as the 8 bytes from $20F8 on */
#define BOOT_FONT 0x47f0
static const uint8_t boot_drawing[][8] =
{
   { 0x00, 0x10, 0x00, 0x2c, 0, 0, 0, 0x00 },      /* The area is at $1000 */
   { 0, 0, 0, 0, 0, 0, 0, 0x04 },
   { 10, 10, 17, 40, 0, 0, 5, 0x07 },              /* A line */
   { 11, 13, 0, 0, 0, 0, 0, 0x06 },
   { 10, 13, 0, 0, 0, 0, 0, 0x06 },
   { 10, 50, 20, 50, 0, 0, 7, 0x07 },              /* Without the last dot */
   { 19, 50, 0, 0, 0, 0, 0, 0x06 },
   { 20, 50, 0, 0, 0, 0, 0, 0x06 },
   { 60, 60, 25, 20, 0, 0, 9, 0x08 },              /* A box, and fills in it */
   { 30, 30, 0, 0, 0, 0, 12, 0x0a },
   { 59, 59, 0, 0, 0, 0, 0, 0x06 },
   { 61, 61, 0, 0, 0, 0, 0, 0x06 },
   { 30, 30, 0x00, 0x02, 0, 0, 3, 0x0b },
   { 26, 21, 0, 0, 0, 0, 0, 0x06 },
   { 4, 0, 0, 0, 0, 0, 0, 0x0d },                  /* A character of its own */
   { 100, 100, BOOT_FONT & 0xff, BOOT_FONT >> 8, 0x42, 0, 6, 0x0e },
   { 100, 115, 0, 0, 0, 0, 0, 0x06 },
   { 100, 101, 0, 0, 0, 0, 0, 0x06 },
   { 130, 100, BOOT_FONT & 0xff, BOOT_FONT >> 8, 0x02, 0x11, 6, 0x0f },
   { 131, 131, 0, 0, 0, 0, 0, 0x06 },
   { 131, 102, 0, 0, 0, 0, 0, 0x06 }
};
#define BOOT_DRAWN (sizeof(boot_drawing) / sizeof(boot_drawing[0]))

static void boot_draw(void)
{
   unsigned loop, copy;

   memcpy(rom + 0x720, boot_drawing, sizeof(boot_drawing));
   memset(rom + (BOOT_FONT & 0x7ff), 0, 16);
   rom[BOOT_FONT & 0x7ff]       = 0x80;
   rom[(BOOT_FONT & 0x7ff) + 1] = 0x01;

   boot_set(0x55, 0);
   op2(0xa2, 0);
   loop = pc;
   op2(0xa0, 0);
   copy = pc;
   op3(0xbd, BOOT_CODE + 0x720);
   op3(0x99, 0x20f8);
   op1(0xe8);
   op1(0xc8);
   op2(0xc0, 8);
   branch_back(0xd0, copy);
   op1(0xda);
   op3(0x20, 0xe0db);                              /* GRP_BIOS */
   op1(0xfa);
   op2(0xa4, 0x55);
   op2(0xa5, 0xed);                                /* What a dot was */
   op3(0x99, 0x2a80);
   op2(0xe6, 0x55);
   op2(0xe0, (unsigned)sizeof(boot_drawing));
   branch_back(0xd0, loop);
}

/* The caller frees what it returns, which is all of the disc. */
static uint8_t *write_boot_disc(void)
{
   static const char cue[] =
      "FILE \"two.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2048\n"
      "    INDEX 01 00:02:00\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:02:40\n";
   static const char name[12]     = "\0\1TEST FILE";
   const size_t size              = (size_t)(BOOT_LBA + BOOT_AUDIO) * 2352
      + BOOT_DATA * 2048;
   size_t i;
   unsigned loop;
   uint8_t *data;
   uint8_t *bin                   = (uint8_t*)malloc(size);

   rng_state = 77;
   for (i = 0; i < size; i++)
      bin[i] = (uint8_t)(rnd() >> 4);
   data      = bin + BOOT_LBA * 2352;

   memset(rom, 0, 2048);
   pc = 0;
   op2(0x03, 0x01);                                /* Of the opening */
   op2(0x13, 0x00);
   op2(0x23, 0x70);
   op2(0x03, 0x02);
   block(0xf3, 0x0002, 0x2b00, 0x40);
   op2(0x03, 0x01);
   op2(0x13, 0xe0);
   op2(0x23, 0x03);
   op2(0x03, 0x02);
   block(0xf3, 0x0002, 0x2b40, 0x40);
   boot_call(0xe036, 0x2b800040UL, 0x00000800UL, 0x59);   /* AD_READ */
   op3(0xad, 0xfff5);                              /* The first CD RAM bank */
   op2(0x85, 0x54);
   op3(0x20, 0xe05a);                              /* EX_GETVER */
   op2(0x86, 0x40);
   boot_call(0xe009, 0x30000002UL, 0x01030000UL, 0x41);   /* CD_READ */
   boot_call(0xe009, 0x00820005UL, 0x02050000UL, 0x42);
   boot_call(0xe033, 0x00000001UL, 0x000a0000UL, 0x43);   /* AD_TRANS */
   boot_call(0xe036, 0x00840800UL, 0x02000000UL, 0x44);   /* AD_READ */
   op2(0xa9, 99);
   op3(0x20, 0xe0b4);                              /* EX_BINBCD */
   op2(0x85, 0x45);
   boot_call(0xe0c3, 0x56781234UL, 0, 0x4f);       /* MA_MUL16U */
   for (i = 0; i < 4; i++)
   {
      op2(0xa5, 0xfc + (unsigned)i);
      op2(0x85, 0x49 - (unsigned)i);
   }
   for (i = 0; i < 12; i++)
   {
      op2(0xa9, (uint8_t)name[i]);
      op3(0x8d, 0x2800 + (unsigned)i);
   }
   for (i = 0; i < 5; i++)
   {
      op2(0xa9, (uint8_t)"SAVED"[i]);
      op3(0x8d, 0x2820 + (unsigned)i);
   }
   boot_call(0xe051, 0x28202800UL, 0x00000005UL, 0x4a);   /* BM_WRITE */
   boot_call(0xe04e, 0x29002800UL, 0x00000005UL, 0x4b);   /* BM_READ */
   boot_call(0xe009, 0x3f000001UL, 0x0100ff00UL, 0x4c);
   boot_call(0xe024, 0, 0, 0x4d);                  /* CD_CONTNTS */
   op2(0xa5, 0xf8);
   op2(0x85, 0x4d);
   op2(0xa5, 0xf9);
   op2(0x85, 0x4e);
   boot_call(0xe060, 0x2a0088eaUL, 0, 0x51);       /* EX_GETFNT */
   boot_call(0xe060, 0x2a2088eaUL, 0x01000000UL, 0x52);
   boot_call(0xe060, 0x2a40849fUL, 0, 0x53);
   boot_draw();
   boot_call(0xe0e7, 0x20000001UL, 0x000a0000UL, 0x56);   /* Data for ADPCM */
   loop = pc;
   op3(0x20, 0xe0ea);                              /* Until it is there */
   branch_back(0x90, loop);
   op2(0x85, 0x57);
   boot_call(0xe036, 0x00850800UL, 0x02002000UL, 0x58);   /* AD_READ */
   boot_play();
   boot_set(0x4f, 0x5a);
   loop = pc;
   op3(0x20, 0xe07b);                              /* EX_VSYNC */
   op2(0xe6, 0x50);
   op3(0xad, 0x2241);
   op3(0x8d, 0x0400);
   branch_back(0x80, loop);

   if (pc > 0x700)
      exit(2);
   memcpy(data + 2 * 2048, rom, 2048);

   data     += 2048;
   memset(data, 0, 2048);
   data[2]   = 2;                                  /* Record, and how many */
   data[3]   = 1;
   data[5]   = BOOT_CODE >> 8;                     /* Where to, and start */
   data[7]   = BOOT_CODE >> 8;
   for (i = 0; i < 5; i++)
      data[8 + i] = (uint8_t)i;
   data[0x0d] = 0x43;                              /* Picture and ADPCM */
   data[0x10] = 5;
   data[0x11] = 2;
   data[0x13] = 0x70;
   data[0x16] = 10;
   data[0x17] = 2;
   strcpy((char*)data + 0x20, "PC Engine CD-ROM SYSTEM");

   write_file(disc_two_bin, bin, size);
   write_file(disc_two_cue, cue, sizeof(cue) - 1);
   return bin;
}
