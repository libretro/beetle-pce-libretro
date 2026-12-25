/* Regression tests */

/* Fills freed heap blocks with a pattern, so that members a constructor
 * leaves unset differ from one session to the next. */
static void dirty_heap(int value)
{
   void *block[64];
   unsigned i;
   for (i = 0; i < 64; i++)
   {
      size_t size = (size_t)64 << (i & 7);
      if ((block[i] = malloc(size)))
         memset(block[i], value, size);
   }
   for (i = 0; i < 64; i++)
      free(block[i]);
}

static int session(hashes_t *out, const char *path, const char *ext,
      unsigned frames)
{
   int is_rom = !strcmp(ext, "pce") || !strcmp(ext, "sgx");
   if (!start(path, is_rom ? rom : NULL, is_rom ? ROM_SIZE : 0, ext))
      return 0;
   run_frames(frames);
   *out = hashes;
   stop();
   return video_calls == frames;
}

/* One frame of video per run, and audio that never strays by more than the
 * rounding of the sample clock from what was emitted before. */
static int check_pacing(void)
{
   unsigned i;
   int ok        = 1;
   size_t before = 0;
   if (!start("rom.pce", rom, ROM_SIZE, "pce"))
      return 0;
   for (i = 1; i <= 300; i++)
   {
      core.run();
      ok     = ok && video_calls == i;
      ok     = ok && (i < 3 || (audio_frames - before > 650
               && audio_frames - before < 820));
      before = audio_frames;
   }
   stop();
   return ok;
}

/* Blanks a named field of a state */
static void clear_field(uint8_t *state, size_t size, const char *name,
      size_t bytes)
{
   size_t len = strlen(name);
   size_t i;
   for (i = 0; i + len + 4 + bytes <= size; i++)
      if (!memcmp(state + i, name, len))
      {
         memset(state + i + len + 4, 0, bytes);
         return;
      }
}

/* Two frames in three are hidden: the others, the sound and the machine must
 * not notice. The horizontal BG position is reloaded on every line. */
static int check_hidden_frames(const char *path, const char *ext)
{
   uint8_t *end[2];
   uint64_t video[2], audio[2];
   size_t size = 0;
   unsigned i, pass;
   int ok      = 1;
   int is_rom  = !strcmp(ext, "pce") || !strcmp(ext, "sgx");
   for (pass = 0; pass < 2; pass++)
   {
      if (!start(path, is_rom ? rom : NULL, is_rom ? ROM_SIZE : 0, ext))
         return 0;
      video[pass] = 0;
      for (i = 0; i < 151; i++)
      {
         hide_frames  = (int)pass;
         hashes.video = 0;
         core.run();
         if (!(i % 3))
            video[pass] = video[pass] * 31 + hashes.video;
      }
      hide_frames = 0;
      audio[pass] = hashes.audio;
      size        = core.serialize_size();
      end[pass]   = (uint8_t*)calloc(1, size);
      ok          = ok && core.serialize(end[pass], size);
      clear_field(end[pass], size, "BG_XOffset", 4);
      stop();
   }
   ok = ok && audio[0] == audio[1] && !memcmp(end[0], end[1], size);
   if (!is_rom)
      ok = ok && video[0] == video[1];
   free(end[0]);
   free(end[1]);
   return ok;
}

/* Loading a state must lead to the state that followed it */
static int check_replay(const char *path, const char *ext)
{
   size_t size;
   uint8_t *buf;
   uint8_t *end[2];
   unsigned i, pass;
   int ok;
   int is_rom = !strcmp(ext, "pce") || !strcmp(ext, "sgx");
   /* Turbo and pad mode toggles belong to the player, not to the state */
   input_mask = 0xffff & ~((1u << RETRO_DEVICE_ID_JOYPAD_X)
         | (1u << RETRO_DEVICE_ID_JOYPAD_Y)
         | (1u << RETRO_DEVICE_ID_JOYPAD_L2)
         | (1u << RETRO_DEVICE_ID_JOYPAD_L3)
         | (1u << RETRO_DEVICE_ID_JOYPAD_R3));
   if (!start(path, is_rom ? rom : NULL, is_rom ? ROM_SIZE : 0, ext))
      return 0;
   size = core.serialize_size();
   buf  = (uint8_t*)malloc(size + 1);
   for (i = 0; i < 120; i++)
      core.run();
   buf[size] = 0x5a;
   ok        = core.serialize(buf, size) && buf[size] == 0x5a;
   /* a buffer that is too small is refused and not overrun */
   {
      uint8_t *tiny  = (uint8_t*)malloc(101);
      tiny[100]      = 0xa5;
      ok             = ok && !core.serialize(tiny, 100) && tiny[100] == 0xa5;
      free(tiny);
   }
   for (pass = 0; pass < 2; pass++)
   {
      if (pass)
         ok = ok && core.unserialize(buf, size);
      poll_seed = 77;
      for (i = 0; i < 90; i++)
         core.run();
      end[pass] = (uint8_t*)calloc(1, size);
      ok        = ok && core.serialize(end[pass], size);
      /* the debugger's running clock */
      clear_field(end[pass], size, "PCE_TimestampBase", 8);
   }
   ok = ok && !memcmp(end[0], end[1], size);
   free(end[0]);
   free(end[1]);
   input_mask = 0xffff;
   free(buf);
   stop();
   return ok;
}

/* The dot clock register rewritten hundreds of times in every frame */
static int check_dot_clock_writes(void)
{
   unsigned loop;
   int ok = 1;
   memset(rom, 0xff, ROM_SIZE);
   pc = 0;
   op1(0x78);
   op1(0xd4);
   op2(0xa9, 0xff); op2(0x53, 0x01);
   op2(0xa9, 0xf8); op2(0x53, 0x02);
   op2(0xa2, 0xff); op1(0x9a);
   vdc_reg(0x05, 0x0000);
   vdc_reg(0x0a, 0x0202);
   vdc_reg(0x0b, 0x031f);
   vdc_reg(0x0c, 0x0f02);
   vdc_reg(0x0d, 0x00ef);
   vdc_reg(0x0e, 0x0003);
   op1(0x82);
   loop = pc;
   op1(0xe8);
   op1(0x8a);
   op2(0x29, 0x01);
   op3(0x8d, 0x0400);
   branch_back(0x80, loop);
   vectors(0xe000 + loop, 0xe000 + loop, 0xe000 + loop, 0xe000);
   if (!start("rom.pce", rom, ROM_SIZE, "pce"))
      return 0;
   run_frames(20);
   ok = video_calls == 20 && width_max <= 1120;
   stop();
   return ok;
}

static int check_missing(const char *path, const char *ext)
{
   if (!start(path, NULL, 0, ext))
      return 1;
   stop();
   return 0;
}

static int run_checks(void)
{
   hashes_t a, b;
   int failed  = 0;
   int ok;

   build_rom(1, 0);
   failed += report("one video frame and steady audio per run",
         check_pacing());
   failed += report("state replay", check_replay("rom.pce", "pce"));

   dirty_heap(0x00);
   ok      = session(&a, "rom.pce", "pce", 120);
   dirty_heap(0xa5);
   ok      = ok && session(&b, "rom.pce", "pce", 120);
   failed += report("identical sessions save identical states",
         ok && same(&a, &b));

   use_bitmasks = 0;
   ok           = session(&b, "rom.pce", "pce", 120);
   use_bitmasks = 1;
   failed      += report("input with and without bitmasks",
         ok && same(&a, &b));

   frontend_persistent = 1;
   ok                  = session(&b, "rom.pce", "pce", 120);
   frontend_persistent = 0;
   failed             += report("content lent by the frontend",
         ok && same(&a, &b));

   write_file(disc_bios, rom, ROM_SIZE);
   no_ext_info = 1;
   ok          = session(&b, disc_bios, "pce", 120);
   no_ext_info = 0;
   failed     += report("content loaded from a path", ok && same(&a, &b));
   remove(disc_bios);

   failed += report("hidden frames",
         check_hidden_frames("rom.pce", "pce"));

   build_rom(1, 1);
   failed += report("state replay, two VDCs",
         check_replay("rom.sgx", "sgx"));
   failed += report("dot clock rewritten on every line",
         check_dot_clock_writes());
   failed += report("header without content is refused",
         !start("rom.pce", rom, 512, "pce"));

   build_bios(1);
   write_disc(1);
   failed += report("missing system card is refused",
         check_missing(disc_cue, "cue"));
   write_bios();
   failed += report("CD state replay", check_replay(disc_cue, "cue"));
   failed += report("hidden CD frames", check_hidden_frames(disc_cue, "cue"));
   ok      = session(&a, disc_cue, "cue", 400);
   failed += report("cue/bin", ok);
   ok      = session(&b, disc_m3u, "m3u", 400);
   failed += report("m3u playlist", ok && same(&a, &b));

   offer_vfs = 1;
   vfs_opens = 0;
   ok        = session(&b, disc_chd, "chd", 400);
   offer_vfs = 0;
   failed   += report("CHD matches cue/bin",
         ok && a.video == b.video && a.audio == b.audio);
   failed   += report("CHD opened through the frontend file system",
         ok && vfs_opens >= 2);

   ok      = session(&b, disc_raw_cue, "cue", 400);
   failed += report("damaged raw sectors are corrected",
         ok && a.video == b.video && a.audio == b.audio);
   ok      = session(&b, disc_ccd, "ccd", 400);
   failed += report("ccd/img/sub",
         ok && a.video == b.video && a.audio == b.audio);
   ok      = session(&b, disc_wav_cue, "cue", 400);
   failed += report("WAV track",
         ok && a.video == b.video && a.audio == b.audio);

   ok      = session(&b, disc_ogg_cue, "cue", 400);
   failed += report("Ogg Vorbis track",
         ok && a.video == b.video && b.audio && a.audio != b.audio);
   failed += report("CD state replay, Ogg Vorbis",
         check_replay(disc_ogg_cue, "cue"));
   ok      = 1;
   remove(disc_sub);
   ok      = ok && check_missing(disc_ccd, "ccd");
   remove(disc_ogg);
   ok      = ok && check_missing(disc_ogg_cue, "cue");
   write_file(disc_ogg, disc_bin, sizeof(disc_bin));
   ok      = ok && check_missing(disc_ogg_cue, "cue");
   remove(disc_bin);
   ok      = ok && check_missing(disc_cue, "cue");
   ok      = ok && check_missing(disc_m3u, "m3u");
   remove(disc_cue);
   ok      = ok && check_missing(disc_cue, "cue");
   remove(disc_chd);
   ok      = ok && check_missing(disc_chd, "chd");
   ok      = ok && check_missing("missing.ccd", "ccd");
   failed += report("missing images are refused", ok);

   printf("%d failed\n", failed);
   return failed ? 1 : 0;
}
