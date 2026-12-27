/* Headless frontend for the core. It builds its own HuCard images, system
 * card and disc images, so it needs no content files.
 *
 *   core_test CORE check                      run the regression tests
 *   core_test CORE hash [opt...]              print video/audio/state hashes
 *   core_test CORE bench [opt...]             print frames per second
 *
 *   opt: seed=N frames=N sgx cd chd=FILE key=value (core option)
 *        rewind (save and load a state after every frame)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <process.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#include <sys/stat.h>
#endif

#include <libretro.h>

#define ROM_SIZE    0x40000
#define BANK        0x2000
#define SCRIPT_BANK 5
#define SCRIPT_SIZE (4 * BANK)
#define MAX_OPTS    64

typedef struct
{
   uint64_t video;
   uint64_t audio;
   uint64_t state;
} hashes_t;

typedef struct
{
   void (*init)(void);
   void (*deinit)(void);
   void (*set_environment)(retro_environment_t);
   void (*set_video_refresh)(retro_video_refresh_t);
   void (*set_audio_sample)(retro_audio_sample_t);
   void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
   void (*set_controller_port_device)(unsigned, unsigned);
   bool (*load_game)(const struct retro_game_info*);
   void (*unload_game)(void);
   void (*run)(void);
   void (*get_system_av_info)(struct retro_system_av_info*);
   void (*reset)(void);
   size_t (*serialize_size)(void);
   bool (*serialize)(void*, size_t);
   bool (*unserialize)(const void*, size_t);
   void (*cheat_reset)(void);
   void (*cheat_set)(unsigned index, bool enabled, const char *code);
   void *(*get_memory_data)(unsigned id);
   size_t (*get_memory_size)(unsigned id);
} core_t;

struct retro_vfs_file_handle
{
   FILE *file;
   char path[600];
};

static core_t core;
static struct retro_vfs_interface vfs_iface;
static hashes_t hashes;
static struct retro_game_info_ext game_ext;
static const char *opt_key[MAX_OPTS];
static const char *opt_val[MAX_OPTS];
static unsigned opt_count;
static int hashing        = 1;
static int no_ext_info;
static int offer_vfs;
static int hide_frames;
static int av_flags       = -1;     /* sent as they are, if set */
static int state_context;           /* what states are for */
static int16_t *record;             /* for the sound, if set */
static int rewind_bench;
static unsigned vfs_opens;
static int frontend_persistent;
static int use_bitmasks   = 1;
static unsigned input_mask = 0xffff;
static unsigned input_held;         /* These as well, on the first port */
static unsigned bpp       = 2;
static unsigned video_calls;
static unsigned poll_seed;
static unsigned input_calls;
static unsigned messages;
static unsigned width_max;
static int count_mixed;               /* Look for lines that start with */
static unsigned mixed_lines;          /* more than one color */
static unsigned repeats;              /* Frames without a new picture */
static retro_audio_buffer_status_callback_t buffer_status;
static unsigned min_latency;
static int look_down;                 /* Take a pixel of each line */
static uint16_t column[256];
static size_t audio_frames;
static double audio_rate;            /* What the core says it is */
static char sys_dir[512];
static uint8_t rom[ROM_SIZE];
static struct retro_memory_descriptor map_descs[8];
static unsigned map_count;
static struct retro_disk_control_ext_callback drive;
static unsigned drive_version = 1;
static const char *first_image;     /* starts with this one, */
static unsigned first_index;        /* at this position */
static int early_port         = -1; /* what port 1 has before the game */
static int steady_mouse;
static unsigned pc;
static uint32_t rng_state;

static uint32_t rnd(void)
{
   rng_state = rng_state * 1664525u + 1013904223u;
   return rng_state >> 8;
}

static uint64_t hash_mem(uint64_t h, const void *data, size_t len)
{
   const uint8_t *p = (const uint8_t*)data;
   uint32_t a       = (uint32_t)h;
   uint32_t b       = (uint32_t)(h >> 32);
   while (len--)
   {
      a = (a ^ *p++) * 16777619u;
      b = (b << 5) + (b >> 27) + a;
   }
   return ((uint64_t)b << 32) | a;
}

/* Frontend callbacks */

static void RETRO_CALLCONV core_log(enum retro_log_level level,
      const char *fmt, ...)
{
   va_list ap;
   if (level < RETRO_LOG_ERROR || !getenv("CORE_TEST_LOG"))
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

/* Frontend file system over stdio, to see which files go through it */

static const char *RETRO_CALLCONV vfs_path(struct retro_vfs_file_handle *h)
{
   return h->path;
}

static struct retro_vfs_file_handle *RETRO_CALLCONV vfs_open(const char *path,
      unsigned mode, unsigned hints)
{
   struct retro_vfs_file_handle *h;
   FILE *file = fopen(path, (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         ? "wb" : "rb");
   (void)hints;
   if (!file)
      return NULL;
   h       = (struct retro_vfs_file_handle*)malloc(sizeof(*h));
   h->file = file;
   sprintf(h->path, "%.590s", path);
   vfs_opens++;
   return h;
}

static int RETRO_CALLCONV vfs_close(struct retro_vfs_file_handle *h)
{
   int ret = fclose(h->file);
   free(h);
   return ret;
}

static int64_t RETRO_CALLCONV vfs_tell(struct retro_vfs_file_handle *h)
{
   return ftell(h->file);
}

static int64_t RETRO_CALLCONV vfs_seek(struct retro_vfs_file_handle *h,
      int64_t offset, int whence)
{
   int w = whence == RETRO_VFS_SEEK_POSITION_START ? SEEK_SET
         : whence == RETRO_VFS_SEEK_POSITION_CURRENT ? SEEK_CUR : SEEK_END;
   return fseek(h->file, (long)offset, w) ? -1 : ftell(h->file);
}

static int64_t RETRO_CALLCONV vfs_size(struct retro_vfs_file_handle *h)
{
   long pos = ftell(h->file);
   long size;
   fseek(h->file, 0, SEEK_END);
   size = ftell(h->file);
   fseek(h->file, pos, SEEK_SET);
   return size;
}

static int64_t RETRO_CALLCONV vfs_read(struct retro_vfs_file_handle *h,
      void *data, uint64_t len)
{
   return (int64_t)fread(data, 1, (size_t)len, h->file);
}

static int64_t RETRO_CALLCONV vfs_write(struct retro_vfs_file_handle *h,
      const void *data, uint64_t len)
{
   return (int64_t)fwrite(data, 1, (size_t)len, h->file);
}

static int RETRO_CALLCONV vfs_flush(struct retro_vfs_file_handle *h)
{
   return fflush(h->file);
}

static bool RETRO_CALLCONV environment(unsigned cmd, void *data)
{
   unsigned i;
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = core_log;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char**)data = sys_dir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         bpp = (*(enum retro_pixel_format*)data
               == RETRO_PIXEL_FORMAT_XRGB8888) ? 4 : 2;
         return true;
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
         return use_bitmasks ? true : false;
      case RETRO_ENVIRONMENT_SET_MESSAGE:
         messages++;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
         if (data)
            *(int*)data = state_context;
         return true;
      case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
         buffer_status = data ? ((const struct
                  retro_audio_buffer_status_callback*)data)->callback : NULL;
         return true;
      case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
         min_latency = *(const unsigned*)data;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
         if (av_flags >= 0)
         {
            *(int*)data = av_flags;
            return true;
         }
         if (!hide_frames)
            return false;
         if (data)
            *(int*)data = (video_calls % 3) ? 2 : 3;
         return true;
      case RETRO_ENVIRONMENT_GET_GAME_INFO_EXT:
         if (no_ext_info)
            return false;
         *(const struct retro_game_info_ext**)data = &game_ext;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         {
            struct retro_variable *var = (struct retro_variable*)data;
            var->value                 = NULL;
            for (i = 0; i < opt_count; i++)
               if (!strcmp(opt_key[i], var->key))
                  var->value = opt_val[i];
            return var->value ? true : false;
         }
      case RETRO_ENVIRONMENT_GET_VFS_INTERFACE:
         {
            struct retro_vfs_interface_info *info
               = (struct retro_vfs_interface_info*)data;
            if (!offer_vfs)
               return false;
            vfs_iface.get_path               = vfs_path;
            vfs_iface.open                   = vfs_open;
            vfs_iface.close                  = vfs_close;
            vfs_iface.size                   = vfs_size;
            vfs_iface.tell                   = vfs_tell;
            vfs_iface.seek                   = vfs_seek;
            vfs_iface.read                   = vfs_read;
            vfs_iface.write                  = vfs_write;
            vfs_iface.flush                  = vfs_flush;
            info->required_interface_version = 2;
            info->iface                      = &vfs_iface;
            return true;
         }
      case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
         {
            const struct retro_memory_map *map
               = (const struct retro_memory_map*)data;
            map_count = map->num_descriptors;
            if (map_count > sizeof(map_descs) / sizeof(map_descs[0]))
               return false;
            memcpy(map_descs, map->descriptors, map_count * sizeof(*map_descs));
            return true;
         }
      case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
         *(unsigned*)data = drive_version;
         return drive_version ? true : false;
      case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
         drive = *(const struct retro_disk_control_ext_callback*)data;
         return true;
      case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
         memset(&drive, 0, sizeof(drive));
         memcpy(&drive, data, sizeof(struct retro_disk_control_callback));
         return true;
      default:
         break;
   }
   return false;
}

static void RETRO_CALLCONV video_refresh(const void *data, unsigned width,
      unsigned height, size_t pitch)
{
   unsigned y;
   unsigned dim[2];
   video_calls++;
   if (!data)
      repeats++;
   if (width > width_max)
      width_max = width;
   if (count_mixed && data && width <= 2048 && bpp == 2)
      for (y = 0; y < height; y++)
         if (memcmp((const uint8_t*)data + y * pitch,
                  (const uint8_t*)data + y * pitch + 8 * bpp, 8 * bpp))
            mixed_lines++;
   if (look_down && data)
      for (y = 0; y < height && y < 256; y++)
         memcpy(&column[y], (const uint8_t*)data + y * pitch
               + width / 2 * bpp, 2);
   if (!hashing || !data)
      return;
   dim[0]       = width;
   dim[1]       = height;
   hashes.video = hash_mem(hashes.video, dim, sizeof(dim));
   for (y = 0; y < height; y++)
      hashes.video = hash_mem(hashes.video,
            (const uint8_t*)data + y * pitch, width * bpp);
}

static void RETRO_CALLCONV audio_sample(int16_t left, int16_t right)
{
   (void)left;
   (void)right;
}

static size_t RETRO_CALLCONV audio_batch(const int16_t *data, size_t frames)
{
   if (record)
      memcpy(record + audio_frames * 2, data, frames * 4);
   audio_frames += frames;
   if (hashing)
      hashes.audio = hash_mem(hashes.audio, data, frames * 4);
   return frames;
}

static void RETRO_CALLCONV input_poll(void)
{
   poll_seed = poll_seed * 69069 + 5;
}

static int16_t RETRO_CALLCONV input_state(unsigned port, unsigned device,
      unsigned index, unsigned id)
{
   unsigned bits = ((poll_seed >> 12) ^ (port * 0x1357)) & input_mask;
   (void)index;
   input_calls++;
   if (!port)
      bits      |= input_held;
   if (device == RETRO_DEVICE_MOUSE && steady_mouse)
      return id == RETRO_DEVICE_ID_MOUSE_X ? 5
         : id == RETRO_DEVICE_ID_MOUSE_Y ? -7
         : id == RETRO_DEVICE_ID_MOUSE_LEFT;
   if (device == RETRO_DEVICE_MOUSE)
      return (int16_t)((bits >> id) & 7) - 3;
   if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
      return (int16_t)bits;
   return (bits >> id) & 1;
}

/* HuCard builder */

static void op1(unsigned a)
{
   rom[pc++] = (uint8_t)a;
}

static void op2(unsigned a, unsigned b)
{
   op1(a);
   op1(b);
}

static void op3(unsigned a, unsigned w)
{
   op1(a);
   op1(w);
   op1(w >> 8);
}

static void block(unsigned op, unsigned src, unsigned dst, unsigned len)
{
   op3(op,  src);
   op2(dst, dst >> 8);
   op2(len, len >> 8);
}

static void vdc_reg(unsigned reg, unsigned val)
{
   op2(0x03, reg);
   op2(0x13, val);
   op2(0x23, val >> 8);
}

/* Store through the I/O page, for the VDC at base */
static void vdc_reg_at(unsigned base, unsigned reg, unsigned val)
{
   op2(0xa9, reg);
   op3(0x8d, base);
   op2(0xa9, val);
   op3(0x8d, base + 2);
   op2(0xa9, val >> 8);
   op3(0x8d, base + 3);
}

static unsigned script_put(unsigned pos, unsigned addr, unsigned val)
{
   uint8_t *s = rom + SCRIPT_BANK * BANK;
   s[pos + 0] = (uint8_t)addr;
   s[pos + 1] = (uint8_t)(addr >> 8);
   s[pos + 2] = (uint8_t)val;
   return pos + 3;
}

static unsigned script_vdc(unsigned pos, unsigned base, unsigned reg,
      unsigned val)
{
   pos = script_put(pos, base, reg);
   pos = script_put(pos, base + 2, val);
   return script_put(pos, base + 3, val >> 8);
}

static void build_script(int sgx)
{
   static const unsigned mwr[8] = { 0x10, 0x50, 0x20, 0x40, 0x14, 0x13,
      0x93, 0x00 };
   static const unsigned hdr[3] = { 0x031f, 0x042b, 0x063f };
   static const unsigned hsr[3] = { 0x0202, 0x0303, 0x0a05 };
   unsigned pos    = 0;
   unsigned frame  = 0;
   unsigned end    = SCRIPT_SIZE - 512;

   while (pos < end)
   {
      unsigned i;
      unsigned base = (sgx && (frame & 1)) ? 0x10 : 0x00;
      unsigned n    = rnd() % 10;

      pos = script_vdc(pos, base, 7, frame * 3);
      pos = script_vdc(pos, base, 8, rnd());
      pos = script_vdc(pos, base, 6, 0x40 + rnd() % 240);

      for (i = 0; i < n; i++)
      {
         unsigned reg = rnd() % 10;
         pos          = script_put(pos, 0x0800 + reg, rnd());
      }

      /* Keep the tone channels audible */
      pos = script_put(pos, 0x0801, 0xff);
      pos = script_put(pos, 0x0800, rnd() % 6);
      pos = script_put(pos, 0x0805, 0xff);
      pos = script_put(pos, 0x0804, 0x80 | (rnd() & 0x5f));

      if (!(frame % 7))
      {
         unsigned r = rnd() % 3;
         unsigned c = (rnd() & 3) ? r : rnd() % 3;
         pos        = script_vdc(pos, base, 10, hsr[r]);
         pos        = script_vdc(pos, base, 11, hdr[r]);
         r         |= (rnd() & 1) << 2;
         r         |= (rnd() % 5) ? 0 : 0x80;
         pos        = script_put(pos, 0x0400, r);
         /* dot clock written by the raster handler */
         pos        = script_put(pos, 0x2012, c);
      }
      if (!(frame % 5))
         pos = script_vdc(pos, base, 9, mwr[rnd() & 7]);
      if (!(frame % 3))
      {
         unsigned cr = 0x000c;
         cr         |= (rnd() % 9) ? 0x00c0 : (rnd() & 0xc0);
         cr         |= rnd() & 3;
         cr         |= (rnd() % 6) ? 0 : 0x1000;
         cr         |= (rnd() % 11) ? 0 : 0x0100;
         pos         = script_vdc(pos, base, 5, cr);
      }
      if (!(frame % 4))
      {
         /* VRAM or palette upload through the RAM-resident TIA */
         unsigned src = 0x4000 + (rnd() % 0x5000);
         unsigned len = 32 + (rnd() & 0x1fe);
         pos = script_put(pos, 0x2201, src);
         pos = script_put(pos, 0x2202, src >> 8);
         if (rnd() & 1)
         {
            pos = script_vdc(pos, base, 0, rnd() & 0x7fff);
            pos = script_put(pos, base, 2);
            pos = script_put(pos, 0x2203, base + 2);
            pos = script_put(pos, 0x2204, 0);
         }
         else
         {
            pos = script_put(pos, 0x0402, rnd());
            pos = script_put(pos, 0x0403, rnd());
            pos = script_put(pos, 0x2203, 0x04);
            pos = script_put(pos, 0x2204, 0x04);
         }
         pos = script_put(pos, 0x2205, len);
         pos = script_put(pos, 0x2206, len >> 8);
         pos = script_put(pos, 0xfe00, 0);
      }
      if (!(frame % 13))
      {
         /* VRAM to VRAM DMA */
         pos = script_vdc(pos, base, 15, 0x10 | (rnd() & 0x0e));
         pos = script_vdc(pos, base, 16, rnd() & 0x7fff);
         pos = script_vdc(pos, base, 17, rnd() & 0x7fff);
         pos = script_vdc(pos, base, 18, rnd() & 0x1ff);
      }
      if (!(frame % 6))
      {
         pos = script_put(pos, 0x0c00, 8 + (rnd() & 0x3f));
         pos = script_put(pos, 0x0c01, rnd() & 1);
      }
      if (sgx)
         for (i = 0; i < 3; i++)
         {
            unsigned reg = rnd() % 7;
            pos          = script_put(pos, 0x0008 + reg, rnd());
         }

      pos = script_put(pos, 0xff00, 0);
      frame++;
   }
   /* restart */
   script_put(pos, 0xfd00, 0);
}

/* Emits a run of harmless instructions covering the CPU core */
static void emit_cpu_soup(unsigned bytes)
{
   static const uint8_t imm[] = { 0x69, 0xe9, 0x29, 0x09, 0x49, 0xc9, 0xe0,
      0xc0, 0xa9, 0xa2, 0xa0, 0x89 };
   static const uint8_t zp[]  = { 0x65, 0xe5, 0x25, 0x05, 0x45, 0xc5, 0xe4,
      0xc4, 0xa5, 0xa6, 0xa4, 0x24, 0x85, 0x86, 0x84, 0x64, 0x06, 0x26, 0x46,
      0x66, 0xe6, 0xc6, 0x04, 0x14, 0x07, 0x17, 0x27, 0x37, 0x47, 0x57, 0x67,
      0x77, 0x87, 0x97, 0xa7, 0xb7, 0xc7, 0xd7, 0xe7, 0xf7 };
   static const uint8_t imp[] = { 0xe8, 0xc8, 0xca, 0x88, 0xaa, 0xa8, 0x8a,
      0x98, 0x0a, 0x2a, 0x4a, 0x6a, 0x1a, 0x3a, 0x18, 0x38, 0xb8, 0x22, 0x42,
      0x02, 0x62, 0x82, 0xc2, 0xea, 0xf8, 0xd8 };
   static const uint8_t abx[] = { 0x7d, 0xfd, 0x3d, 0x1d, 0x5d, 0xdd, 0xbd,
      0x79, 0xb9, 0xbe };
   unsigned end = pc + bytes;
   while (pc < end)
   {
      unsigned pick = rnd();
      switch (rnd() % 7)
      {
         case 0:
         case 1:
            op2(imm[pick % sizeof(imm)], rnd());
            break;
         case 2:
            op2(zp[pick % sizeof(zp)], 0x40 + rnd() % 0x90);
            break;
         case 3:
            op1(imp[pick % sizeof(imp)]);
            break;
         case 4:
            op3(abx[pick % sizeof(abx)], 0x4000 + rnd() % 0x4000);
            break;
         case 5:
            op3((pick & 1) ? 0x9d : 0x99, 0x2300 + rnd() % 0x400);
            break;
         case 6:
            /* memory-to-memory form through the T flag */
            op2(0xa2, 0x40 + rnd() % 0x90);
            op1(0xf4);
            op2(imm[pick % 5], rnd());
            break;
      }
   }
   op1(0xd8);
   op1(0x60);
}

static void vectors(unsigned irq2, unsigned irq1, unsigned timer,
      unsigned reset)
{
   pc = 0x1ff6;
   op2(irq2,  irq2 >> 8);
   op2(irq1,  irq1 >> 8);
   op2(timer, timer >> 8);
   op2(reset, reset >> 8);
   op2(reset, reset >> 8);
}

/* Bank 0 is code at $e000, banks 1-4 are data at $4000, banks 5-8 hold the
 * per-frame register script, paged at $c000. */
static void build_rom(unsigned seed, int sgx)
{
   unsigned i, irq1, timer, soup, main_loop, next, done, call, restart, wrap;
   unsigned chip;

   rng_state = seed * 7919u + 17u;
   for (i = 0; i < ROM_SIZE; i++)
      rom[i] = (uint8_t)(rnd() >> 3);

   /* Bank 1: BAT using tiles 256-1023. Bank 2-3: tiles. Bank 4: SAT */
   for (i = 0; i < 0x1000; i++)
      rom[BANK + i * 2 + 1] = (uint8_t)((rom[BANK + i * 2 + 1] & 0xf0)
            | (1 + rnd() % 3));
   for (i = 0; i < 64; i++)
   {
      uint8_t *s   = rom + 4 * BANK + i * 8;
      unsigned y   = 40 + rnd() % 260;
      unsigned x   = 16 + rnd() % 300;
      unsigned pat = 0x80 + rnd() % 0x300;
      /* palette, priority, width, flips and height */
      unsigned att = rnd() & 0xbf8f;
      s[0] = (uint8_t)y;
      s[1] = (uint8_t)(y >> 8);
      s[2] = (uint8_t)x;
      s[3] = (uint8_t)(x >> 8);
      s[4] = (uint8_t)pat;
      s[5] = (uint8_t)(pat >> 8);
      s[6] = (uint8_t)att;
      s[7] = (uint8_t)(att >> 8);
   }
   build_script(sgx);

   /* Reset */
   pc = 0;
   op1(0x78);
   op1(0xd4);
   op1(0xd8);
   op2(0xa9, 0xff); op2(0x53, 0x01);
   op2(0xa9, 0xf8); op2(0x53, 0x02);
   op2(0xa2, 0xff); op1(0x9a);
   op2(0xa9, 1); op2(0x53, 0x04);
   op2(0xa9, 2); op2(0x53, 0x08);
   op2(0xa9, 3); op2(0x53, 0x10);
   op2(0xa9, 4); op2(0x53, 0x20);
   op2(0xa9, SCRIPT_BANK); op2(0x53, 0x40);
   op2(0x64, 0x13);

   for (chip = 0; chip < (sgx ? 2u : 1u); chip++)
   {
      unsigned base = chip * 0x10;
      vdc_reg_at(base, 5, 0);
      vdc_reg_at(base, 0, 0);
      op2(0xa9, 2); op3(0x8d, base);
      block(0xe3, 0x4000, base + 2, 0x2000);
      vdc_reg_at(base, 0, 0x1000);
      op2(0xa9, 2); op3(0x8d, base);
      block(0xe3, 0x6000, base + 2, 0x4000);
      block(0xe3, 0x4000, base + 2, 0x2000);
      vdc_reg_at(base, 0, 0x7f00);
      op2(0xa9, 2); op3(0x8d, base);
      block(0xe3, 0xa000, base + 2, 0x0200);
      vdc_reg_at(base, 0x09, 0x0010);
      vdc_reg_at(base, 0x0a, 0x0202);
      vdc_reg_at(base, 0x0b, 0x031f);
      vdc_reg_at(base, 0x0c, 0x0f02);
      vdc_reg_at(base, 0x0d, 0x00ef);
      vdc_reg_at(base, 0x0e, 0x0003);
      vdc_reg_at(base, 0x0f, 0x0010);
      vdc_reg_at(base, 0x13, 0x7f00);
      vdc_reg_at(base, 0x05, 0x00cc);
   }
   op3(0x9c, 0x0400);
   op3(0x9c, 0x0402);
   op3(0x9c, 0x0403);
   block(0xe3, 0x4000, 0x0404, 0x0400);

   /* Waveforms for the six PSG channels */
   op2(0xa2, 0);
   i = pc;
   op3(0x8e, 0x0800);
   op3(0x9c, 0x0804);
   op2(0xa0, 0);
   {
      unsigned w = pc;
      op3(0xb9, 0x4100);
      op3(0x8d, 0x0806);
      op1(0xc8);
      op2(0xc0, 32);
      op2(0xd0, (w - (pc + 2)) & 0xff);
   }
   op3(0x8e, 0x0803);
   op3(0x8e, 0x0802);
   op1(0xe8);
   op2(0xe0, 6);
   op2(0xd0, (i - (pc + 2)) & 0xff);

   /* TIA + RTS in RAM, script pointer */
   op2(0xa9, 0xe3); op3(0x8d, 0x2200);
   op2(0xa9, 0x60); op3(0x8d, 0x2207);
   op2(0x64, 0x10);
   op2(0x64, 0x12);
   op2(0x64, 0x14);
   op2(0xa9, 0xc0); op2(0x85, 0x15);
   op3(0x9c, 0x1402);
   op1(0x58);

   /* Once per frame: apply the script, then run CPU soup until vblank */
   main_loop = pc;
   restart   = 0xe000 + pc;
   op2(0xa9, SCRIPT_BANK); op1(0x18); op2(0x65, 0x13); op2(0x53, 0x40);
   next = pc;
   op2(0xa0, 1);
   op2(0xb1, 0x14);              /* lda (script),y */
   op2(0x85, 0x17);
   op2(0xb2, 0x14);
   op2(0x85, 0x16);
   op1(0xc8);
   op2(0xb1, 0x14);
   op2(0x85, 0x18);
   /* script += 3, paging at $e000 */
   op1(0x18);
   op2(0xa5, 0x14); op2(0x69, 3); op2(0x85, 0x14);
   op2(0x90, 2);
   op2(0xe6, 0x15);
   op2(0xa5, 0x17);
   op2(0xc9, 0xff); op2(0xf0, 0); done    = pc;
   op2(0xc9, 0xfe); op2(0xf0, 0); call    = pc;
   op2(0xc9, 0xfd); op2(0xf0, 0); wrap    = pc;
   op2(0xa5, 0x18);
   op2(0x92, 0x16);              /* sta (ptr) */
   op2(0x80, (next - (pc + 2)) & 0xff);

   rom[call - 1] = (uint8_t)(pc - call);
   op3(0x20, 0x2200);
   op2(0x80, (next - (pc + 2)) & 0xff);

   rom[wrap - 1] = (uint8_t)(pc - wrap);
   op2(0x64, 0x14);
   op2(0xa9, 0xc0); op2(0x85, 0x15);
   op2(0x64, 0x13);
   op3(0x4c, restart);

   rom[done - 1] = (uint8_t)(pc - done);
   /* page the script when the pointer passed $d800 */
   op2(0xa5, 0x15); op2(0xc9, 0xd8); op2(0x90, 7);
   op1(0x38); op2(0xe9, 0x20); op2(0x85, 0x15);
   op2(0xe6, 0x13);
   i = pc;
   soup = pc + 14;
   op3(0x20, 0xe000 + soup);
   /* joypad */
   op3(0x8d, 0x1000);
   op3(0xad, 0x1000);
   op2(0xa5, 0x10);
   op1(0xea);
   op2(0xf0, (i - (pc + 2)) & 0xff);
   op2(0x64, 0x10);
   op3(0x4c, restart);
   soup      = pc;
   rom[i + 1] = (uint8_t)(0xe000 + soup);
   rom[i + 2] = (uint8_t)((0xe000 + soup) >> 8);
   (void)main_loop;
   emit_cpu_soup(0x900);

   /* VDC interrupt: vblank sets the flag, raster rewrites scroll and dot
    * clock */
   irq1 = 0xe000 + pc;
   op1(0x48);
   op3(0xad, 0x0000);
   op2(0x85, 0x19);
   if (sgx)
      op3(0xad, 0x0010);
   op2(0x29, 0x20);
   op2(0xf0, 2);
   op2(0xe6, 0x10);
   op2(0xa5, 0x19);
   op2(0x29, 0x04);
   op2(0xf0, 0); i = pc;
   op2(0x03, 0x07);
   op2(0xa5, 0x11); op1(0x1a); op2(0x85, 0x11);
   op3(0x8d, 0x0002);
   op2(0x23, 0x00);
   op2(0xa5, 0x12);
   op3(0x8d, 0x0400);
   rom[i - 1] = (uint8_t)(pc - i);
   op1(0x68);
   op1(0x40);

   timer = 0xe000 + pc;
   op3(0x8d, 0x1403);
   op2(0xe6, 0x1a);
   op1(0x40);

   vectors(timer, irq1, timer, 0xe000);
}

/* Session */

static void *sym(void *lib, const char *name)
{
#ifdef _WIN32
   void *p = (void*)GetProcAddress((HMODULE)lib, name);
#else
   void *p = dlsym(lib, name);
#endif
   if (!p)
   {
      fprintf(stderr, "missing symbol %s\n", name);
      exit(2);
   }
   return p;
}

static void open_core(const char *path)
{
#ifdef _WIN32
   void *lib = (void*)LoadLibraryA(path);
#else
   void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
   if (!lib)
   {
      fprintf(stderr, "cannot load %s\n", path);
      exit(2);
   }
#define SYM(field) *(void**)(&core.field) = sym(lib, "retro_" #field)
   SYM(init);
   SYM(deinit);
   SYM(set_environment);
   SYM(set_video_refresh);
   SYM(set_audio_sample);
   SYM(set_audio_sample_batch);
   SYM(set_input_poll);
   SYM(set_input_state);
   SYM(set_controller_port_device);
   SYM(load_game);
   SYM(unload_game);
   SYM(run);
   SYM(get_system_av_info);
   SYM(reset);
   SYM(serialize_size);
   SYM(serialize);
   SYM(unserialize);
   SYM(cheat_reset);
   SYM(cheat_set);
   SYM(get_memory_data);
   SYM(get_memory_size);
#undef SYM
}

static int start(const char *path, const uint8_t *data, size_t size,
      const char *ext)
{
   unsigned i;
   struct retro_game_info info;
   struct retro_system_av_info av;

   memset(&hashes, 0, sizeof(hashes));
   memset(&info, 0, sizeof(info));
   memset(&game_ext, 0, sizeof(game_ext));
   video_calls  = 0;
   audio_frames = 0;
   width_max    = 0;
   messages     = 0;
   poll_seed    = 1;

   game_ext.full_path       = path;
   game_ext.ext             = ext;
   game_ext.data            = data;
   game_ext.size            = size;
   game_ext.persistent_data = frontend_persistent ? true : false;
   info.path                = path;

   core.set_environment(environment);
   core.init();
   core.set_video_refresh(video_refresh);
   core.set_audio_sample(audio_sample);
   core.set_audio_sample_batch(audio_batch);
   core.set_input_poll(input_poll);
   core.set_input_state(input_state);
   if (early_port >= 0)
      core.set_controller_port_device(0, (unsigned)early_port);
   if (first_image)
      drive.set_initial_image(first_index, first_image);
   if (!core.load_game(&info))
   {
      core.deinit();
      return 0;
   }
   core.get_system_av_info(&av);
   audio_rate = av.timing.sample_rate;
   for (i = early_port >= 0 ? 5 : 0; i < 5; i++)
      core.set_controller_port_device(i,
            i == 1 ? RETRO_DEVICE_MOUSE : RETRO_DEVICE_JOYPAD);
   return 1;
}

static void stop(void)
{
   core.unload_game();
   core.deinit();
}

static void hash_state(uint8_t *buf, size_t size)
{
   memset(buf, 0, size);
   if (!core.serialize(buf, size))
   {
      fprintf(stderr, "serialize failed\n");
      exit(1);
   }
   /* The state says how long it is, the rest is padding */
   hashes.state = hash_mem(hashes.state, buf, (size_t)buf[20]
         | ((size_t)buf[21] << 8) | ((size_t)buf[22] << 16));
}

/* Runs frames, saving and reloading the state on the way */
static void run_frames(unsigned frames)
{
   unsigned i;
   size_t size  = core.serialize_size();
   uint8_t *buf = (uint8_t*)malloc(size);
   for (i = 0; i < frames; i++)
   {
      core.run();
      if (rewind_bench)
         core.unserialize(buf, core.serialize(buf, core.serialize_size())
               ? size : 0);
      if (hashing && (i % 50) == 20)
         hash_state(buf, size);
      if (hashing && (i % 200) == 190)
         core.unserialize(buf, size);
   }
   if (hashing)
      hash_state(buf, size);
   free(buf);
}

static int same(const hashes_t *a, const hashes_t *b)
{
   return a->video == b->video && a->audio == b->audio
      && a->state == b->state;
}

static int report(const char *name, int ok)
{
   printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
   fflush(stdout);
   return ok ? 0 : 1;
}

#include "../mednafen/cdrom/sector_lec.h"
#include "core_test_ogg.h"
#include "core_test_disc.h"
#include "core_test_check.h"

int main(int argc, char **argv)
{
   int i;
   int sgx              = 0;
   int cd               = 0;
   unsigned seed        = 1;
   unsigned frames      = 600;
   const char *chd      = NULL;

   if (argc < 3)
   {
      fprintf(stderr, "usage: %s CORE check|hash|bench [opt...]\n", argv[0]);
      return 2;
   }

   for (i = 3; i < argc; i++)
   {
      char *eq = strchr(argv[i], '=');
      if (!strcmp(argv[i], "sgx"))
         sgx = 1;
      else if (!strcmp(argv[i], "cd"))
         cd = 1;
      else if (!strcmp(argv[i], "rewind"))
         rewind_bench = 1;
      else if (!strncmp(argv[i], "chd=", 4))
         chd = argv[i] + 4;
      else if (!strncmp(argv[i], "seed=", 5))
         seed = (unsigned)atoi(argv[i] + 5);
      else if (!strncmp(argv[i], "frames=", 7))
         frames = (unsigned)atoi(argv[i] + 7);
      else if (eq && opt_count < MAX_OPTS)
      {
         *eq                 = '\0';
         opt_key[opt_count]  = argv[i];
         opt_val[opt_count++] = eq + 1;
      }
   }

   open_core(argv[1]);
   if (!make_work_dir())
      return 2;

   if (!strcmp(argv[2], "check"))
      i = run_checks();
   else
   {
      clock_t t;
      hashing = strcmp(argv[2], "bench") ? 1 : 0;
      if (cd || chd)
      {
         build_bios(seed);
         write_bios();
         write_disc(seed);
         i = start(chd ? chd : disc_cue, NULL, 0, chd ? "chd" : "cue");
      }
      else
      {
         build_rom(seed, sgx);
         i = start("rom.pce", rom, ROM_SIZE, sgx ? "sgx" : "pce");
      }
      if (!i)
      {
         fprintf(stderr, "load failed\n");
         remove_work_dir();
         return 1;
      }
      t = clock();
      run_frames(frames);
      t = clock() - t;
      if (hashing)
         printf("v=%08lx%08lx a=%08lx%08lx s=%08lx%08lx w=%u af=%lu\n",
               (unsigned long)(hashes.video >> 32),
               (unsigned long)(hashes.video & 0xffffffffu),
               (unsigned long)(hashes.audio >> 32),
               (unsigned long)(hashes.audio & 0xffffffffu),
               (unsigned long)(hashes.state >> 32),
               (unsigned long)(hashes.state & 0xffffffffu),
               width_max, (unsigned long)audio_frames);
      else
         printf("%.1f\n", (double)frames * CLOCKS_PER_SEC / (double)t);
      stop();
      i = 0;
   }
   remove_work_dir();
   return i;
}
