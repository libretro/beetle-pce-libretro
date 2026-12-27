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
   unsigned i, pass;
   int ok = 1;

   /* As it is mixed, and resampled */
   for (pass = 0; pass < 2; pass++)
   {
      size_t before        = 0;
      const double rate    = pass ? 44100 : 21477272.727273 / 384;

      opt_key[opt_count]   = "pce_sound_rate";
      opt_val[opt_count++] = pass ? "44100" : "native";
      ok                   = ok && start("rom.pce", rom, ROM_SIZE, "pce");
      opt_count--;
      if (!ok)
         return 0;
      for (i = 1; i <= 300; i++)
      {
         core.run();
         ok     = ok && video_calls == i;
         ok     = ok && (i < 3 || (audio_frames - before > rate / 68
                  && audio_frames - before < rate / 54));
         before = audio_frames;
      }
      /* A frame has 263 lines, or else 262. */
      ok        = ok && audio_rate > rate - 0.01
         && audio_rate < rate + 0.01
         && audio_frames > 299 * rate * 1365 * 262 / 21477272.727273
         && audio_frames < 301 * rate * 1365 * 263 / 21477272.727273;
      stop();
   }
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

/* What a state shows does not depend on what was in VRAM before it is loaded:
 * the game's own, that of a new session, and nothing at all */
static int check_state_picture(const char *path, const char *ext)
{
   uint64_t video[3];
   uint8_t *state = NULL, *blank;
   size_t size    = 0;
   unsigned i, pass;
   int ok         = 1;

   input_mask     = 0;
   for (pass = 0; pass < 3; pass++)
   {
      if (pass < 2 && !start(path, rom, ROM_SIZE, ext))
         return 0;
      if (!pass)
      {
         size  = core.serialize_size();
         state = (uint8_t*)malloc(size);
         for (i = 0; i < 60; i++)
            core.run();
         ok    = core.serialize(state, size);
      }
      else
      {
         if (pass == 2)
         {
            blank = (uint8_t*)malloc(size);
            memcpy(blank, state, size);
            clear_field(blank, size, "VRAM", 65536);
            ok    = ok && core.unserialize(blank, size);
            free(blank);
         }
         core.run();
         ok = ok && core.unserialize(state, size);
      }

      /* The rest of the frame that it was saved in */
      core.run();
      hashes.video = 0;
      for (i = 0; i < 20; i++)
         core.run();
      video[pass] = hashes.video;
      if (pass != 1)
         stop();
   }
   input_mask     = 0xffff;
   free(state);
   return ok && video[0] == video[1] && video[0] == video[2];
}

/* Plays the same with and without running a frame ahead, where every frame is
 * run twice and heard once. What is thrown away must not be in what is heard. */
static int check_run_ahead(const char *path, const char *ext)
{
   enum { FRAMES = 150 };
   int16_t *sound[2];
   size_t count[2], size, i;
   uint8_t *buf = NULL;
   unsigned pass, f;
   int is_rom   = !strcmp(ext, "pce") || !strcmp(ext, "sgx");
   int ok       = 1;

   input_mask   = 0x1ff & ~(1u << RETRO_DEVICE_ID_JOYPAD_Y);
   for (pass = 0; pass < 2; pass++)
   {
      sound[pass] = (int16_t*)calloc(2 * FRAMES + 4, 1100 * 4);
      if (!start(path, is_rom ? rom : NULL, is_rom ? ROM_SIZE : 0, ext))
         return 0;
      record      = sound[pass];
      size        = core.serialize_size();
      buf         = (uint8_t*)malloc(size);
      av_flags    = 3;
      for (f = 0; f < FRAMES; f++)
      {
         if (pass && f)
         {
            /* The one before this again, unheard */
            ok        = ok && core.unserialize(buf, size);
            av_flags  = 4;
            poll_seed = (f - 1) * 7919;
            i         = audio_frames;
            core.run();
            ok        = ok && audio_frames == i;
         }
         if (pass)
            ok        = ok && core.serialize(buf, size);
         av_flags     = 3;
         poll_seed    = f * 7919;
         core.run();
      }
      count[pass] = audio_frames;
      record      = NULL;
      av_flags    = -1;
      free(buf);
      stop();
   }
   input_mask   = 0xffff;

   for (i = 0; i < count[0] * 2 && !sound[0][i]; i++);
   ok = ok && i < count[0] * 2 && count[0] == count[1]
      && !memcmp(sound[0], sound[1], count[0] * 4);
   free(sound[0]);
   free(sound[1]);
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

/* A program for one bank, that runs from its start with RAM at $2000 */
static uint8_t tiny[2 * BANK];
static size_t tiny_pos;

static void tiny_begin(void)
{
   static const uint8_t init[] = {
      0x78,             /* sei */
      0xa9, 0xf8,       /* lda #$f8 */
      0x53, 0x02        /* tam #$02 */
   };
   memset(tiny, 0, sizeof(tiny));
   memcpy(tiny, init, sizeof(init));
   tiny[0x1fff] = 0xe0;
   tiny_pos     = sizeof(init);
}

static void tiny_op(unsigned op, unsigned arg)
{
   tiny[tiny_pos++] = (uint8_t)op;
   tiny[tiny_pos++] = (uint8_t)arg;
   if (op == 0xad || op == 0x8d || op == 0x6d)
      tiny[tiny_pos++] = (uint8_t)(arg >> 8);
}

/* Goes back to a position for ever */
static void tiny_loop(size_t to)
{
   tiny_op(0x80, (unsigned)(to - (tiny_pos + 2)) & 0xff);
}

/* A program that counts while it waits, 15 cycles for each, and is interrupted
 * at lines 50 and 150, and by 17 sprites on lines 100 to 115. Each interrupt
 * notes the count, which tells when it came: a line has 455 cycles. */
static int check_waiting(void)
{
   enum { SEEN = 0x200, COUNTS = 0x280 };
   enum { FIRST = 0x40 + 50, SECOND = 0x40 + 150 };
   static const uint8_t setup[] = {
      0x78, 0xd4,                      /* sei, csh */
      0xa9, 0xff, 0x53, 0x01,          /* lda #$ff, tam #$01 */
      0xa9, 0xf8, 0x53, 0x02,          /* lda #$f8, tam #$02 */
      0xa2, 0xff, 0x9a, 0xe8,          /* ldx #$ff, txs, inx */
      0x64, 0x20, 0x64, 0x21,          /* stz $20, stz $21 */
      0xa9, FIRST, 0x85, 0x22,         /* lda #FIRST, sta $22 */
      0x03, 0x00, 0x13, 0x00, 0x23, 0x7f, 0x03, 0x02,
      0xe3, 0x00, 0xe2, 0x02, 0x00, 17 * 8, 0x00,     /* tia sprites */
      0x03, 0x09, 0x13, 0x10, 0x23, 0x00,
      0x03, 0x0a, 0x13, 0x02, 0x23, 0x02,
      0x03, 0x0b, 0x13, 0x1f, 0x23, 0x03,
      0x03, 0x0c, 0x13, 0x02, 0x23, 0x0f,
      0x03, 0x0d, 0x13, 0xef, 0x23, 0x00,
      0x03, 0x0e, 0x13, 0x03, 0x23, 0x00,
      0x03, 0x0f, 0x13, 0x10, 0x23, 0x00,
      0x03, 0x13, 0x13, 0x00, 0x23, 0x7f,
      0x03, 0x05, 0x13, 0xc6, 0x23, 0x00,
      0x03, 0x06, 0x13, FIRST, 0x23, 0x00,
      0x58,                            /* cli */
      0xee, 0x21, 0x20,                /* inc $2021 */
      0xa5, 0x20, 0xf0, 0xf9           /* lda $20, beq */
   };
   static const uint8_t handler[] = {
      0x48, 0xad, 0x00, 0x00,          /* pha, lda $0000 */
      0x9d, 0x00, 0x22,                /* sta $2200,x */
      0x29, 0x04, 0xf0, 0x0b,          /* and #$04, beq */
      0xa5, 0x22, 0x49, FIRST ^ SECOND, 0x85, 0x22,
      0x8d, 0x02, 0x00, 0xea, 0xea,    /* sta $0002 */
      0xa5, 0x21, 0x9d, 0x80, 0x22,    /* lda $21, sta $2280,x */
      0xe8, 0x68, 0x40                 /* inx, pla, rti */
   };
   const uint8_t *ram;
   unsigned i;
   unsigned found = 0;
   int ok         = 1;

   tiny_begin();
   memcpy(tiny, setup, sizeof(setup));
   memcpy(tiny + 0x100, handler, sizeof(handler));
   tiny[0x1ff8]             = 0x00;
   tiny[0x1ff9]             = 0xe1;
   for (i = 0; i < 17; i++)
   {
      tiny[0x200 + i * 8]     = 64 + 100;
      tiny[0x200 + i * 8 + 2] = (uint8_t)(32 + i * 8);
   }

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   for (i = 0; i < 6; i++)
      core.run();
   ram = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);

   /* From the second frame on, after the sprites have come */
   for (i = 40; i < 90; i++)
   {
      const int was   = ram[SEEN + i - 1] & 0x06;
      const int is    = ram[SEEN + i] & 0x06;
      const int count = (uint8_t)(ram[COUNTS + i] - ram[COUNTS + i - 1]);
      const int lines = (was == 4 && is == 2) ? 50
         : (was == 2 && is == 4) ? 35 : (was == 2 && is == 2) ? 1 : 0;
      int off;

      if (!lines)
         continue;

      /* Less the time that the last one took, and as the count wraps around */
      off = (lines * 455 - 90 - count * 15) % (256 * 15);
      if (off < -128 * 15)
         off += 256 * 15;
      else if (off > 128 * 15)
         off -= 256 * 15;
      ok = ok && abs(off) < 100;
      found++;
   }
   stop();
   return ok && found > 30;
}

/* Runs a program that starts with the last two bytes of a page and goes on in
 * the next. SET has to count for the instruction after it, and for no other. */
static int check_across_pages(void)
{
   static const uint8_t before[] = { 0xad, 0x34 };      /* lda $2234 */
   static const uint8_t after[]  = {
      0x22,
      0x18, 0xf4, 0x65, 0x50,          /* clc, set, adc $50 */
      0xf4, 0xea, 0x65, 0x50,          /* set, nop, adc $50 */
      0x85, 0x51,                      /* sta $51 */
      0x08, 0x68, 0x85, 0x52,          /* php, pla, sta $52 */
      0x64, 0x40, 0x60                 /* stz $40, rts */
   };
   uint8_t *ram;
   size_t loop;
   int ok;

   tiny_begin();
   tiny_op(0x53, 0x04);             /* tam #$04, the same RAM behind it */
   tiny_op(0x64, 0x40);
   tiny_op(0xa2, 0x60);             /* ldx #$60 */
   loop = tiny_pos;
   tiny_op(0xa5, 0x40);
   tiny_op(0xf0, 0xfc);             /* beq */
   tiny[tiny_pos++] = 0x20;         /* jsr $3ffe */
   tiny[tiny_pos++] = 0xfe;
   tiny[tiny_pos++] = 0x3f;
   tiny_loop(loop);

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   core.run();
   ram = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   memcpy(ram + 0x1ffe, before, sizeof(before));
   memcpy(ram, after, sizeof(after));
   ram[0x234] = 0x11;
   ram[0x50]  = 0x22;
   ram[0x60]  = 0x44;
   ram[0x40]  = 1;
   core.run();
   ok = !ram[0x40] && ram[0x60] == 0x66 && ram[0x51] == 0x33
      && !(ram[0x52] & 0x20);
   stop();
   return ok;
}

/* A square wave of 32 samples of 254 clocks on the left, and once it is off,
 * silence: whatever went up has come down again. "volume" is that of the
 * channel, and "tone" gets how loud it is. */
static int check_tone(const char *volume, int *tone)
{
   enum { FRAMES = 60 };
   static const uint8_t regs[][2] = {
      { 0, 0 }, { 1, 0xff }, { 2, 0xfe }, { 3, 0 }, { 5, 0xf0 }
   };
   uint8_t *ram;
   size_t loop, first, last, i;
   unsigned j;
   unsigned crossings = 0;
   int peak           = 0;
   int ok             = 1;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x01);             /* tam #$01 */
   for (j = 0; j < 5; j++)
   {
      tiny_op(0xa9, regs[j][1]);
      tiny_op(0x8d, 0x0800 + regs[j][0]);
   }
   for (j = 0; j < 32; j++)
   {
      tiny_op(0xa9, j < 16 ? 0x1f : 0);
      tiny_op(0x8d, 0x0806);
   }
   tiny_op(0xa9, 0x9f);
   tiny_op(0x85, 0x20);
   loop = tiny_pos;
   tiny_op(0xa5, 0x20);
   tiny_op(0x8d, 0x0804);
   tiny_loop(loop);

   opt_key[opt_count]   = "pce_sound_channel_0_volume";
   opt_val[opt_count++] = volume;
   ok                   = start("tiny.pce", tiny, BANK, "pce");
   opt_count--;
   if (!ok)
      return 0;
   record = (int16_t*)calloc(3 * FRAMES, 1100 * 4);
   for (j = 0; j < FRAMES; j++)
      core.run();
   first  = audio_frames / 2;
   last   = audio_frames;
   ram    = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   ram[0x20] = 0;
   for (j = 0; j < 2 * FRAMES; j++)
      core.run();

   for (i = first; i < last; i++)
   {
      const int v = record[i * 2];
      if (v > peak)
         peak     = v;
      crossings  += v >= 0 && record[i * 2 - 2] < 0;
      ok          = ok && abs(record[i * 2 + 1]) <= 1;
   }
   for (i = audio_frames - 2000; i < audio_frames; i++)
      ok          = ok && abs(record[i * 2]) <= 1
         && abs(record[i * 2 + 1]) <= 1;
   ok = ok && peak > 1000 && abs((int)(crossings
            - (last - first) * (3579545.0 / (254 * 32)) / audio_rate)) <= 2;

   free(record);
   record = NULL;
   stop();
   *tone  = peak;
   return ok;
}

static int check_channel_volume(void)
{
   int full, half;

   return check_tone("100", &full) && check_tone("50", &half)
      && abs(full - 2 * half) <= 3;
}

/* A frame that is skipped has its sound, and leaves the same state. There is a
 * picture again after 30 of them at the latest. */
static int check_frameskip(void)
{
   uint64_t state = 0;
   unsigned pass, i;
   int ok         = 1;

   for (pass = 0; ok && pass < 3; pass++)
   {
      /* Not at all, by the frontend's word, and by how full its buffer is */
      static const char *const modes[]  = { "disabled", "auto", "manual" };
      static const unsigned expected[3] = { 0, 97, 97 };

      buffer_status        = NULL;
      min_latency          = 0;
      opt_key[opt_count]   = "pce_frameskip";
      opt_val[opt_count++] = modes[pass];
      ok                   = start("rom.pce", rom, ROM_SIZE, "pce");
      opt_count--;
      if (!ok)
         return 0;

      ok      = !buffer_status == !pass;
      repeats = 0;
      for (i = 0; i < 160; i++)
      {
         const int low = i >= 20 && i < 120;
         if (buffer_status)
            buffer_status(true, low ? 32 : 33, low && pass == 1);
         core.run();
         ok = ok && video_calls == i + 1;
      }
      ok      = ok && repeats == expected[pass]
         && (min_latency >= 100) == (pass != 0);

      hashing = 1;
      run_frames(0);
      ok      = ok && (!pass || hashes.state == state);
      state   = hashes.state;
      stop();
   }
   return ok;
}

static int check_cheats(void)
{
   uint8_t *ram;
   size_t loop;
   int ok;

   tiny_begin();
   loop          = tiny_pos;
   tiny_op(0xad, 0xe100);  /* lda $e100 */
   tiny_op(0x8d, 0x2005);  /* sta $2005 */
   tiny_loop(loop);
   tiny[0x100]   = 0x11;

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ram = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   core.run();
   ok  = ram[5] == 0x11 && ram[6] == 0 && ram[7] == 0 && ram[8] == 0;

   core.cheat_reset();
   core.cheat_set(0, true, "1f0006:5a+1F0007:a5");
   core.cheat_set(1, true, "000100:77");
   core.cheat_set(2, true, "f82008:33");
   core.cheat_set(3, true, "");
   core.cheat_set(4, true, "1f0009:12+oops");
   core.cheat_set(5, false, "1f000a:12");
   core.run();
   ok  = ok && ram[5] == 0x77 && ram[6] == 0x5a && ram[7] == 0xa5
      && ram[8] == 0x33 && ram[9] == 0 && ram[10] == 0;

   /* Held while it is on, and no longer */
   ram[6] = ram[7] = 0;
   core.cheat_set(1, false, "000100:77");
   core.run();
   ok     = ok && ram[5] == 0x11 && ram[6] == 0x5a;
   core.cheat_reset();
   ram[6] = 0;
   core.run();
   ok     = ok && ram[6] == 0;

   /* A cheat does not outlive the game */
   core.cheat_set(0, true, "1f0006:5a");
   stop();
   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ram = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   core.run();
   ok  = ok && ram[6] == 0;
   stop();
   return ok;
}

static uint32_t crc_step(uint32_t crc)
{
   unsigned i;
   for (i = 0; i < 8; i++)
      crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
   return crc;
}

/* Sets the last four bytes so that the CRC-32 of the data is a given one */
static void force_crc(uint8_t *data, size_t size, uint32_t want)
{
   uint32_t table[256];
   uint32_t crc = 0xffffffffu;
   uint32_t rev = ~want;
   size_t i;
   unsigned j;

   for (i = 0; i < 256; i++)
      table[i] = crc_step((uint32_t)i);
   for (i = 0; i < size - 4; i++)
      crc = (crc >> 8) ^ table[(crc ^ data[i]) & 0xff];
   for (i = 0; i < 4; i++)
   {
      for (j = 0; (table[j] >> 24) != (rev >> 24); j++);
      rev = ((rev ^ table[j]) << 8) | j;
   }
   rev ^= crc;
   for (i = 0; i < 4; i++)
      data[size - 4 + i] = (uint8_t)(rev >> (i * 8));
}

/* The program writes 3c to the first byte of a bank */
static void tiny_writer(unsigned bank, unsigned offset)
{
   tiny_begin();
   tiny_op(0xa9, bank);
   tiny_op(0x53, 0x04);             /* tam #$04 */
   tiny_op(0xa9, 0x3c);
   tiny_op(0x8d, 0x4000 + offset);  /* sta */
   tiny_loop(tiny_pos);
}

/* The Tsushin Booster keeps 32KB, and is known by its CRC */
static int check_battery_ram(void)
{
   const uint8_t *ram;
   int ok;

   tiny_writer(0x88, 0);
   force_crc(tiny, sizeof(tiny), 0x34dc65c4u);
   if (!start("tiny.pce", tiny, sizeof(tiny), "pce"))
      return 0;
   core.run();
   ram = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SAVE_RAM);
   ok  = core.get_memory_size(RETRO_MEMORY_SAVE_RAM) == 32768
      && ram && ram[0] == 0x3c && ram[1] == 0xff;
   stop();
   return ok;
}

/* A cartridge with two chips of 8KB, each with a battery */
static int check_mcgenjin(void)
{
   uint8_t *ram, *buf;
   size_t size;
   int pass;
   int ok = 1;

   tiny_writer(0x40, 7);
   memcpy(tiny + 0x1fd0, "MCGENJIN", 8);
   tiny[0x1fdb] = 0x20;
   tiny[0x1fdc] = 0x20;

   for (pass = 0; pass < 2; pass++)
   {
      /* Lent by the frontend, and not */
      frontend_persistent = pass;
      dirty_heap(0xa5);
      if (!start("tiny.pce", tiny, sizeof(tiny), "pce"))
         return 0;
      core.run();
      ram  = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SAVE_RAM);
      ok   = ok && core.get_memory_size(RETRO_MEMORY_SAVE_RAM) == 16384
         && ram && ram[7] == 0x3c && ram[8192 + 7] == 0;
      if (ok)
      {
         size       = core.serialize_size();
         buf        = (uint8_t*)malloc(size);
         ram[100]   = 0x99;
         ok         = core.serialize(buf, size) ? 1 : 0;
         ram[100]   = 0;
         ok         = ok && core.unserialize(buf, size) && ram[100] == 0x99;
         free(buf);
      }
      stop();
   }
   frontend_persistent = 0;
   return ok;
}

/* Loops that count their rounds at $20, until an interrupt once in a frame. It
 * notes the count, which goes by how many cycles a round takes: there are 455
 * on each of the 262 lines. */
static int check_loops(void)
{
   enum { LOOP = 0x60, HANDLER = 0x100, HANDLER_CYCLES = 60, NOTES = 0x40 };
   static const uint8_t setup[] = {
      0x78, 0xd4,                      /* sei, csh */
      0xa9, 0xff, 0x53, 0x01,          /* lda #$ff, tam #$01 */
      0xa9, 0xf8, 0x53, 0x02,          /* lda #$f8, tam #$02 */
      0xa2, 0xff, 0x9a, 0xe8,          /* ldx #$ff, txs, inx */
      0x64, 0x20, 0x64, 0x21,          /* stz $20, stz $21 */
      0x64, 0x22, 0x64, 0x23,          /* stz $22, stz $23 */
      0x03, 0x0a, 0x13, 0x02, 0x23, 0x02, /* The size of the picture */
      0x03, 0x0b, 0x13, 0x1f, 0x23, 0x03,
      0x03, 0x0c, 0x13, 0x02, 0x23, 0x0f,
      0x03, 0x0d, 0x13, 0xef, 0x23, 0x00,
      0x03, 0x0e, 0x13, 0x03, 0x23, 0x00,
      0x03, 0x05, 0x13, 0x08, 0x23, 0x00, /* The interrupt after it */
      0xa9, 0x05, 0x8d, 0x02, 0x14,    /* lda #5, sta $1402 */
      0xa9, 0x07, 0x58                 /* lda #7, cli */
   };
   static const uint8_t handler[] = {
      0x48, 0xda, 0xad, 0x00, 0x00,    /* pha, phx, lda $0000 */
      0xa6, 0x21, 0xa5, 0x20,          /* ldx $21, lda $20 */
      0x95, NOTES, 0xe6, 0x21,         /* sta NOTES,x, inc $21 */
      0x64, 0x22,                      /* stz $22 */
      0xfa, 0x68, 0x40                 /* plx, pla, rti */
   };
   static const struct
   {
      uint8_t cycles;
      uint8_t code[20];
   } loops[] = {
      /* inc $20, bra */
      { 10, { 0xe6, 0x20, 0x80, 0xfc } },
      /* inc $2020, jmp */
      { 11, { 0xee, 0x20, 0x20, 0x4c, LOOP, 0xe0 } },
      /* inc $20, lda $23, beq */
      { 14, { 0xe6, 0x20, 0xa5, 0x23, 0xf0, 0xfa } },
      /* inc $20, stz $2222, lda #7, sta $24, tst #1, $23, bne, bra */
      { 30, { 0xe6, 0x20, 0x9c, 0x22, 0x22, 0xa9, 0x07, 0x85, 0x24,
         0x83, 0x01, 0x23, 0xd0, 0x02, 0x80, 0xf0 } },
      /* pha, pla, bbs0 $23, inc $20, jsr, bra; rts */
      { 37, { 0x48, 0x68, 0x8f, 0x23, 0x02, 0xe6, 0x20,
         0x20, LOOP + 12, 0xe0, 0x80, 0xf4, 0x60 } },
      /* stz $22, inc $22, inc $20, bra */
      { 20, { 0x64, 0x22, 0xe6, 0x22, 0xe6, 0x20, 0x80, 0xf8 } },
      /* inc $20, ldx #30, dex, bne, bra */
      { 190, { 0xe6, 0x20, 0xa2, 0x1e, 0xca, 0xd0, 0xfd, 0x80, 0xf7 } },
      /* inc $20, ldy #125, iny, bpl, bra */
      { 28, { 0xe6, 0x20, 0xa0, 0x7d, 0xc8, 0x10, 0xfd, 0x80, 0xf7 } }
   };
   unsigned i, j;
   int ok = 1;

   for (i = 0; i < sizeof(loops) / sizeof(loops[0]); i++)
   {
      const uint8_t *ram;
      const int cycles = loops[i].cycles;

      tiny_begin();
      memset(tiny, 0xea, LOOP);
      memcpy(tiny, setup, sizeof(setup));
      memcpy(tiny + LOOP, loops[i].code, sizeof(loops[i].code));
      memcpy(tiny + HANDLER, handler, sizeof(handler));
      tiny[0x1ff8] = 0x00;
      tiny[0x1ff9] = 0xe1;

      if (!start("tiny.pce", tiny, BANK, "pce"))
         return 0;
      for (j = 0; j < 20; j++)
         core.run();
      ram = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);

      ok  = ok && ram[0x21] > 15 && ram[0x22] < 2;
      for (j = 4; j < 15; j++)
      {
         const int count = (uint8_t)(ram[NOTES + j] - ram[NOTES + j - 1]);
         const int all   = (455 * 262 - HANDLER_CYCLES) / cycles;
         const int off   = (int8_t)(uint8_t)(count - all);

         if (off < -2 || off > 2)
         {
            printf("loop %u: %d rounds more\n", i, off);
            ok = 0;
            break;
         }
      }
      stop();
   }
   return ok;
}

/* What a tone sounds like while a program changes its volume or its frequency
 * all the time, and writes something else to the PSG as well */
static uint64_t changing_tone(int volume, unsigned address)
{
   static const uint8_t regs[][2] = {
      { 0, 0 }, { 1, 0xff }, { 2, 0x80 }, { 3, 0 }, { 5, 0xff }, { 8, 0xff }
   };
   uint64_t ret;
   size_t loop;
   unsigned j;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x01);             /* tam #$01 */
   for (j = 0; j < 6; j++)
   {
      tiny_op(0xa9, regs[j][1]);
      tiny_op(0x8d, 0x0800 + regs[j][0]);
   }
   for (j = 0; j < 32; j++)
   {
      tiny_op(0xa9, j < 16 ? 0x1f : 0);
      tiny_op(0x8d, 0x0806);
   }
   tiny_op(0xa9, 0x9f);
   tiny_op(0x8d, 0x0804);
   loop = tiny_pos;
   tiny_op(0xe6, 0x20);             /* inc $20 */
   tiny_op(0xa5, 0x20);
   tiny_op(0x29, 0x40);
   if (volume)
   {
      for (j = 0; j < 3; j++)
         tiny[tiny_pos++] = 0x4a;   /* lsr */
      tiny_op(0x09, 0x90);
   }
   else
      tiny_op(0x09, 0x80);
   tiny_op(0x8d, volume ? 0x0804 : 0x0802);
   tiny_op(0xa9, 0xff);
   tiny_op(0x8d, address);
   tiny_loop(loop);

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   hashes.audio = 0;
   for (j = 0; j < 60; j++)
      core.run();
   ret          = hashes.audio;
   stop();
   return ret;
}

/* A write that changes nothing cannot be heard, even if the PSG has to get as
 * far as that for it: one of the LFO's frequency, without an LFO, or else of
 * the noise of a channel that has none or of the same volume. */
static int check_tone_writes(void)
{
   const uint64_t volume    = changing_tone(1, 0x0808);
   const uint64_t frequency = changing_tone(0, 0x0808);

   return volume && frequency && volume != frequency
      && changing_tone(1, 0x0807) == volume
      && changing_tone(0, 0x0807) == frequency
      && changing_tone(0, 0x0801) == frequency;
}

/* Runs the program of check_bank_switch() once, and returns what it left */
static int next_bank(uint8_t *ram)
{
   ram[0x40] = 0xff;
   ram[0x41] = 1;
   core.run();
   return ram[0x40];
}

/* A program that switches the bank it is in to the next of four, and then goes
 * on in that, which stores its number. It is a cartridge as for Street Fighter
 * II, or that of the McGenjin. */
static int check_bank_switch(int mcgenjin)
{
   const size_t size   = mcgenjin ? 0x100000 : 0x280000;
   const size_t first  = mcgenjin ? 0x2000 : 0x82000;
   const size_t stride = mcgenjin ? 0x40000 : 0x80000;
   uint8_t *card, *ram, *state;
   size_t loop, state_size;
   char cheat[32];
   unsigned i;
   int ok = 1;

   tiny_begin();
   tiny_op(0xa9, mcgenjin ? 0x21 : 0x41);
   tiny_op(0x53, 0x04);             /* tam #$04 */
   tiny_op(0x64, 0x41);
   loop = tiny_pos;
   tiny_op(0xa5, 0x41);
   tiny_op(0xf0, 0xfc);             /* beq */
   tiny_op(0x64, 0x41);
   tiny[tiny_pos++] = 0x20;         /* jsr $4000 */
   tiny[tiny_pos++] = 0x00;
   tiny[tiny_pos++] = 0x40;
   tiny_loop(loop);

   if (!(card = (uint8_t*)calloc(size, 1)))
      return 0;
   memcpy(card, tiny, sizeof(tiny));
   if (mcgenjin)
      memcpy(card + 0x1fd0, "MCGENJIN", 8);

   for (i = 0; i < 4; i++)
   {
      uint8_t *bank = card + first + i * stride;
      const uint8_t next = (uint8_t)((i + 1) & 3);
      const uint8_t code[] = { 0xa9, 0x00, 0x8d, 0x00, 0xff,
         0xa9, 0x00, 0x85, 0x40, 0x60 };

      memcpy(bank, code, sizeof(code));
      bank[1] = next;
      bank[3] = (uint8_t)(mcgenjin ? 0xff : 0xf0 + next);
      bank[6] = (uint8_t)i;
   }

   if (!start("tiny.pce", card, size, "pce"))
   {
      free(card);
      return 0;
   }
   ram        = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   state_size = core.serialize_size();
   state      = (uint8_t*)malloc(state_size);
   core.run();

   for (i = 1; i < 7; i++)
      ok = ok && next_bank(ram) == (int)(i & 3);

   ok = ok && core.serialize(state, state_size)
      && next_bank(ram) == 3 && next_bank(ram) == 0
      && core.unserialize(state, state_size) && next_bank(ram) == 3;

   /* Whichever of them is there, one byte is something else. */
   sprintf(cheat, "%06x:77", (mcgenjin ? 0x21 : 0x41) * 0x2000 + 6);
   core.cheat_set(0, true, cheat);
   ok = ok && next_bank(ram) == 0x77 && next_bank(ram) == 0x77;
   core.cheat_reset();
   ok = ok && next_bank(ram) == 2;

   core.reset();
   core.run();
   ok = ok && next_bank(ram) == 1;

   free(state);
   stop();
   free(card);
   return ok;
}

static const struct retro_memory_descriptor *find_map(size_t start)
{
   unsigned i;
   for (i = 0; i < map_count; i++)
      if (map_descs[i].start == start)
         return &map_descs[i];
   return NULL;
}

/* By the extension alone, whoever reads the file */
static int check_supergrafx(void)
{
   const struct retro_memory_descriptor *ram;
   int ok;

   tiny_begin();
   tiny_loop(tiny_pos);
   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ram = find_map(0x1f0000);
   ok  = ram && ram->len == 0x2000;
   stop();
   if (!start("tiny.sgx", tiny, BANK, "sgx"))
      return 0;
   ram = find_map(0x1f0000);
   ok  = ok && ram && ram->len == 0x8000;
   stop();
   return ok;
}

static int check_cd_map(void)
{
   const struct retro_memory_descriptor *cd, *card, *save;
   int ok;

   map_count = 0;
   if (!start(disc_cue, NULL, 0, "cue"))
      return 0;
   cd   = find_map(0x100000);
   card = find_map(0x0d0000);
   save = find_map(0x1ee000);
   ok   = cd && cd->len == 0x10000 && card && card->len == 0x30000
      && save && save->len == 0x800
      && save->ptr == core.get_memory_data(RETRO_MEMORY_SAVE_RAM);
   stop();
   return ok;
}

/* What the program finds on the first port, with the device set before the
 * game is loaded: all that a mouse moved by, and the buttons */
static int check_port(unsigned device, unsigned moved, unsigned buttons)
{
   const uint8_t *ram;
   size_t loop;
   int ok;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x01);             /* tam #$01 */
   loop = tiny_pos;
   tiny_op(0xa9, 0x01);
   tiny_op(0x8d, 0x1000);
   tiny_op(0xa9, 0x03);
   tiny_op(0x8d, 0x1000);
   tiny_op(0xa9, 0x01);
   tiny_op(0x8d, 0x1000);
   tiny_op(0xad, 0x1000);
   tiny_op(0x29, 0x0f);
   tiny_op(0x05, 0x10);
   tiny_op(0x85, 0x10);
   tiny_op(0xa9, 0x00);
   tiny_op(0x8d, 0x1000);
   tiny_op(0xad, 0x1000);
   tiny_op(0x29, 0x0f);
   tiny_op(0x85, 0x11);
   tiny_loop(loop);

   early_port   = (int)device;
   steady_mouse = 1;
   input_mask   = 0;
   ok           = start("tiny.pce", tiny, BANK, "pce");
   if (ok)
   {
      core.run();
      core.run();
      core.run();
      ram = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
      ok  = ram[0x10] == moved && ram[0x11] == buttons;
      stop();
   }
   early_port   = -1;
   steady_mouse = 0;
   input_mask   = 0xffff;
   return ok;
}

/* Where a timer interrupts a loop that keeps on accessing a port. "seen" gets
 * how many rounds there were at each of its interrupts. */
static int run_interrupted(uint8_t opcode, unsigned port, uint8_t *seen,
      unsigned frames)
{
   static const uint8_t code[] = {
      0xa9, 0xff, 0x53, 0x01,          /* lda #$ff, tam #$01 */
      0xa2, 0xff, 0x9a, 0xd4,          /* ldx #$ff, txs, csh */
      0x64, 0x10,                      /* stz $10 */
      0xa9, 0x03, 0x8d, 0x02, 0x14,    /* lda #3, sta $1402 */
      0xa9, 0x00, 0x8d, 0x00, 0x0c,    /* lda #0, sta $0c00 */
      0xa9, 0x01, 0x8d, 0x01, 0x0c,    /* lda #1, sta $0c01 */
      0xa2, 0x00, 0xa9, 0x00, 0x58     /* ldx #0, lda #0, cli */
   };
   static const uint8_t handler[] = {
      0xe8, 0x80, 0xfa,                /* inx, bra to the access */
      0x48, 0x8a, 0x5a,                /* pha, txa, phy */
      0xa4, 0x10, 0x99, 0x00, 0x22,    /* ldy $10, sta $2200,y */
      0xe6, 0x10, 0x7a,                /* inc $10, ply */
      0x8d, 0x03, 0x14, 0x68, 0x40     /* sta $1403, pla, rti */
   };
   unsigned at, i;

   tiny_begin();
   memcpy(tiny + tiny_pos, code, sizeof(code));
   at           = tiny_pos + sizeof(code);
   tiny[at]     = opcode;
   tiny[at + 1] = (uint8_t)port;
   tiny[at + 2] = (uint8_t)(port >> 8);
   memcpy(tiny + at + 3, handler, sizeof(handler));
   tiny[0x1ffa] = (uint8_t)(at + 6);
   tiny[0x1ffb] = (uint8_t)(0xe0 + ((at + 6) >> 8));

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;

   for (i = 0; i < frames; i++)
   {
      core.run();
      memcpy(seen + i * 256, (const uint8_t*)
            core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM) + 0x200, 256);
   }
   stop();
   return 1;
}

/* All ports of the video chips take a cycle more, and interrupts come at the
 * same time for all. */
static int check_port_time(void)
{
   enum { FRAMES = 20 };
   static const struct
   {
      uint8_t opcode;
      uint16_t port;
   } access[] = {
      { 0x8d, 0x0000 }, { 0x8d, 0x0002 }, { 0x8d, 0x0003 },
      { 0x8d, 0x0402 }, { 0x8d, 0x0404 },       /* sta */
      { 0xad, 0x0000 }, { 0xad, 0x0002 }, { 0xad, 0x0404 } /* lda */
   };
   static uint8_t first[FRAMES * 256], other[FRAMES * 256];
   unsigned i;

   /* This one goes for when the next interrupt is, each time. */
   if (!run_interrupted(0x8d, 0x0400, first, FRAMES))
      return 0;

   /* It has to have been interrupted in different places. */
   if (!memcmp(first + 256, first + 512, 256))
      return 0;

   for (i = 0; i < sizeof(access) / sizeof(access[0]); i++)
      if (     !run_interrupted(access[i].opcode, access[i].port, other,
               FRAMES)
            || memcmp(first, other, sizeof(first)))
         return 0;

   return 1;
}

/* How often a button that is held is pressed with turbo */
static int check_turbo(const char *speed, unsigned frames)
{
   static const uint8_t code[] = {
      0xa9, 0xff, 0x53, 0x01,          /* lda #$ff, tam #$01 */
      0x64, 0x10,                      /* stz $10 */
      0xa9, 0x01, 0x85, 0x11,          /* lda #1, sta $11 */
      0x9c, 0x00, 0x10,                /* loop: stz $1000 */
      0xea, 0xea,                      /* nop, nop */
      0xad, 0x00, 0x10, 0x29, 0x01,    /* lda $1000, and #1 */
      0xc5, 0x11, 0xf0, 0xf2,          /* cmp $11, beq loop */
      0x85, 0x11, 0xaa, 0xd0, 0xed,    /* sta $11, tax, bne loop */
      0xe6, 0x10, 0x80, 0xe9           /* inc $10, bra loop */
   };
   unsigned i;
   int ok;

   tiny_begin();
   memcpy(tiny + tiny_pos, code, sizeof(code));

   input_mask           = 0;
   opt_key[opt_count]   = "pce_Turbo_Delay";
   opt_val[opt_count++] = speed;
   opt_key[opt_count]   = "pce_p0_turbo_I_enable";
   opt_val[opt_count++] = "enabled";
   opt_key[opt_count]   = "pce_multitap";
   opt_val[opt_count++] = "disabled";
   opt_key[opt_count]   = "pce_Turbo_Toggling";
   opt_val[opt_count++] = "disabled";
   ok                   = start("tiny.pce", tiny, BANK, "pce");
   if (ok)
   {
      for (i = 0; i < 10; i++)
         core.run();
      input_held = 1u << RETRO_DEVICE_ID_JOYPAD_A;
      for (i = 0; i < 10 * frames + 2; i++)
         core.run();
      i  = ((const uint8_t*)core.get_memory_data(
               RETRO_MEMORY_SYSTEM_RAM))[0x10];
      ok = i == 10 || i == 11;
      stop();

      /* The core keeps what it is not told anything else about. */
      opt_val[opt_count - 4] = "Fast";
      opt_val[opt_count - 3] = "disabled";
      opt_val[opt_count - 2] = "enabled";
      if (start("tiny.pce", tiny, BANK, "pce"))
         stop();
   }
   opt_count -= 4;
   input_held = 0;
   input_mask = 0xffff;
   return ok;
}

/* How wide a picture of 352 pixels gets */
static unsigned width_of_352(const char *overscan, const char *most)
{
   static const uint8_t code[] = {
      0xa9, 0xff, 0x53, 0x01,                   /* lda #$ff, tam #$01 */
      0xa9, 0x01, 0x8d, 0x00, 0x04,             /* lda #1, sta $0400 */
      0x03, 0x0a, 0x13, 0x03, 0x23, 0x03,       /* HSR */
      0x03, 0x0b, 0x13, 0x2b, 0x23, 0x06,       /* HDR */
      0x03, 0x0c, 0x13, 0x02, 0x23, 0x0f,       /* VSR */
      0x03, 0x0d, 0x13, 0xef, 0x23, 0x00,       /* VDR */
      0x03, 0x0e, 0x13, 0x03, 0x23, 0x00,       /* VCR */
      0x03, 0x05, 0x13, 0x80, 0x23, 0x00,       /* CR */
      0x80, 0xfe                                /* bra to itself */
   };
   int ok;

   tiny_begin();
   memcpy(tiny + tiny_pos, code, sizeof(code));

   opt_key[opt_count]   = "pce_h_overscan";
   opt_val[opt_count++] = overscan;
   opt_key[opt_count]   = "pce_max_width_352";
   opt_val[opt_count++] = most;
   ok                   = start("tiny.pce", tiny, BANK, "pce");
   opt_count           -= 2;
   if (!ok)
      return 0;
   run_frames(4);
   width_max = 0;
   run_frames(2);
   stop();
   return width_max;
}

/* A slow mouse gets as far as it should, if less than a step at a time, and
 * also when a state is loaded in between */
static int check_slow_mouse(void)
{
   static const uint8_t code[] = {
      0xa9, 0xff, 0x53, 0x01,          /* lda #$ff, tam #$01 */
      0xa9, 0xf8, 0x53, 0x02,          /* lda #$f8, tam #$02 */
      0x64, 0x10, 0x64, 0x11,          /* stz $10, stz $11 */
      0xa2, 0x00,                      /* ldx #0 */
      0xa9, 0x03, 0x8d, 0x00, 0x10,    /* axis: lda #3, sta $1000 */
      0xa9, 0x01, 0x8d, 0x00, 0x10,    /* lda #1, sta $1000 */
      0xad, 0x00, 0x10,                /* lda $1000 */
      0x0a, 0x0a, 0x0a, 0x0a,          /* asl, 4 times */
      0x85, 0x12,                      /* sta $12 */
      0xa9, 0x03, 0x8d, 0x00, 0x10,    /* lda #3, sta $1000 */
      0xa9, 0x01, 0x8d, 0x00, 0x10,    /* lda #1, sta $1000 */
      0xad, 0x00, 0x10,                /* lda $1000 */
      0x29, 0x0f, 0x05, 0x12,          /* and #$0f, ora $12 */
      0x18, 0x75, 0x10, 0x95, 0x10,    /* clc, adc $10,x, sta $10,x */
      0xe8, 0xe0, 0x02, 0xd0, 0xd2,    /* inx, cpx #2, bne axis */
      0xa2, 0x00, 0xa0, 0x08,          /* ldx #0, ldy #8 */
      0xca, 0xd0, 0xfd,                /* wait: dex, bne wait */
      0x88, 0xd0, 0xfa,                /* dey, bne wait */
      0x80, 0xc4                       /* bra to the ldx before axis */
   };
   const uint8_t *ram;
   unsigned i;
   int ok;

   tiny_begin();
   memcpy(tiny + tiny_pos, code, sizeof(code));

   early_port           = RETRO_DEVICE_MOUSE;
   steady_mouse         = 1;
   input_mask           = 0;
   opt_key[opt_count]   = "pce_mouse_sensitivity";
   opt_val[opt_count++] = "0.125";
   ok                   = start("tiny.pce", tiny, BANK, "pce");
   if (ok)
   {
      const size_t size = core.serialize_size();
      uint8_t *state    = (uint8_t*)malloc(size);

      for (i = 0; i < 80; i++)
      {
         core.run();
         ok  = ok && state && core.serialize(state, size)
            && core.unserialize(state, size);
      }
      free(state);

      /* 5 to the right and 7 up in each frame, an 8th of that here. The port
       * has it the other way round. The last may not have been read yet. */
      ram = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
      i   = 256 - ram[0x10];
      ok  = ok && i >= 48 && i <= 50 && ram[0x11] >= 68 && ram[0x11] <= 70;
      stop();
   }
   opt_count--;
   early_port           = -1;
   steady_mouse         = 0;
   input_mask           = 0xffff;
   return ok;
}

/* A state never outgrows what serialize_size() said, whatever is in use */
static int check_state_size(void)
{
   uint8_t *ram, *before, *after;
   size_t loop, size, len;
   int ok;

   tiny_begin();
   tiny_op(0xa9, 0x40);
   tiny_op(0x53, 0x04);             /* tam #$04 */
   loop = tiny_pos;
   tiny_op(0xa5, 0x20);
   tiny_op(0xf0, 9);                /* beq */
   tiny_op(0xa9, 0x5a);
   tiny_op(0x8d, 0x4000);
   tiny_op(0xa9, 0x00);
   tiny_op(0x85, 0x20);
   tiny_op(0xad, 0x4000);
   tiny_op(0x85, 0x21);
   tiny_loop(loop);
   write_file(disc_bios, tiny, BANK);

   if (!start(disc_cue, NULL, 0, "cue"))
      return 0;
   size   = core.serialize_size();
   before = (uint8_t*)malloc(size);
   after  = (uint8_t*)malloc(size);
   ram    = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   core.run();
   memset(before, 0xff, size);
   ok     = core.serialize(before, size) && ram[0x21] == 0;
   for (len = before[20] | (before[21] << 8) | ((size_t)before[22] << 16);
         len < size; len++)
      ok  = ok && !before[len];

   /* The Arcade Card gets used */
   ram[0x20] = 1;
   core.run();
   core.set_controller_port_device(0, RETRO_DEVICE_MOUSE);
   ok     = ok && ram[0x21] == 0x5a && core.serialize_size() == size
      && core.serialize(after, size);
   core.set_controller_port_device(0, RETRO_DEVICE_JOYPAD);

   ok     = ok && core.unserialize(before, size);
   core.run();
   ok     = ok && ram[0x21] == 0;
   core.set_controller_port_device(0, RETRO_DEVICE_MOUSE);
   ok     = ok && core.unserialize(after, size);
   core.run();
   ok     = ok && ram[0x21] == 0x5a;
   free(before);
   free(after);
   stop();
   return ok;
}

static int is_image(unsigned index, const char *path, const char *label)
{
   char s[700];
   return drive.get_image_path(index, s, sizeof(s)) && !strcmp(s, path)
      && drive.get_image_label(index, s, sizeof(s)) && !strcmp(s, label);
}

static int swap_disc(unsigned index)
{
   int ok = drive.set_eject_state(true) && drive.get_eject_state();
   core.run();
   core.run();
   ok     = ok && drive.set_image_index(index)
      && drive.get_image_index() == index;
   return ok && drive.set_eject_state(false) && !drive.get_eject_state();
}

/* ADPCM that plays for as long as this lasts, and gets written on the way */
static int check_adpcm_run_ahead(void)
{
   static const uint8_t regs[][2] = {
      { 0x0d, 0x80 }, { 0x0d, 0x00 }, { 0x0e, 0x0c },
      { 0x08, 0x00 }, { 0x09, 0x00 }, { 0x0d, 0x03 },   /* To write at */
      { 0x0d, 0x00 }, { 0x08, 0xff }, { 0x09, 0xff }, { 0x0d, 0x10 },
      { 0x0d, 0x00 }, { 0x08, 0x00 }, { 0x09, 0x00 }, { 0x0d, 0x0c },
      { 0x0d, 0x20 }                                    /* Play */
   };
   size_t loop;
   unsigned i;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x01);             /* tam #$01 */
   for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
   {
      tiny_op(0xa9, regs[i][1]);
      tiny_op(0x8d, 0x1800 + regs[i][0]);
   }
   loop = tiny_pos;
   tiny_op(0x18, 0xea);             /* clc, nop */
   tiny_op(0xa5, 0x30);
   tiny_op(0x69, 0x35);
   tiny_op(0x85, 0x30);
   tiny_op(0x8d, 0x180a);
   tiny_loop(loop);
   write_file(disc_bios, tiny, BANK);

   return check_run_ahead(disc_cue, "cue");
}

static const uint8_t *card_ram(const uint8_t *state, size_t size)
{
   size_t i;
   for (i = 0; i + 0x200000 + 10 <= size; i++)
      if (!memcmp(state + i, "\005ACRAM", 6))
         return state + i + 10;
   return NULL;
}

/* A frontend that runs ahead keeps some states and goes back and forth between
 * them. Whatever is skipped, the RAM of the card is that of the state. */
static int check_card_ram(void)
{
   enum { SLOTS = 4, STEPS = 400 };
   uint8_t *slot[SLOTS], *live, *ram;
   size_t loop, size;
   unsigned i, port;
   int full[SLOTS];
   int ok = 1;

   /* Writes $21 to block $20 of the card, if it is not zero */
   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x01);             /* tam #$01 */
   loop = tiny_pos;
   tiny_op(0xa5, 0x20);
   tiny_op(0xf0, 0xfc);             /* beq */
   tiny_op(0x8d, 0x1a04);
   tiny_op(0xa5, 0x21);
   tiny_op(0x8d, 0x1a02);
   tiny_op(0x8d, 0x1a00);
   tiny_op(0xa9, 0x00);
   tiny_op(0x85, 0x20);
   tiny_loop(loop);
   write_file(disc_bios, tiny, BANK);

   if (!start(disc_cue, NULL, 0, "cue"))
      return 0;
   ram  = (uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   size = core.serialize_size();
   live = (uint8_t*)malloc(size);
   /* Every other device, so that a state is as large as it gets */
   for (port = 0; port < 5; port++)
      core.set_controller_port_device(port, port & 1
            ? RETRO_DEVICE_KEYBOARD : RETRO_DEVICE_MOUSE);
   core.run();
   rng_state = 1;
   for (i = 0; i < SLOTS; i++)
   {
      slot[i] = (uint8_t*)malloc(size);
      full[i] = 0;
   }

   for (i = 0; i < STEPS && ok; i++)
   {
      const unsigned s   = rnd() % SLOTS;
      const unsigned act = rnd() % 8;
      const int same     = rnd() % 4 != 0;

      if (act < 3)
      {
         ram[0x21] = (uint8_t)rnd();
         ram[0x20] = (uint8_t)(0x20 | (rnd() % 32));
         core.run();
         continue;
      }

      av_flags      = same ? 7 : 3;
      state_context = same ? RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
         : RETRO_SAVESTATE_CONTEXT_NORMAL;
      if (act < 5)
      {
         ok      = core.serialize(slot[s], size);
         full[s] = 1;
      }
      else if (act < 7 && full[s])
      {
         const uint8_t *a, *b;
         ok            = core.unserialize(slot[s], size);
         av_flags      = -1;
         state_context = RETRO_SAVESTATE_CONTEXT_NORMAL;
         ok            = ok && core.serialize(live, size);
         a             = card_ram(slot[s], size);
         b             = card_ram(live, size);
         ok            = ok && !a == !b && (!a || !memcmp(a, b, 0x200000));
      }
      else if (act == 7 && !(rnd() % 8))
         core.reset();
      av_flags      = -1;
      state_context = RETRO_SAVESTATE_CONTEXT_NORMAL;
   }

   for (i = 0; i < SLOTS; i++)
      free(slot[i]);
   free(live);
   stop();
   return ok;
}

static int check_disc_swap(void)
{
   hashes_t a, b;
   unsigned i;
   int ok = 1;

   for (i = 0; i < 2; i++)
   {
      if (!start(disc_set, NULL, 0, "m3u"))
         return 0;
      run_frames(60);
      ok = ok && drive.get_num_images() == 3 && !drive.get_eject_state()
         && drive.get_image_index() == 0 && !drive.set_image_index(1);
      ok = ok && swap_disc(i);
      run_frames(300);
      *(i ? &b : &a) = hashes;
      stop();
   }
   /* The program sees what is on the other disc */
   return ok && a.video && a.audio != b.audio && a.state != b.state;
}

static int check_disc_list(void)
{
   struct retro_game_info info;
   char gone[700];
   int ok;

   memset(&info, 0, sizeof(info));
   sprintf(gone, "%s%sgone.cue", sys_dir, DIR_SEP);
   if (!start(disc_set, NULL, 0, "m3u"))
      return 0;
   run_frames(5);
   ok        = is_image(0, disc_cue, "disc")
      && is_image(1, disc_two_cue, "Second one") && is_image(2, gone, "gone")
      && !drive.get_image_path(3, gone, sizeof(gone));

   /* A disc that cannot be opened leaves the one that is in */
   ok        = ok && drive.set_eject_state(true)
      && !drive.set_image_index(2) && drive.get_image_index() == 0
      && drive.set_image_index(1);

   /* Take out the ones around it */
   ok        = ok && drive.replace_image_index(2, NULL)
      && drive.replace_image_index(0, NULL) && drive.get_num_images() == 1
      && drive.get_image_index() == 0 && is_image(0, disc_two_cue, "Second one");

   /* Add one */
   info.path = disc_chd;
   ok        = ok && drive.add_image_index() && drive.get_num_images() == 2
      && !drive.set_image_index(1) && drive.replace_image_index(1, &info)
      && drive.set_eject_state(false)
      && !drive.replace_image_index(1, NULL);
   run_frames(20);
   ok        = ok && swap_disc(1) && is_image(1, disc_chd, "disc");
   run_frames(20);

   /* The one that is in goes, and another takes its place */
   info.path = disc_two_cue;
   ok        = ok && drive.set_eject_state(true)
      && drive.replace_image_index(1, &info) && drive.get_image_index() == 1
      && drive.replace_image_index(1, NULL) && drive.get_image_index() == 1
      && drive.get_num_images() == 1 && drive.set_eject_state(false);
   run_frames(60);
   ok        = ok && swap_disc(0);
   run_frames(20);
   stop();

   /* Nothing is left of it */
   if (!start(disc_cue, NULL, 0, "cue"))
      return 0;
   ok        = ok && drive.get_num_images() == 1
      && drive.get_image_index() == 0 && !drive.get_eject_state();
   drive.set_eject_state(true);
   stop();

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ok        = ok && !drive.get_num_images() && !drive.get_eject_state()
      && !drive.set_eject_state(true) && !drive.add_image_index();
   stop();

   /* A frontend with the first version of the interface */
   drive_version = 0;
   ok            = ok && start(disc_set, NULL, 0, "m3u");
   drive_version = 1;
   if (!ok)
      return 0;
   ok = !drive.get_image_path && drive.get_num_images() == 3 && swap_disc(1);
   stop();
   return ok;
}

static int check_first_disc(void)
{
   hashes_t one, two, set;
   int ok      = session(&one, disc_cue, "cue", 200)
      && session(&two, disc_two_cue, "cue", 200) && !same(&one, &two);

   first_index = 1;
   first_image = disc_two_cue;
   ok          = ok && session(&set, disc_set, "m3u", 200)
      && same(&set, &two);
   /* Only if it is still in that place, and there */
   first_image = disc_cue;
   ok          = ok && session(&set, disc_set, "m3u", 200)
      && same(&set, &one);
   first_index = 7;
   ok          = ok && session(&set, disc_set, "m3u", 200)
      && same(&set, &one);
   first_image = NULL;
   ok          = ok && session(&set, disc_set, "m3u", 200)
      && same(&set, &one);
   return ok;
}

/* The picture with overscan cropped to what the game shows, for a display that
 * starts at a tile. Every line of the background has one color, and the next
 * line has another. */
static int check_display_start(unsigned tile)
{
   unsigned loop;
   int ok;

   memset(rom, 0xff, ROM_SIZE);
   pc = 0;
   op1(0x78);
   op1(0xd4);
   op2(0xa9, 0xff); op2(0x53, 0x01);
   op2(0xa9, 0xf8); op2(0x53, 0x02);
   op2(0xa2, 0xff); op1(0x9a);

   /* All of the map is tile 64, which comes right after it. */
   vdc_reg(0x05, 0x0000);
   vdc_reg(0x00, 0x0000);
   op2(0x03, 0x02);
   op2(0xa0, 0x04);
   op2(0xa2, 0x00);
   loop = pc;
   op2(0x13, 0x40);
   op2(0x23, 0x00);
   op1(0xca);
   branch_back(0xd0, loop);
   op1(0x88);
   branch_back(0xd0, loop);
   for (loop = 0; loop < 16; loop++)
   {
      op2(0x13, (loop < 8 && (loop & 1)) ? 0xff : 0x00);
      op2(0x23, 0x00);
   }

   /* Color 1 is white. */
   op2(0xa9, 0x01); op3(0x8d, 0x0402);
   op3(0x9c, 0x0403);
   op2(0xa9, 0xff); op3(0x8d, 0x0404);
   op2(0xa9, 0x01); op3(0x8d, 0x0405);

   vdc_reg(0x07, 0x0000);
   vdc_reg(0x08, 0x0000);
   vdc_reg(0x09, 0x0000);
   vdc_reg(0x0a, (tile << 8) | 0x02);
   vdc_reg(0x0b, 0x031f);
   vdc_reg(0x0c, 0x0f02);
   vdc_reg(0x0d, 0x00ef);
   vdc_reg(0x0e, 0x0003);
   vdc_reg(0x05, 0x0080);
   loop = pc;
   branch_back(0x80, loop);
   vectors(0xe000 + loop, 0xe000 + loop, 0xe000 + loop, 0xe000);

   opt_key[opt_count]   = "pce_h_overscan";
   opt_val[opt_count++] = "auto";
   ok          = start("rom.pce", rom, ROM_SIZE, "pce");
   opt_count--;
   if (!ok)
      return 0;
   run_frames(4);
   width_max   = 0;
   mixed_lines = 0;
   count_mixed = 1;
   run_frames(2);
   count_mixed = 0;
   stop();
   return width_max == 256 && !mixed_lines;
}

/* Both of the values for the fastest dot clock give the same picture. */
/* The background starts over with each write of its vertical scroll, even if
 * that stays the same. Only the first line of a tile is white here, and that is
 * every 8 lines but for where the interrupts on two lines write it. */
static int check_scroll_writes(void)
{
   enum { FIRST = 64 + 100, SECOND = 64 + 149 };
   unsigned loop, handler, i;
   unsigned gaps   = 0;
   unsigned whites = 0;
   unsigned last   = 0;

   memset(rom, 0xff, ROM_SIZE);
   pc = 0;
   op1(0x78);
   op1(0xd4);
   op2(0xa9, 0xff); op2(0x53, 0x01);
   op2(0xa9, 0xf8); op2(0x53, 0x02);
   op2(0xa2, 0xff); op1(0x9a);

   /* All of the map is tile 64, which comes right after it. */
   vdc_reg(0x05, 0x0000);
   vdc_reg(0x00, 0x0000);
   op2(0x03, 0x02);
   op2(0xa0, 0x04);
   op2(0xa2, 0x00);
   loop = pc;
   op2(0x13, 0x40);
   op2(0x23, 0x00);
   op1(0xca);
   branch_back(0xd0, loop);
   op1(0x88);
   branch_back(0xd0, loop);
   for (loop = 0; loop < 16; loop++)
   {
      op2(0x13, loop ? 0x00 : 0xff);
      op2(0x23, 0x00);
   }

   /* Color 0 is black, and 1 is white. */
   op3(0x9c, 0x0402);
   op3(0x9c, 0x0403);
   op3(0x9c, 0x0404);
   op3(0x9c, 0x0405);
   op2(0xa9, 0xff); op3(0x8d, 0x0404);
   op2(0xa9, 0x01); op3(0x8d, 0x0405);

   op2(0xa9, FIRST); op2(0x85, 0x20);
   op2(0xa9, 0x05); op3(0x8d, 0x1402);
   vdc_reg(0x06, FIRST);
   vdc_reg(0x07, 0x0000);
   vdc_reg(0x08, 0x0000);
   vdc_reg(0x09, 0x0000);
   vdc_reg(0x0a, 0x0202);
   vdc_reg(0x0b, 0x031f);
   vdc_reg(0x0c, 0x0f02);
   vdc_reg(0x0d, 0x00ef);
   vdc_reg(0x0e, 0x0003);
   vdc_reg(0x05, 0x0084);
   op1(0x58);
   loop    = pc;
   branch_back(0x80, loop);

   handler = pc;
   op1(0x48);                       /* pha, lda $0000 */
   op3(0xad, 0x0000);
   op2(0xa2, 0xe5);                 /* 3 lines: ldx, dex, bne */
   op1(0xca);
   op2(0xd0, 0xfd);
   vdc_reg(0x08, 0x0000);
   op2(0xa5, 0x20);                 /* To the other line */
   op2(0x49, FIRST ^ SECOND);
   op2(0x85, 0x20);
   op2(0x03, 0x06);
   op3(0x8d, 0x0002);
   op2(0x23, 0x00);
   op1(0x68);
   op1(0x40);
   vectors(0xe000 + handler, 0xe000 + handler, 0xe000 + handler, 0xe000);

   if (!start("rom.pce", rom, ROM_SIZE, "pce"))
      return 0;
   run_frames(4);
   look_down = 1;
   run_frames(1);
   look_down = 0;
   stop();

   for (i = 20; i < 220; i++)
   {
      if (!column[i])
         continue;
      if (whites++ && i - last != 8)
      {
         /* 8 lines after the writes, which are 49 lines apart */
         if (i != (gaps ? 162u : 113u))
            return 0;
         gaps++;
      }
      last = i;
   }
   return whites > 20 && gaps == 2;
}

static int check_dot_clock(void)
{
   unsigned value;
   unsigned widths[2];

   for (value = 2; value < 4; value++)
   {
      tiny_begin();
      tiny_op(0xa9, 0xff);
      tiny_op(0x53, 0x08);             /* tam #$08 */
      tiny_op(0xa9, value);
      tiny_op(0x8d, 0x6400);
      tiny_loop(tiny_pos);

      opt_key[opt_count]   = "pce_h_overscan";
      opt_val[opt_count++] = "auto";
      if (!start("tiny.pce", tiny, BANK, "pce"))
         return 0;
      core.run();
      core.run();
      width_max         = 0;
      core.run();
      widths[value - 2] = width_max;
      stop();
      opt_count--;
   }

   return widths[0] == 512 && widths[1] == 512;
}

/* The timer's interrupt comes right after a branch to before $0000, which is
 * where the first bank of the ROM is mapped as well. */
static int check_branch_below_0(void)
{
   const uint8_t *ram;
   size_t handler;
   int ok;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x08);             /* tam #$08 */
   tiny_op(0xa9, 0x01);
   tiny_op(0x8d, 0x6c01);           /* The timer is on */
   tiny_op(0x88, 0xd0);             /* dey, bne to it */
   tiny[tiny_pos++] = 0xfd;
   tiny_op(0x4c, (unsigned)tiny_pos + 3);
   tiny[tiny_pos++] = 0x00;         /* jmp to the next, from $0000 on */
   tiny[tiny_pos++] = 0x58;         /* cli */
   tiny_op(0x80, 0x80);             /* bra */

   handler          = tiny_pos;
   tiny_op(0xa9, 0x3c);
   tiny_op(0x8d, 0x2005);
   tiny_loop(tiny_pos);
   tiny[0x1ffa]     = (uint8_t)handler;
   tiny[0x1ffb]     = 0xe0;

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ram = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   core.run();
   core.run();
   ok  = ram[5] == 0x3c;
   stop();
   return ok;
}

/* The timer is on time while the program keeps reading the VDC. */
static int check_timer(void)
{
   const uint8_t *ram;
   size_t round, loop;
   unsigned loops;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x08);             /* tam #$08 */
   tiny[tiny_pos++] = 0xd4;         /* csh */
   tiny_op(0xa9, 0x00);
   tiny_op(0x8d, 0x6c00);
   tiny_op(0x8d, 0x2006);
   tiny_op(0x8d, 0x2007);
   tiny_op(0x03, 0x0b);             /* st0, st1: lines without any change */
   tiny_op(0x13, 0x7f);
   tiny_op(0xa0, 0x80);

   round            = tiny_pos;
   tiny_op(0xa2, 0x00);
   tiny_op(0xa9, 0x00);
   tiny_op(0x8d, 0x6c01);
   tiny_op(0x8d, 0x7403);
   tiny_op(0xa9, 0x01);
   tiny_op(0x8d, 0x6c01);

   loop             = tiny_pos;     /* It takes 19 cycles, or 20 as an I/O page is slower. */
   tiny[tiny_pos++] = 0xe8;         /* inx */
   tiny_op(0xad, 0x6000);
   tiny_op(0xad, 0x7403);
   tiny_op(0x29, 0x04);
   tiny_op(0xf0, 0x100 + loop - tiny_pos - 2);

   tiny[tiny_pos++] = 0x18;         /* clc */
   tiny[tiny_pos++] = 0x8a;         /* txa */
   tiny_op(0x6d, 0x2006);
   tiny_op(0x8d, 0x2006);
   tiny_op(0xad, 0x2007);
   tiny_op(0x69, 0x00);
   tiny_op(0x8d, 0x2007);
   tiny[tiny_pos++] = 0x88;         /* dey */
   tiny_op(0xd0, 0x100 + round - tiny_pos - 2);
   tiny_loop(tiny_pos);

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ram   = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   for (loops = 0; loops < 20; loops++)
      core.run();
   loops = ram[6] | (ram[7] << 8);
   stop();

   /* 128 times 1024 cycles, and up to one loop more */
   return loops > 128 * (1024 / 20) && loops <= 128 * (1024 / 19 + 2);
}

/* So is the interrupt at the end of a transfer from VRAM to VRAM. */
static int check_transfer(void)
{
   static const uint8_t setup[][3] = {
      { 0x0b, 0x7f, 0x00 },         /* Lines without any change */
      { 0x0f, 0x02, 0x00 },         /* To interrupt at the end */
      { 0x10, 0x00, 0x10 }, { 0x11, 0x00, 0x20 }
   };
   const uint8_t *ram;
   size_t round, loop;
   unsigned i, loops;

   tiny_begin();
   tiny_op(0xa9, 0xff);
   tiny_op(0x53, 0x08);             /* tam #$08 */
   tiny[tiny_pos++] = 0xd4;         /* csh */
   tiny_op(0xa9, 0x00);
   tiny_op(0x8d, 0x2006);
   tiny_op(0x8d, 0x2007);
   for (i = 0; i < sizeof(setup) / sizeof(setup[0]); i++)
   {
      tiny_op(0x03, setup[i][0]);
      tiny_op(0x13, setup[i][1]);
      tiny_op(0x23, setup[i][2]);
   }
   tiny_op(0xa0, 0x80);

   round            = tiny_pos;
   tiny_op(0xa2, 0x00);
   tiny_op(0xad, 0x6000);
   tiny_op(0x03, 0x12);             /* 32 words take 171 cycles. */
   tiny_op(0x13, 0x1f);
   tiny_op(0x23, 0x00);

   loop             = tiny_pos;     /* 14 cycles */
   tiny[tiny_pos++] = 0xe8;         /* inx */
   tiny_op(0xad, 0x7403);
   tiny_op(0x29, 0x02);
   tiny_op(0xf0, 0x100 + loop - tiny_pos - 2);

   tiny[tiny_pos++] = 0x18;         /* clc */
   tiny[tiny_pos++] = 0x8a;         /* txa */
   tiny_op(0x6d, 0x2006);
   tiny_op(0x8d, 0x2006);
   tiny_op(0xad, 0x2007);
   tiny_op(0x69, 0x00);
   tiny_op(0x8d, 0x2007);
   tiny[tiny_pos++] = 0x88;         /* dey */
   tiny_op(0xd0, 0x100 + round - tiny_pos - 2);
   tiny_loop(tiny_pos);

   if (!start("tiny.pce", tiny, BANK, "pce"))
      return 0;
   ram   = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
   for (loops = 0; loops < 20; loops++)
      core.run();
   loops = ram[6] | (ram[7] << 8);
   stop();

   return loops >= 128 * 11 && loops <= 128 * 15;
}

static void put_32(uint8_t *out, uint32_t v)
{
   out[0] = (uint8_t)v;
   out[1] = (uint8_t)(v >> 8);
   out[2] = (uint8_t)(v >> 16);
   out[3] = (uint8_t)(v >> 24);
}

/* A state starts with a header of 32 bytes. Then come sections, of a name with
 * 32 bytes, the size, and fields, of the length of a name, the name, the size
 * and what it holds. */
static int check_damaged_state(const char *path, const char *ext)
{
   unsigned i;
   int ok = 0;
   uint8_t *good, *bad;
   size_t size;

   if (!start(path, NULL, 0, ext))
      return 0;

   size = core.serialize_size();
   good = (uint8_t*)malloc(size);
   bad  = (uint8_t*)malloc(size);

   for (i = 0; i < 30; i++)
      core.run();

   if (good && bad && core.serialize(good, size))
   {
      const size_t section = 32 + 32;
      const size_t field   = section + 4 + 1 + good[section + 4];
      const uint32_t len   = good[section] | (good[section + 1] << 8)
         | ((uint32_t)good[section + 2] << 16);

      ok = 1;
      for (i = 0; i < 5; i++)
      {
         memcpy(bad, good, size);
         switch (i)
         {
            case 0: put_32(bad + section, len - 1);                break;
            case 1: put_32(bad + section, len + 1);                break;
            case 2: put_32(bad + section, 0xFFFFFFF0U);            break;
            case 3: put_32(bad + field, (uint32_t)-(int)(good[section + 4] + 5)); break;
            case 4: bad[0] = 0;                                    break;
         }
         ok = ok && !core.unserialize(bad, size);
         core.run();
      }
      ok = ok && !core.unserialize(good, 16) && core.unserialize(good, size);
      core.run();
   }

   free(good);
   free(bad);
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

/* A character that is one stroke from left to right. Returns how wide it is, or
 * 0 if it is something else. */
static unsigned one_stroke(const uint8_t *lines)
{
   unsigned i;
   unsigned width = 0;
   unsigned high  = 0;
   for (i = 0; i < 16; i++)
   {
      unsigned n;
      const unsigned line = (lines[i * 2] << 8) | lines[i * 2 + 1];
      for (n = 0; line << n & 0xffff; n++) ;
      if (n > width)
         width = n;
      high += (n > 0);
   }
   return (high < 3) ? width : 0;
}

/* What the program in write_boot_disc() leaves behind */
/* What the dots were that the graphics driver was asked for */
static int drawn_right(const uint8_t *seen)
{
   static const uint8_t dots[] = { 5, 0, 7, 0, 12, 0, 3, 6, 0, 6, 2 };
   unsigned i;
   unsigned at = 0;

   for (i = 0; i < BOOT_DRAWN; i++)
      if (boot_drawing[i][7] == 0x06 && seen[i] != dots[at++])
         return 0;
   return at == sizeof(dots);
}

static int boot_results(const uint8_t *bin)
{
   unsigned i;
   const uint8_t *ram  = (const uint8_t*)core.get_memory_data(
         RETRO_MEMORY_SYSTEM_RAM);
   const uint8_t *save = (const uint8_t*)core.get_memory_data(
         RETRO_MEMORY_SAVE_RAM);
   const struct retro_memory_descriptor *map = find_map(0x100000);
   const uint8_t *data = bin + BOOT_LBA * 2352;
   const uint8_t *cd   = map ? (const uint8_t*)map->ptr : NULL;
   unsigned sum        = 0;

   if (!cd || ram[0x4f] != 0x5a)
      return 0;
   for (i = 0x14; i < 0x25; i++)
      sum += save[i];
   sum += save[0x12] | (save[0x13] << 8);

   return !memcmp(ram + 0xb00, data + 7 * 2048, 64)
      && !memcmp(ram + 0xb40, data + 6 * 2048 + 0x3e0 * 2, 64)
      && ram[0xb80] && !memcmp(ram + 0xb80, data + 11 * 2048, 64)
      && ram[0x40] == 3                          /* The version */
      && ram[0x54] == 0x80
      && drawn_right(ram + 0xa80)
      && !ram[0x41] && !memcmp(ram + 0x1000, data + 3 * 2048, 4096)
      && !ram[0x42] && !memcmp(cd + 0x4000, data + 5 * 2048, 5 * 2048)
      && !ram[0x43] && !ram[0x44]
      && !memcmp(cd + 0x8000, data + 10 * 2048, 2048)
      && ram[0x56] == 1 && !ram[0x57] && !ram[0x58]
      && !memcmp(cd + 0xa000, data + 10 * 2048, 2048)
      && ram[0x45] == 0x99                       /* 99 as BCD */
      && ram[0x46] == 0x06 && ram[0x47] == 0x26  /* 0x1234 * 0x5678 */
      && ram[0x48] == 0x00 && ram[0x49] == 0x60
      && !ram[0x4a] && !ram[0x4b] && !memcmp(ram + 0x900, "SAVED", 5)
      && !memcmp(save, "HUBM", 4) && save[0x10] == 21 && !(sum & 0xffff)
      && ram[0x4c]                               /* No such record */
      && ram[0x4d] == 0x01 && ram[0x4e] == 0x03  /* The tracks */
      && !ram[0x51] && one_stroke(ram + 0xa00) > 12
      && !ram[0x52] && one_stroke(ram + 0xa20) > 8
      && one_stroke(ram + 0xa20) <= 12
      && ram[0x53] == 1;                         /* No such character */
}

/* The built-in system card has a disc start, and its functions do what they
 * are for. A state may come at any time in between. */
static int check_built_in_card(void)
{
   hashes_t first;
   enum { FRAMES = 420, HEARD = 60 };
   unsigned i, pass;
   int ok             = 1;
   unsigned crossings = 0;
   size_t from        = 0;
   uint8_t *bin       = write_boot_disc();

   for (pass = 0; pass < 2; pass++)
   {
      size_t size;
      uint8_t *buf;

      ok   = ok && start(disc_two_cue, NULL, 0, "cue");
      if (!ok)
         break;
      size = core.serialize_size();
      buf  = (uint8_t*)malloc(size);
      record = (int16_t*)calloc(FRAMES, 1100 * 4);
      for (i = 0; i < FRAMES; i++)
      {
         if (i == FRAMES - HEARD)
            from = audio_frames;
         core.run();
         if (pass)
            ok = ok && core.serialize(buf, size) && core.unserialize(buf, size);
      }
      free(buf);
      ok   = ok && boot_results(bin);
      if (!pass)
      {
         /* The sound driver plays an A on the left. */
         size_t at;
         for (at = from + 1; at < audio_frames; at++)
         {
            crossings += record[at * 2] >= 0 && record[at * 2 - 2] < 0;
            ok         = ok && abs(record[at * 2 + 1]) <= 1;
         }
         ok    = ok && abs((int)crossings - 880) < 12;
         first = hashes;
      }
      else
         ok    = ok && first.video == hashes.video
            && first.audio == hashes.audio;
      free(record);
      record   = NULL;
      stop();
   }

   free(bin);
   return ok;
}

/* How loud each side is in a frame */
static int heard(void)
{
   size_t i;
   const size_t from = audio_frames;
   int left = 0, right = 0;

   core.run();
   for (i = from; i < audio_frames; i++)
   {
      if (abs(record[i * 2]) > left)
         left  = abs(record[i * 2]);
      if (abs(record[i * 2 + 1]) > right)
         right = abs(record[i * 2 + 1]);
   }
   return (left > 100) | ((right > 100) << 1);
}

/* A disc without data: the built-in system card plays it. The first track has
 * something on the left, the second on the right, and the third on both. */
static int check_cd_player(void)
{
   enum { TRACK = 150, FRAMES = 1200 };
   static const char cue[] =
      "FILE \"two.bin\" BINARY\n"
      "  TRACK 01 AUDIO\n"
      "    INDEX 01 00:00:00\n"
      "  TRACK 02 AUDIO\n"
      "    INDEX 01 00:02:00\n"
      "  TRACK 03 AUDIO\n"
      "    INDEX 01 00:04:00\n";
   /* What is pressed at which frame, and what is heard 40 frames later */
   static const struct
   {
      uint16_t frame;
      uint8_t button;
      uint8_t sides;
   } presses[] =
   {
      { 200, RETRO_DEVICE_ID_JOYPAD_START, 1 },
      { 250, RETRO_DEVICE_ID_JOYPAD_RIGHT, 2 },
      { 300, RETRO_DEVICE_ID_JOYPAD_A,     0 },
      { 345, RETRO_DEVICE_ID_JOYPAD_A,     2 },
      { 388, RETRO_DEVICE_ID_JOYPAD_LEFT,  1 },
      { 430, RETRO_DEVICE_ID_JOYPAD_B,     0 },
      { 480, RETRO_DEVICE_ID_JOYPAD_RIGHT, 0 },
      { 530, RETRO_DEVICE_ID_JOYPAD_RIGHT, 0 },
      { 580, RETRO_DEVICE_ID_JOYPAD_START, 3 },
      { 900, RETRO_DEVICE_ID_JOYPAD_START, 1 }    /* After the end */
   };
   size_t i, size;
   uint8_t *buf;
   unsigned next   = 0;
   int ok          = 1;
   int sides       = 0;
   const size_t bytes = (size_t)TRACK * 3 * 2352;
   uint8_t *bin       = (uint8_t*)calloc(1, bytes);

   for (i = 0; i < bytes; i += 2)
      if ((i / (TRACK * 2352UL) + 1) & (1 << ((i >> 1) & 1)))
         bin[i + 1]   = ((i / 200) & 1) ? 0x20 : 0xe0;
   write_file(disc_two_bin, bin, bytes);
   write_file(disc_two_cue, cue, sizeof(cue) - 1);
   free(bin);

   input_mask = 0;
   if (!start(disc_two_cue, NULL, 0, "cue"))
      return 0;
   size       = core.serialize_size();
   buf        = (uint8_t*)malloc(size);
   record     = (int16_t*)calloc(FRAMES, 1100 * 4);
   for (i = 0; i < FRAMES; i++)
   {
      const unsigned frame = presses[next].frame;

      input_held  = (i >= frame && i < frame + 4)
         ? 1u << presses[next].button : 0;
      sides       = heard();
      ok          = ok && core.serialize(buf, size)
         && core.unserialize(buf, size);
      if (i < presses[0].frame || i == 850)
         ok       = ok && !sides;
      if (i == frame + 40)
      {
         ok       = ok && sides == presses[next].sides;
         if (++next == sizeof(presses) / sizeof(presses[0]))
            break;
      }
   }
   input_held = 0;
   input_mask = 0xffff;
   free(record);
   free(buf);
   record     = NULL;
   stop();
   return ok && next == sizeof(presses) / sizeof(presses[0]);
}

/* Where a section of a state starts, 0 without it */
static size_t find_section(const uint8_t *state, size_t size, const char *name)
{
   size_t at = 32;

   while (at + 36 <= size && state[at])
   {
      const uint8_t *len = state + at + 32;

      if (!strncmp((const char*)state + at, name, 32))
         return at;
      at += 36 + (len[0] | (len[1] << 8) | ((size_t)len[2] << 16)
            | ((size_t)len[3] << 24));
   }
   return 0;
}

/* A state from the other kind of system card, a real one or the built-in one.
 * It is taken while the program waits for a picture. Otherwise, nothing
 * changes. */
static int check_other_card(void)
{
   unsigned i;
   size_t at, size, other_size;
   uint8_t *state, *other, *now;
   uint8_t *bin       = write_boot_disc();
   const uint8_t *ram = NULL;
   int ok             = 0;

   remove(disc_bios);
   if (start(disc_two_cue, NULL, 0, "cue"))
   {
      size   = core.serialize_size();
      state  = (uint8_t*)calloc(1, size);
      now    = (uint8_t*)calloc(1, size);
      ram    = (const uint8_t*)core.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);

      for (i = 0; i < 420; i++)
         core.run();
      ok     = core.serialize(state, size) && boot_results(bin);
      at     = find_section(state, size, "SYSCARD");
      stop();

      /* One that does not have the same calls. That it goes on as before shows
       * by its state. */
      build_bios(1);
      write_bios();
      if (ok && at && start(disc_two_cue, NULL, 0, "cue"))
      {
         for (i = 0; i < 30; i++)
            core.run();
         other_size = core.serialize_size();
         other      = (uint8_t*)calloc(2, other_size);
         ok         = core.serialize(other, other_size)
            && !core.unserialize(state, size)
            && core.serialize(other + other_size, other_size)
            && !memcmp(other, other + other_size, other_size);
         stop();

         remove(disc_bios);
         ok         = ok && start(disc_two_cue, NULL, 0, "cue");
         if (ok)
         {
            unsigned count;

            ram     = (const uint8_t*)core.get_memory_data(
                  RETRO_MEMORY_SYSTEM_RAM);
            for (i = 0; i < 3; i++)
               core.run();
            ok      = core.serialize(now, size)
               && !core.unserialize(other, other_size);

            /* As a real card would have it, with nothing of the built-in one */
            put_32(state + 20, (uint32_t)at);
            ok      = ok && core.unserialize(state, at);
            count   = ram[0x50];
            for (i = 0; i < 20; i++)
               core.run();
            ok      = ok && ((ram[0x50] - count) & 0xff) >= 19
               && core.unserialize(now, size);
            stop();
         }
         free(other);
      }
      else
         ok = 0;
      free(state);
      free(now);
   }
   free(bin);
   return ok;
}

static int run_checks(void)
{
   hashes_t a, b;
   int failed  = 0;
   int ok;

   build_rom(1, 0);
   failed += report("one video frame and steady audio per run",
         check_pacing());
   failed += report("frameskip", check_frameskip());
   failed += report("state replay", check_replay("rom.pce", "pce"));

   dirty_heap(0x00);
   ok      = session(&a, "rom.pce", "pce", 120);
   dirty_heap(0xa5);
   ok      = ok && session(&b, "rom.pce", "pce", 120);
   failed += report("identical sessions save identical states",
         ok && same(&a, &b));

   build_rom(2, 0);
   ok      = ok && session(&b, "rom.pce", "pce", 120);
   build_rom(1, 0);
   ok      = ok && session(&b, "rom.pce", "pce", 120);
   failed += report("nothing is left of the game before",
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
   failed += report("picture of a loaded state",
         check_state_picture("rom.sgx", "sgx"));
   failed += report("sound with run-ahead", check_run_ahead("rom.sgx", "sgx"));
   failed += report("dot clock rewritten on every line",
         check_dot_clock_writes());
   failed += report("header without content is refused",
         !start("rom.pce", rom, 512, "pce"));

   failed += report("SuperGrafx by extension", check_supergrafx());
   failed += report("interrupts while the program waits", check_waiting());
   failed += report("instruction across two pages", check_across_pages());
   failed += report("tone of the PSG, and the volume of a channel",
         check_channel_volume());
   failed += report("writes to the PSG", check_tone_writes());
   failed += report("cheats", check_cheats());
   failed += report("scroll writes", check_scroll_writes());
   failed += report("dot clock settings 2 and 3 are the same",
         check_dot_clock());
   failed += report("display that starts at the left edge",
         check_display_start(0));
   failed += report("display that starts past the right edge",
         check_display_start(0x7f));
   failed += report("interrupt after a branch below address 0",
         check_branch_below_0());
   failed += report("timer while the VDC is read", check_timer());
   failed += report("interrupt at the end of a transfer in VRAM",
         check_transfer());
   failed += report("battery RAM of the Tsushin Booster",
         check_battery_ram());
   failed += report("loops that count", check_loops());
   failed += report("McGenjin cartridge", check_mcgenjin());
   failed += report("bank switch of the McGenjin", check_bank_switch(1));
   failed += report("bank switch of Street Fighter II", check_bank_switch(0));
   failed += report("mouse, plugged in before the game",
         check_port(RETRO_DEVICE_MOUSE, 0x0f, 0x0e));
   failed += report("time of accesses to the video chips",
         check_port_time());
   failed += report("slow mouse", check_slow_mouse());
   failed += report("speed of turbo", check_turbo("Fast", 4)
         && check_turbo("1", 2) && check_turbo("5", 6)
         && check_turbo("Slow", 16));
   failed += report("width in the 352 pixel mode",
         width_of_352("enabled", "disabled") == 375
         && width_of_352("enabled", "300") == 300
         && width_of_352("auto", "320") == 320
         && width_of_352("auto", "disabled") == 352);
   failed += report("empty port",
         check_port(RETRO_DEVICE_NONE, 0x0f, 0x0f));

   build_bios(1);
   write_disc(1);
   failed += report("disc without a file for the system card",
         !check_missing(disc_cue, "cue"));
   failed += report("built-in system card", check_built_in_card());
   failed += report("state from the other system card", check_other_card());
   remove(disc_bios);
   failed += report("built-in CD player", check_cd_player());
   build_bios(1);
   write_bios();
   failed += report("CD state replay", check_replay(disc_cue, "cue"));
   failed += report("hidden CD frames", check_hidden_frames(disc_cue, "cue"));
   failed += report("CD sound with run-ahead",
         check_run_ahead(disc_cue, "cue"));
   failed += report("CD memory map", check_cd_map());
   failed += report("damaged states are refused",
         check_damaged_state(disc_cue, "cue"));
   failed += report("state size with the Arcade Card", check_state_size());
   failed += report("ADPCM with run-ahead", check_adpcm_run_ahead());
   failed += report("RAM of the Arcade Card in states", check_card_ram());
   build_bios(1);
   write_bios();
   write_set();
   failed += report("disc swap", check_disc_swap());
   failed += report("disc list", check_disc_list());
   failed += report("disc to start with", check_first_disc());
   ok      = session(&a, disc_cue, "cue", 400);
   failed += report("cue/bin", ok);
   write_cue(0);
   ok      = session(&b, disc_cue, "cue", 400);
   write_cue(1);
   failed += report("cue sheet without a newline at the end",
         ok && same(&a, &b));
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

   opt_key[opt_count]   = "pce_cdignoreerrors";
   opt_val[opt_count++] = "enabled";
   ok      = session(&b, disc_cue, "cue", 400);
   failed += report("read errors are ignored: none",
         ok && a.video == b.video && a.audio == b.audio);
   ok      = session(&b, disc_raw_cue, "cue", 400);
   failed += report("read errors are ignored: raw sectors",
         ok && a.video != b.video);
   opt_val[opt_count - 1] = "disabled";
   ok      = session(&b, disc_raw_cue, "cue", 400);
   failed += report("damaged raw sectors are corrected again",
         ok && a.video == b.video && a.audio == b.audio);
   opt_count--;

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
