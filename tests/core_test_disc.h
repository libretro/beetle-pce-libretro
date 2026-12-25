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

static void write_disc(unsigned seed)
{
   static const char cue[] =
      "FILE \"disc.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 MODE1/2048\n"
      "    INDEX 01 00:02:00\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:05:00\n";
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
   write_file(disc_cue, cue, sizeof(cue) - 1);
   write_file(disc_m3u, "disc.cue\n", 9);
   write_chd(bin);
   write_ogg_cue(bin, audio1 + data);
   free(bin);
}
