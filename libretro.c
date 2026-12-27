#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <retro_miscellaneous.h>
#include <compat/msvc.h>
#include <compat/strl.h>
#include <formats/rm3u.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "libretro_core_options.h"

#include "mednafen/mednafen.h"
#include "mednafen/file.h"
#include "mednafen/cdrom/cd_image.h"
#include "mednafen/cdrom/disc_list.h"
#include "mednafen/pce/cheats.h"
#include "mednafen/pce/huc.h"
#include "mednafen/pce/input.h"
#include "mednafen/pce/pce.h"
#include "mednafen/pce/vce.h"

#ifndef GIT_VERSION
#define GIT_VERSION ""
#endif

#define CORE_NAME       "Beetle PCE"
#define CORE_VERSION    "v1.29.0"
#define CORE_EXTENSIONS "pce|sgx|cue|ccd|chd|toc|m3u"
#define CORE_FPS        (7159090.90909090 / 455.0 / 263.0)

#define FB_WIDTH  2048
#define FB_HEIGHT 264

/* Not a power of 2: the lines would all land in the same part of the caches,
 * and push each other out of the smaller ones before the frontend reads them */
#define FB_PITCH  2112

/* In a row */
#define FRAMESKIP_MAX 30

#define MAX_PLAYERS 5
#define MAX_BUTTONS 15

/* Of the buttons as a gamepad has them */
#define PAD_I         0
#define PAD_II        1
#define PAD_III       8
#define PAD_IV        9
#define PAD_MODE      12
#define PAD_RESET     0x000C    /* Select and Run */
#define PAD_UP_DOWN   0x0050
#define PAD_SIDEWAYS  0x00A0
#define PAD_6_BUTTONS 0x1000

/* How the turbo of the buttons I and II is used */
enum
{
   TURBO_OFF = 0,
   TURBO_TOGGLE,        /* Others switch it on and off. */
   TURBO_ALWAYS         /* III and IV are I and II with it. */
};

enum
{
   ASPECT_AUTO = 0,
   ASPECT_6_5,
   ASPECT_4_3,
   ASPECT_UNCORRECTED
};

enum
{
   LED_POWER = 0,
   LED_CD,
   LED_COUNT
};

/* The disc in the drive is the only one that is open */
#define NO_DISC (~0u)

retro_log_printf_t log_cb;
char retro_base_directory[PATH_MAX_LENGTH];
unsigned int pce_led_state[LED_COUNT];

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_set_led_state_t led_state_cb;

static bool supports_option_categories;
static bool supports_bitmasks;
static bool failed_init;

static MDFN_Surface *surf;
static unsigned video_width;
static unsigned video_height;
static uint64_t video_frames;
static uint64_t audio_frames;
static size_t state_size;

static int frameskip;                   /* One of these */
enum { FRAMESKIP_OFF = 0, FRAMESKIP_AUTO, FRAMESKIP_MANUAL };
static int frameskip_threshold = 33;    /* How full the buffer is, in percent */
static unsigned frames_skipped;         /* In a row */
static unsigned audio_latency;          /* In milliseconds, for the frontend */
static bool audio_latency_changed;
static bool audio_buffer_active;
static bool audio_buffer_underrun;      /* Soon */
static unsigned audio_buffer_occupancy;

static bool palette_valid;              /* current_palette is what the core uses */
static const uint8_t *current_palette;

static bool cdimagecache;
static bool show_advanced_input_settings = true;
static bool use_palette;
static int blur_passes;                 /* 0 without hires blending */
static int aspect_ratio;

/* As the devices take it: two bytes of buttons, or for a mouse how far it went
 * on each axis and then its buttons. Little endian. */
static uint8_t input_buf[MAX_PLAYERS][5];
static unsigned input_type[MAX_PLAYERS];

static int mouse_sensitivity = 8;       /* In 8ths, as all of its values are */
static bool disable_softreset;
static bool up_down_allowed;

static uint16_t avpad6_enable[MAX_PLAYERS];     /* 0 or PAD_6_BUTTONS */
static bool avpad6_toggle_down[MAX_PLAYERS];

static int turbo_delay;                 /* In frames between each firing */
static int turbo_mode = TURBO_TOGGLE;
static bool turbo_toggle_alt;           /* With L3 and R3 instead of III and IV */
static bool turbo_enable[MAX_PLAYERS][MAX_BUTTONS];
static int turbo_counter[MAX_PLAYERS][MAX_BUTTONS];
static bool turbo_toggle_down[MAX_PLAYERS][MAX_BUTTONS];

static cd_image_t *disc;
static unsigned disc_index = NO_DISC;
static bool disc_ejected;

/* What the frontend wants to start with */
static unsigned initial_index;
static char initial_path[PATH_MAX_LENGTH];

/* Composite palette 2020/09/14
 * authors: Dshadoff, Turboxray, Furrtek, Kitrinx and others */
static const uint8_t composite_palette[512 * 3] =
{
     0,  0,  0,   0,  0, 27,   1,  2, 61,   0,  0, 88,
     1,  4,123,   0,  0,149,   2,  5,184,   0,  2,211,
    28,  0,  4,  32,  4, 39,  29,  1, 65,  33,  6,100,
    29,  2,127,  34,  7,162,  30,  4,188,  34,  9,223,
    64,  6, 16,  60,  3, 43,  65,  8, 78,  61,  5,104,
    66, 10,139,  62,  6,166,  66, 11,200,  62,  8,227,
    92,  5, 20,  88,  2, 47,  93,  7, 82,  89,  4,108,
    94,  9,143,  90,  5,170,  94, 10,205,  90,  7,231,
   120,  4, 25, 125,  9, 59, 121,  6, 86, 125, 11,121,
   122,  8,147, 126, 13,182, 122,  9,209, 127, 14,243,
   156, 11, 37, 153,  8, 63, 157, 13, 98, 153, 10,125,
   158, 15,160, 154, 12,186, 158, 17,221, 155, 13,247,
   184, 10, 41, 181,  7, 68, 185, 12,102, 181,  9,129,
   186, 14,164, 182, 10,190, 186, 15,225, 183, 12,252,
   212,  9, 45, 217, 14, 80, 213, 11,106, 218, 16,141,
   214, 13,168, 218, 18,203, 214, 14,229, 219, 19,255,
     9, 37,  2,   5, 34, 29,   9, 39, 64,   6, 36, 90,
    10, 41,125,   6, 37,152,  11, 42,186,   7, 39,213,
    37, 36,  6,  33, 33, 33,  37, 38, 68,  34, 35, 94,
    38, 40,129,  34, 36,156,  39, 41,190,  35, 38,217,
    65, 35, 10,  69, 40, 45,  65, 37, 72,  70, 42,107,
    66, 39,133,  70, 44,168,  67, 40,194,  71, 45,229,
   101, 42, 23,  97, 39, 49, 102, 44, 84,  98, 41,111,
   102, 46,145,  98, 43,172, 103, 48,207,  99, 44,233,
   129, 41, 27, 125, 38, 53, 130, 43, 88, 126, 40,115,
   130, 45,150, 126, 42,176, 131, 47,211, 127, 43,237,
   157, 40, 31, 161, 45, 66, 158, 42, 92, 162, 47,127,
   158, 44,154, 163, 49,188, 159, 45,215, 163, 50,250,
   193, 47, 43, 189, 44, 70, 194, 49,105, 190, 46,131,
   194, 51,166, 191, 48,192, 195, 53,227, 191, 49,254,
   221, 46, 47, 217, 43, 74, 222, 48,109, 218, 45,135,
   222, 50,170, 219, 47,197, 223, 52,231, 219, 48,255,
     9, 66,  0,  14, 71, 31,  10, 68, 58,  14, 73, 92,
    10, 70,119,  15, 75,154,  11, 71,180,  16, 76,215,
    45, 73,  9,  42, 70, 35,  46, 75, 70,  42, 72, 97,
    47, 77,131,  43, 74,158,  39, 70,184,  44, 75,219,
    73, 72, 13,  70, 69, 39,  74, 74, 74,  70, 71,101,
    75, 76,135,  71, 73,162,  75, 78,197,  72, 74,223,
   101, 71, 17, 106, 76, 52, 102, 73, 78, 106, 78,113,
   103, 75,139, 107, 80,174, 103, 77,201, 108, 82,236,
   138, 78, 29, 134, 75, 56, 138, 80, 90, 134, 77,117,
   139, 82,152, 135, 79,178, 131, 75,205, 136, 80,240,
   166, 77, 33, 162, 74, 60, 166, 79, 95, 162, 76,121,
   167, 81,156, 163, 78,182, 168, 83,217, 164, 79,244,
   194, 76, 37, 198, 81, 72, 194, 78, 99, 199, 83,133,
   195, 80,160, 199, 85,195, 196, 82,221, 200, 87,255,
   230, 84, 50, 226, 80, 76, 230, 85,111, 227, 82,137,
   223, 79,164, 227, 84,199, 224, 81,225, 228, 86,255,
    18,103,  0,  14,100, 25,  18,105, 60,  15,102, 86,
    19,107,121,  15,104,148,  20,109,183,  16,105,209,
    46,102,  3,  50,107, 37,  46,104, 64,  51,109, 99,
    47,106,125,  52,111,160,  48,108,187,  52,113,221,
    74,101,  7,  78,106, 42,  74,103, 68,  79,108,103,
    75,105,129,  80,110,164,  76,107,191,  80,112,226,
   110,108, 19, 106,105, 46, 111,110, 80, 107,107,107,
   111,112,142, 108,109,168, 112,114,203, 108,110,230,
   138,107, 23, 142,112, 58, 139,109, 84, 143,114,119,
   139,111,146, 144,116,181, 140,113,207, 144,118,242,
   166,106, 27, 170,111, 62, 167,108, 89, 171,113,123,
   167,110,150, 172,115,185, 168,112,211, 172,117,246,
   202,114, 40, 198,110, 66, 203,115,101, 199,112,127,
   204,117,162, 200,114,189, 204,119,224, 200,116,250,
   230,112, 44, 235,117, 78, 231,114,105, 235,119,140,
   232,116,166, 236,121,201, 232,118,228, 237,123,255,
    18,132,  0,  23,137, 27,  19,134, 54,  23,139, 89,
    20,136,115,  24,141,150,  20,138,177,  25,143,211,
    55,139,  5,  51,136, 31,  55,141, 66,  51,138, 93,
    56,143,128,  52,140,154,  57,145,189,  53,141,215,
    83,138,  9,  87,143, 44,  83,140, 70,  88,145,105,
    84,142,132,  88,147,166,  85,144,193,  89,149,228,
   111,137, 13, 115,142, 48, 111,139, 74, 116,144,109,
   112,141,136, 116,146,171, 113,143,197, 117,148,232,
   147,145, 25, 143,141, 52, 147,146, 87, 144,143,113,
   148,148,148, 144,145,175, 149,150,209, 145,147,236,
   175,143, 29, 179,148, 64, 175,145, 91, 180,150,126,
   176,147,152, 181,152,187, 177,149,213, 181,154,248,
   203,142, 34, 207,147, 68, 203,144, 95, 208,149,130,
   204,146,156, 209,151,191, 205,148,218, 209,153,252,
   239,150, 46, 235,146, 72, 240,151,107, 236,148,134,
   240,153,169, 237,150,195, 241,155,230, 237,152,255,
    27,169,  0,  31,174, 30,  28,171, 56,  32,176, 91,
    28,173,118,  33,178,152,  29,175,179,  25,171,205,
    55,168,  0,  59,173, 34,  56,170, 60,  60,175, 95,
    56,172,122,  61,177,156,  57,174,183,  61,179,218,
    91,176, 11,  87,172, 38,  92,177, 73,  88,174, 99,
    93,179,134,  89,176,160,  93,181,195,  89,178,222,
   119,175, 15, 124,180, 50, 120,176, 77, 124,181,111,
   121,178,138, 117,175,165, 121,180,199, 117,177,226,
   147,173, 19, 152,178, 54, 148,175, 81, 152,180,116,
   149,177,142, 153,182,177, 149,179,203, 154,184,238,
   183,181, 32, 180,177, 58, 184,182, 93, 180,179,120,
   185,184,154, 181,181,181, 185,186,216, 182,183,242,
   211,180, 36, 216,185, 71, 212,181, 97, 217,186,132,
   213,183,158, 209,180,185, 213,185,220, 210,182,246,
   239,179, 40, 244,184, 75, 240,180,101, 245,185,136,
   241,182,163, 245,187,197, 241,184,224, 246,189,255,
    36,207,  0,  32,203, 24,  36,208, 58,  33,205, 85,
    37,210,120,  33,207,146,  38,212,181,  34,209,208,
    64,206,  1,  60,202, 28,  64,207, 63,  61,204, 89,
    65,209,124,  61,206,150,  66,211,185,  62,208,212,
    92,205,  5,  96,210, 40,  92,206, 67,  97,211,101,
    93,208,128,  97,213,163,  94,210,189,  98,215,224,
   128,212, 18, 124,208, 44, 129,213, 79, 125,210,105,
   129,215,140, 125,212,167, 130,217,202, 126,214,228,
   156,211, 22, 152,207, 48, 157,212, 83, 153,209,110,
   157,214,144, 153,211,171, 158,216,206, 154,213,232,
   184,210, 26, 188,215, 61, 185,211, 87, 189,216,122,
   185,213,148, 190,218,183, 186,215,210, 190,220,245,
   220,217, 38, 216,214, 65, 221,219, 99, 217,215,126,
   221,220,161, 218,217,187, 222,222,222, 218,219,249,
   248,216, 42, 244,213, 69, 249,218,103, 245,214,130,
   249,219,165, 246,216,191, 250,221,226, 246,218,253,
    36,236,  0,  41,241, 26,  37,237, 52,  41,242, 87,
    37,239,114,  42,244,149,  38,241,175,  43,246,210,
    72,243,  3,  69,240, 30,  73,245, 65,  69,241, 91,
    74,246,126,  70,243,153,  74,248,187,  71,245,214,
   100,242,  8,  97,238, 34, 101,243, 69,  97,240, 95,
   102,245,130,  98,242,157, 102,247,192,  99,244,218,
   128,241, 12, 133,246, 46, 129,242, 73, 133,247,108,
   130,244,134, 134,249,169, 130,246,196, 135,251,230,
   165,248, 24, 161,245, 50, 165,250, 85, 161,246,112,
   166,251,147, 162,248,173, 167,253,208, 163,250,235,
   193,247, 28, 189,244, 55, 193,249, 89, 189,245,116,
   194,250,151, 190,247,177, 195,252,212, 191,249,239,
   221,246, 32, 225,251, 67, 221,248, 93, 226,253,128,
   222,249,155, 226,254,190, 223,251,216, 227,255,251,
   255,253, 44, 253,250, 71, 255,255,106, 254,251,132,
   255,255,167, 254,253,194, 255,255,228, 255,255,255
};

static void RETRO_CALLCONV no_log(enum retro_log_level level, const char *fmt, ...)
{
}

void MDFN_DispMessage(const char *format, ...)
{
   struct retro_message msg;
   va_list ap;
   char str[1024];

   va_start(ap, format);
   vsnprintf(str, sizeof(str), format, ap);
   va_end(ap);

   msg.frames = 180;
   msg.msg    = str;

   environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
}

static void close_disc(void)
{
   cd_image_close(disc);
   disc = NULL;
}

static void unload_discs(void)
{
   close_disc();
   disc_list_clear();
   disc_index    = NO_DISC;
   disc_ejected  = false;
   initial_index = 0;
   initial_path[0] = '\0';
}

static cd_image_t *open_disc(unsigned index)
{
   cd_image_t *cd   = NULL;
   const char *path = disc_list_path(index);

   if (path && !(cd = cd_image_open(path, cdimagecache)))
      log_cb(RETRO_LOG_ERROR, "Error opening CD: %s\n", path);
   return cd;
}

static void log_tracks(void)
{
   int track;
   const TOC *toc = cd_image_toc(disc);

   log_cb(RETRO_LOG_DEBUG, "CD %u layout:\n", disc_index + 1);
   for (track = toc->first_track; track <= toc->last_track; track++)
      log_cb(RETRO_LOG_DEBUG, " Track %2d, LBA: %6d  %s\n", track,
            (int)toc->tracks[track].lba,
            (toc->tracks[track].control & 0x4) ? "DATA" : "AUDIO");
   log_cb(RETRO_LOG_DEBUG, " Leadout: %6d\n", (int)toc->tracks[100].lba);
}

/* Disc control interface */

static bool RETRO_CALLCONV disc_set_eject_state(bool ejected)
{
   if (!PCE_IsCD)
      return false;
   if (ejected != disc_ejected)
   {
      PCE_SetDisc(ejected, ejected ? NULL : disc);
      disc_ejected = ejected;
   }
   return true;
}

static bool RETRO_CALLCONV disc_get_eject_state(void)
{
   return disc_ejected;
}

static unsigned RETRO_CALLCONV disc_get_num_images(void)
{
   return disc_list_count();
}

static unsigned RETRO_CALLCONV disc_get_image_index(void)
{
   return disc_index < disc_list_count() ? disc_index : disc_list_count();
}

/* One that cannot be opened leaves the drive as it is */
static bool RETRO_CALLCONV disc_set_image_index(unsigned index)
{
   cd_image_t *cd = NULL;

   if (!disc_ejected)
      return false;

   if (index >= disc_list_count())
      index = NO_DISC;
   else if (index == disc_index && disc)
      return true;
   else if (!(cd = open_disc(index)))
      return false;

   close_disc();
   disc       = cd;
   disc_index = index;
   if (disc)
      log_tracks();
   return true;
}

static bool RETRO_CALLCONV disc_replace_image_index(unsigned index,
      const struct retro_game_info *info)
{
   if (!disc_ejected || index >= disc_list_count())
      return false;

   if (!info)
      disc_list_remove(index);
   else if (!info->path || rm3u_is_m3u(info->path)
         || !disc_list_replace(index, info->path))
      return false;

   if (index == disc_index)
   {
      /* This one is gone from the drive as well */
      close_disc();
      disc_index = NO_DISC;
      if (info)
         return disc_set_image_index(index);
   }
   else if (!info && disc_index != NO_DISC && index < disc_index)
      disc_index--;
   return true;
}

static bool RETRO_CALLCONV disc_add_image_index(void)
{
   return PCE_IsCD && disc_list_add();
}

static bool RETRO_CALLCONV disc_set_initial_image(unsigned index,
      const char *path)
{
   if (!path || !*path)
      return false;
   initial_index = index;
   strlcpy(initial_path, path, sizeof(initial_path));
   return true;
}

static bool RETRO_CALLCONV disc_get_image_path(unsigned index, char *s,
      size_t len)
{
   const char *path = disc_list_path(index);

   if (!path || !s || !len)
      return false;
   return strlcpy(s, path, len) < len;
}

static bool RETRO_CALLCONV disc_get_image_label(unsigned index, char *s,
      size_t len)
{
   return s && disc_list_label(index, s, len);
}

static void set_disc_control(retro_environment_t cb)
{
   unsigned version = 0;
   static const struct retro_disk_control_callback basic = {
      disc_set_eject_state,
      disc_get_eject_state,
      disc_get_image_index,
      disc_set_image_index,
      disc_get_num_images,
      disc_replace_image_index,
      disc_add_image_index
   };
   static const struct retro_disk_control_ext_callback ext = {
      disc_set_eject_state,
      disc_get_eject_state,
      disc_get_image_index,
      disc_set_image_index,
      disc_get_num_images,
      disc_replace_image_index,
      disc_add_image_index,
      disc_set_initial_image,
      disc_get_image_path,
      disc_get_image_label
   };

   if (cb(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &version)
         && version >= 1)
      cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, (void*)&ext);
   else
      cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, (void*)&basic);
}

static bool load_cd(const char *path)
{
   const char *initial;

   if (!path)
   {
      log_cb(RETRO_LOG_ERROR, "Error opening CD - invalid path\n");
      return false;
   }

   if (!disc_list_load(path))
   {
      log_cb(RETRO_LOG_ERROR, "Error opening CD: %s\n", path);
      unload_discs();
      return false;
   }

   /* The playlist may have changed since */
   initial    = disc_list_path(initial_index);
   disc_index = (initial && string_is_equal(initial_path, initial))
      ? initial_index : 0;

   if (!(disc = open_disc(disc_index)) && disc_index)
      disc    = open_disc(disc_index = 0);

   if (disc)
   {
      log_tracks();
      if (PCE_LoadCD(disc))
         return true;
      PCE_CloseGame();
   }

   unload_discs();
   return false;
}

/* data may be NULL, and is read from path then. */
static bool load_content(const char *path, const char *ext,
      const uint8_t *data, size_t size, bool persistent)
{
   struct MDFNFILE *file = NULL;

   if (     string_is_equal_noncase(ext, "cue")
         || string_is_equal_noncase(ext, "ccd")
         || string_is_equal_noncase(ext, "chd")
         || string_is_equal_noncase(ext, "toc")
         || string_is_equal_noncase(ext, "m3u"))
      return load_cd(path);

   if (!data)
   {
      if (!path)
      {
         log_cb(RETRO_LOG_ERROR, "Error loading content - invalid path\n");
         return false;
      }

      if (!(file = file_open(path)))
         return false;

      data = file->data;
      size = (size_t)file->size;
   }

   /* Takes over the file */
   if (!PCE_Load(data, size, file, persistent, ext))
   {
      PCE_CloseGame();
      return false;
   }

   return true;
}

/* NULL if the frontend does not have it */
static const char *get_option(const char *key)
{
   struct retro_variable var;

   var.key   = key;
   var.value = NULL;

   return environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) ? var.value : NULL;
}

/* These two leave the setting alone in that case. */
static void get_option_int(const char *key, int *setting)
{
   const char *value = get_option(key);

   if (value)
      *setting = atoi(value);
}

static bool get_option_is(const char *key, const char *which, bool otherwise)
{
   const char *value = get_option(key);

   return value ? string_is_equal(value, which) : otherwise;
}

/* The index of the value in a list that ends with NULL */
static void get_option_index(const char *key, const char *const *values,
      int *setting)
{
   int i;
   const char *value = get_option(key);

   for (i = 0; value && values[i]; i++)
      if (string_is_equal(value, values[i]))
         *setting = i;
}

static bool RETRO_CALLCONV update_option_visibility(void)
{
   static const char *const keys[] =
   {
      "pce_multitap",
      "pce_mouse_sensitivity",
      "pce_disable_softreset",
      "pce_up_down_allowed",
      "pce_Turbo_Delay",
      "pce_Turbo_Toggling",
      "pce_turbo_toggle_hotkey",
      "pce_p0_turbo_I_enable",
      "pce_p0_turbo_II_enable",
      "pce_p1_turbo_I_enable",
      "pce_p1_turbo_II_enable",
      "pce_p2_turbo_I_enable",
      "pce_p2_turbo_II_enable",
      "pce_p3_turbo_I_enable",
      "pce_p3_turbo_II_enable",
      "pce_p4_turbo_I_enable",
      "pce_p4_turbo_II_enable",
      "pce_default_joypad_type_p1",
      "pce_default_joypad_type_p2",
      "pce_default_joypad_type_p3",
      "pce_default_joypad_type_p4",
      "pce_default_joypad_type_p5"
   };

   size_t i;
   struct retro_core_option_display display;
   const bool show = get_option_is("pce_show_advanced_input_settings",
         "enabled", show_advanced_input_settings);

   if (supports_option_categories || show == show_advanced_input_settings)
      return false;

   show_advanced_input_settings = show;
   display.visible              = show;

   for (i = 0; i < ARRAY_SIZE(keys); i++)
   {
      display.key = keys[i];
      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
   }

   return true;
}

/* III and IV are I and II with turbo */
static void set_turbo_buttons(bool on)
{
   unsigned i;

   for (i = 0; i < MAX_PLAYERS; i++)
   {
      turbo_enable[i][PAD_III] = on;
      turbo_enable[i][PAD_IV]  = on;
   }
}

/* What only counts when a game is loaded */
static void check_load_variables(void)
{
   static const char *const revisions[] = { "HuC6280", "HuC6280A", "auto", NULL };
   static const char *const cards[]     =
   {
      "System Card 3", "System Card 2", "System Card 1", "Games Express",
      "System Card 3 US", "System Card 2 US", "HLE", NULL
   };
   static const char *const files[]     =
   {
      "syscard3.pce", "syscard2.pce", "syscard1.pce", "gexpress.pce",
      "syscard3u.pce", "syscard2u.pce", ""
   };

   unsigned i;
   int card = -1;

   setting_pce_sound_resample = get_option_is("pce_sound_rate", "44100",
         false);
   cdimagecache           = get_option_is("pce_cdimagecache", "enabled", false);
   setting_pce_arcadecard = get_option_is("pce_arcadecard", "enabled",
         setting_pce_arcadecard != 0);
   get_option_index("pce_psgrevision", revisions, &setting_pce_psgrevision);

   get_option_index("pce_cdbios", cards, &card);
   if (card >= 0)
      setting_pce_cdbios  = files[card];

   for (i = 0; i < MAX_PLAYERS; i++)
   {
      const char *value;
      char key[]           = "pce_default_joypad_type_p1";

      key[sizeof(key) - 2] = (char)('1' + i);

      if ((value = get_option(key)))
      {
         if (string_is_equal(value, "2 Buttons"))
            avpad6_enable[i] = 0;
         else if (string_is_equal(value, "6 Buttons"))
            avpad6_enable[i] = PAD_6_BUTTONS;
      }
   }
}

static void RETRO_CALLCONV audio_buffer_status(bool active,
      unsigned occupancy, bool underrun_likely)
{
   audio_buffer_active    = active;
   audio_buffer_occupancy = occupancy;
   audio_buffer_underrun  = underrun_likely;
}

/* Skipping needs to know of an underrun before it is there, and so some more
 * latency. */
static void set_frameskip(int mode)
{
   struct retro_audio_buffer_status_callback status;

   if (mode == frameskip)
      return;

   frameskip              = mode;
   frames_skipped         = 0;
   audio_latency          = 0;
   audio_latency_changed  = true;
   audio_buffer_active    = false;
   status.callback        = audio_buffer_status;

   if (mode == FRAMESKIP_OFF)
      environ_cb(RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK, NULL);
   else if (environ_cb(RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK,
            &status))
      audio_latency       = 128;        /* 6 frames, in steps of 32 */
   else if (log_cb)
      log_cb(RETRO_LOG_WARN, "The frontend does not tell how full its audio"
            " buffer is. No frames are skipped.\n");
}

static bool skip_this_frame(void)
{
   /* There has to be a picture to repeat. */
   if (     audio_buffer_active && video_frames
         && frames_skipped < FRAMESKIP_MAX
         && ((frameskip == FRAMESKIP_AUTO) ? audio_buffer_underrun
            : (frameskip == FRAMESKIP_MANUAL)
            && audio_buffer_occupancy < (unsigned)frameskip_threshold))
   {
      frames_skipped++;
      return true;
   }

   frames_skipped = 0;
   return false;
}

static void check_variables(void)
{
   static const char *const skips[]    = { "disabled", "auto", "manual", NULL };
   static const char *const aspects[]  = { "auto", "6:5", "4:3", "uncorrected", NULL };
   static const char *const scalings[] = { "auto", "lores", "hires", NULL };
   static const char *const turbos[]   = { "disabled", "toggle", "always", NULL };

   unsigned i;
   const char *value;
   int cdspeed = (int)setting_pce_cdspeed;
   int skip    = frameskip;

   get_option_int("pce_ocmultiplier", &setting_pce_overclocked);
   get_option_int("pce_initial_scanline", &setting_pce_initial_scanline);
   get_option_int("pce_last_scanline", &setting_pce_last_scanline);
   get_option_int("pce_cddavolume", &setting_pce_cddavolume);
   get_option_int("pce_adpcmvolume", &setting_pce_adpcmvolume);
   get_option_int("pce_cdpsgvolume", &setting_pce_cdpsgvolume);
   get_option_int("pce_resamp_quality", &setting_pce_resamp_quality);
   get_option_int("pce_cdspeed", &cdspeed);
   setting_pce_cdspeed        = cdspeed;

   setting_pce_nospritelimit  = get_option_is("pce_nospritelimit", "enabled",
         setting_pce_nospritelimit != 0);
   setting_pce_adpcmextraprec = get_option_is("pce_adpcmextraprec", "12-bit",
         setting_pce_adpcmextraprec != 0);
   setting_pce_cdignoreerrors = get_option_is("pce_cdignoreerrors", "enabled",
         setting_pce_cdignoreerrors != 0);
   setting_pce_multitap       = get_option_is("pce_multitap", "enabled",
         setting_pce_multitap != 0);
   use_palette                = get_option_is("pce_palette", "Composite",
         use_palette);

   get_option_index("pce_aspect_ratio", aspects, &aspect_ratio);
   get_option_index("pce_scaling", scalings, &setting_pce_scaling);

   get_option_index("pce_frameskip", skips, &skip);
   get_option_int("pce_frameskip_threshold", &frameskip_threshold);
   set_frameskip(skip);

   for (i = 0; i < ARRAY_SIZE(setting_pce_channel_volume); i++)
   {
      char key[] = "pce_sound_channel_0_volume";

      key[18]    = (char)('0' + i);
      get_option_int(key, &setting_pce_channel_volume[i]);
   }

   if ((value = get_option("pce_h_overscan")))
   {
      setting_pce_h_overscan      = !string_is_equal(value, "disabled");
      setting_pce_crop_h_overscan = string_is_equal(value, "auto");
   }

   if ((value = get_option("pce_max_width_352")))
      setting_pce_max_width_352   = atoi(value);        /* 0 if disabled */

   /* It is the number of passes, or disabled. */
   get_option_int("pce_hires_blend", &blur_passes);

   if (get_option("pce_Turbo_Toggling"))
   {
      get_option_index("pce_Turbo_Toggling", turbos, &turbo_mode);
      set_turbo_buttons(turbo_mode == TURBO_ALWAYS);
   }

   if ((value = get_option("pce_Turbo_Delay")))
   {
      if (string_is_equal(value, "Fast"))
         turbo_delay = 3;
      else if (string_is_equal(value, "Medium"))
         turbo_delay = 8;
      else if (string_is_equal(value, "Slow"))
         turbo_delay = 15;
      else
         turbo_delay = atoi(value);
   }

   turbo_toggle_alt  = get_option_is("pce_turbo_toggle_hotkey", "enabled",
         turbo_toggle_alt);

   for (i = 0; i < MAX_PLAYERS; i++)
   {
      char key_1[] = "pce_p0_turbo_I_enable";
      char key_2[] = "pce_p0_turbo_II_enable";

      key_1[5]     = (char)('0' + i);
      key_2[5]     = (char)('0' + i);

      turbo_enable[i][PAD_I]  = get_option_is(key_1, "enabled",
            turbo_enable[i][PAD_I]);
      turbo_enable[i][PAD_II] = get_option_is(key_2, "enabled",
            turbo_enable[i][PAD_II]);
   }

   if ((value = get_option("pce_mouse_sensitivity")))
      mouse_sensitivity = (int)(atof(value) * 8 + 0.5);

   disable_softreset = get_option_is("pce_disable_softreset", "enabled",
         disable_softreset);
   up_down_allowed   = get_option_is("pce_up_down_allowed", "enabled",
         up_down_allowed);

   update_option_visibility();
}

/* RAM by its physical address, as achievements refer to it */
static void set_memory_map(void)
{
   struct retro_memory_descriptor descs[5];
   struct retro_memory_map map;
   unsigned i      = 0;
   size_t battery  = 0;
   uint8_t *save   = HuC_GetBatteryRAM(&battery);

   memset(descs, 0, sizeof(descs));

   descs[i].flags  = RETRO_MEMDESC_SYSTEM_RAM;
   descs[i].ptr    = BaseRAM;
   descs[i].start  = 0x1F0000;
   descs[i++].len  = PCE_IsSGX() ? 0x8000 : 0x2000;

   if (CDRAM)
   {
      descs[i].flags = RETRO_MEMDESC_SYSTEM_RAM;
      descs[i].ptr   = CDRAM;
      descs[i].start = 0x100000;
      descs[i++].len = 0x10000;
   }

   if (SysCardRAM)
   {
      descs[i].flags = RETRO_MEMDESC_SYSTEM_RAM;
      descs[i].ptr   = SysCardRAM;
      descs[i].start = 0x0D0000;
      descs[i++].len = 0x30000;
   }

   if (save == SaveRAM)
   {
      descs[i].flags = RETRO_MEMDESC_SAVE_RAM;
      descs[i].ptr   = SaveRAM;
      descs[i].start = 0x1EE000;
      descs[i++].len = battery;
   }

   map.descriptors     = descs;
   map.num_descriptors = i;
   environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
}

static uint16_t read_pad(unsigned port)
{
   /* From the buttons of the PC Engine to those of the RetroPad */
   static const uint8_t map[MAX_BUTTONS] =
   {
      RETRO_DEVICE_ID_JOYPAD_A,         /* I */
      RETRO_DEVICE_ID_JOYPAD_B,         /* II */
      RETRO_DEVICE_ID_JOYPAD_SELECT,
      RETRO_DEVICE_ID_JOYPAD_START,     /* Run */
      RETRO_DEVICE_ID_JOYPAD_UP,
      RETRO_DEVICE_ID_JOYPAD_RIGHT,
      RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_LEFT,
      RETRO_DEVICE_ID_JOYPAD_Y,         /* III */
      RETRO_DEVICE_ID_JOYPAD_X,         /* IV */
      RETRO_DEVICE_ID_JOYPAD_L,         /* V */
      RETRO_DEVICE_ID_JOYPAD_R,         /* VI */
      RETRO_DEVICE_ID_JOYPAD_L2,        /* To switch to 6 buttons and back */
      RETRO_DEVICE_ID_JOYPAD_L3,
      RETRO_DEVICE_ID_JOYPAD_R3
   };

   unsigned i;
   uint16_t held             = 0;
   uint16_t ret              = 0;
   /* The buttons that toggle the turbo of II and I */
   const unsigned toggle_ii  = turbo_toggle_alt ? 13 : PAD_III;
   const unsigned toggle_i   = turbo_toggle_alt ? 14 : PAD_IV;

   if (supports_bitmasks)
      held = (uint16_t)input_state_cb(port, RETRO_DEVICE_JOYPAD, 0,
            RETRO_DEVICE_ID_JOYPAD_MASK);
   else
   {
      for (i = 0; i <= RETRO_DEVICE_ID_JOYPAD_R3; i++)
         if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, i))
            held |= 1 << i;
   }

   for (i = 0; i < MAX_BUTTONS; i++)
   {
      const bool down = (held >> map[i]) & 1;

      if (turbo_enable[port][i])
      {
         if (++turbo_counter[port][i] > turbo_delay)
         {
            unsigned which         = i;

            turbo_counter[port][i] = 0;

            if (turbo_mode == TURBO_ALWAYS && !avpad6_enable[port])
            {
               if (i == PAD_III)
                  which = PAD_II;
               else if (i == PAD_IV)
                  which = PAD_I;
            }

            if (down)
               ret |= 1 << which;
         }
      }
      else if ((i == toggle_i || i == toggle_ii) && turbo_mode == TURBO_TOGGLE
            && !avpad6_enable[port])
      {
         if (down && !turbo_toggle_down[port][i])
         {
            bool *turbo = &turbo_enable[port][(i == toggle_i) ? PAD_I : PAD_II];

            *turbo      = !*turbo;
            MDFN_DispMessage("Pad %u Button %s Turbo %s", port + 1,
                  (i == toggle_i) ? "I" : "II", *turbo ? "ON" : "OFF");
         }
         turbo_toggle_down[port][i] = down;
      }
      else if (i == PAD_MODE)
      {
         if (down && !avpad6_toggle_down[port])
         {
            avpad6_enable[port] ^= PAD_6_BUTTONS;
            MDFN_DispMessage("Pad %u %s", port + 1,
                  avpad6_enable[port] ? "6-buttons" : "2-buttons");
            set_turbo_buttons(!avpad6_enable[port] && turbo_mode == TURBO_ALWAYS);
         }
         avpad6_toggle_down[port] = down;
         ret |= avpad6_enable[port];
      }
      else if (down)
         ret |= 1 << i;
   }

   if (disable_softreset && (ret & PAD_RESET) == PAD_RESET)
      ret &= ~PAD_RESET;

   if (!up_down_allowed)
   {
      if ((ret & PAD_UP_DOWN) == PAD_UP_DOWN)
         ret &= ~PAD_UP_DOWN;
      if ((ret & PAD_SIDEWAYS) == PAD_SIDEWAYS)
         ret &= ~PAD_SIDEWAYS;
   }

   return ret;
}

/* In 8ths of a step */
static int mouse_step(int moved)
{
   const int step = moved * mouse_sensitivity;

   return (step > 32767) ? 32767 : (step < -32768) ? -32768 : step;
}

static void read_mouse(unsigned port, uint8_t *out)
{
   const int x     = input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
   const int y     = input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
   uint8_t buttons = 0;

   MDFN_en16lsb(out, mouse_step(x));
   MDFN_en16lsb(out + 2, mouse_step(y));

   if (input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT))
      buttons |= 1 << 0;
   if (input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT))
      buttons |= 1 << 1;
   if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT))
      buttons |= 1 << 2;
   if (     input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START)
         || input_state_cb(port, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_MIDDLE))
      buttons |= 1 << 3;

   out[4] = buttons;
}

static void update_input(void)
{
   unsigned i;

   for (i = 0; i < MAX_PLAYERS; i++)
   {
      if (input_type[i] == RETRO_DEVICE_JOYPAD)
         MDFN_en16lsb(input_buf[i], read_pad(i));
      else if (input_type[i] == RETRO_DEVICE_MOUSE)
         read_mouse(i, input_buf[i]);
   }
}

static void update_leds(void)
{
   static unsigned shown[LED_COUNT];
   int i;

   for (i = 0; i < LED_COUNT; i++)
   {
      if (shown[i] != pce_led_state[i])
      {
         shown[i] = pce_led_state[i];
         led_state_cb(i, shown[i]);
      }
   }
}

static float get_aspect_ratio(unsigned width, unsigned height)
{
   const float ratio = (float)width / (float)height;

   if (aspect_ratio == ASPECT_AUTO)
   {
      /* The dot clocks, and that of the square pixels of NTSC, interlaced */
      static const double clocks[5] =
      {
         5369317.5, 7159090.0, 10738635.0, 10738635.0, 21477270.0
      };

      return (float)(ratio * (135.0 / 11.0 * 1000000.0 / 2.0)
            / clocks[vce_resolution.max_rate]);
   }

   if (aspect_ratio == ASPECT_6_5)
      return 6.0f / 5.0f;

   if (aspect_ratio == ASPECT_UNCORRECTED)
   {
      if (vce_resolution.max_rate != 4)
         return ratio;
      if (vce_resolution.res_512)
         return ratio / 2.0f;
      if (vce_resolution.res_352)
         return ratio / 3.0f;
      return ratio / 4.0f;
   }

   return 4.0f / 3.0f;
}

static void update_geometry(void)
{
   struct retro_system_av_info info;

   retro_get_system_av_info(&info);
   info.geometry.base_width   = video_width;
   info.geometry.base_height  = video_height;
   info.geometry.aspect_ratio = get_aspect_ratio(video_width, video_height);

   environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info);
}

/* Every pixel but the first takes in its left neighbour. Right to left, that
 * needs no copy of the line, and so does taking several at a time. Averages are
 * rounded up or down, in turns, as always down would darken the picture. */
static void blur_line(bpp_t *line, int width, int up)
{
   /* The lowest bit of each channel is dropped before the shift, so that it does
    * not reach the channel below. */
#if defined(WANT_32BPP)
   const uint32_t keep = 0xFEFEFEFEU;
#elif defined(FRONTEND_SUPPORTS_RGB565)
   const uint32_t keep = 0xF7DEF7DEU;
#else
   const uint32_t keep = 0x7BDE7BDEU;
#endif
   enum { STEP = sizeof(uint64_t) / sizeof(bpp_t) };
   const uint64_t mask = ((uint64_t)keep << 32) | keep;
   int x               = (width & ~1) - 1;      /* One past the last */

#define AVERAGE(a, b, mask) (up \
      ? ((a) | (b)) - ((((a) ^ (b)) & (mask)) >> 1) \
      : ((a) & (b)) + ((((a) ^ (b)) & (mask)) >> 1))

   for (; x > STEP; x -= STEP)
   {
      uint64_t a, b;

      memcpy(&a, &line[x - STEP - 1], sizeof(a));
      memcpy(&b, &line[x - STEP], sizeof(b));
      b = AVERAGE(a, b, mask);
      memcpy(&line[x - STEP], &b, sizeof(b));
   }

   for (x--; x > 0; x--)
      line[x] = (bpp_t)AVERAGE(line[x - 1], line[x], (bpp_t)keep);

#undef AVERAGE
}

void retro_run(void)
{
   static int16_t sound_buf[0x10000];

   EmulateSpecStruct spec;
   bpp_t *fb;
   bool updated           = false;
   bool resized           = false;
   bool repeat            = false;
   int av_enable          = 0;
   const uint8_t *palette = use_palette ? composite_palette : NULL;

   input_poll_cb();
   update_input();

   memset(&spec, 0, sizeof(spec));

   spec.surface                 = surf;
   spec.VideoFormatChanged      = !palette_valid || palette != current_palette;
   spec.CustomPalette           = palette;
   spec.CustomPaletteNumEntries = palette ? 512 : 0;
   current_palette              = palette;
   palette_valid                = true;

   /* What the frontend throws away, as it does with run-ahead, is not made */
   if (!environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av_enable))
      av_enable                 = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO;

   if (audio_latency_changed)
   {
      environ_cb(RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY, &audio_latency);
      audio_latency_changed     = false;
   }

   spec.skip                    = !(av_enable & RETRO_AV_ENABLE_VIDEO);
   if (frameskip && !spec.skip)
      repeat                    = skip_this_frame();
   spec.skip                    = spec.skip || repeat;
   spec.SoundBuf                = (av_enable & RETRO_AV_ENABLE_AUDIO)
      ? sound_buf : NULL;
   spec.SoundBufMaxSize         = sizeof(sound_buf) / sizeof(sound_buf[0]) / 2;

   Emulate(&spec);

   if (led_state_cb)
      update_leds();

   resized      = video_width != (unsigned)spec.DisplayRect.w
      || video_height != (unsigned)spec.DisplayRect.h;
   video_width  = spec.DisplayRect.w;
   video_height = spec.DisplayRect.h;

   fb           = surf->pixels + spec.DisplayRect.x
      + surf->pitch * spec.DisplayRect.y;

   if (!spec.skip && vce_resolution.max_rate == 4)
   {
      unsigned y;
      int i;

      for (y = 0; y < video_height; y++)
         for (i = 0; i < blur_passes; i++)
            blur_line(fb + y * FB_PITCH, video_width, i & 1);
   }

   video_cb(repeat ? NULL : fb, video_width, video_height,
         FB_PITCH * sizeof(bpp_t));
   if (spec.SoundBufSize)
      audio_batch_cb(spec.SoundBuf, spec.SoundBufSize);

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
   {
      check_variables();
      SettingsChanged();
      resized = true;
   }

   if (resized)
      update_geometry();

   video_frames++;
   audio_frames += spec.SoundBufSize;
}

static bool init_surface(void)
{
   /* Kept until retro_deinit, so a second load reuses it */
   if (surf)
      return true;

   if (!(surf = (MDFN_Surface*)calloc(1, sizeof(*surf))))
      return false;

   if (!(surf->pixels = (bpp_t*)calloc(FB_PITCH * FB_HEIGHT, sizeof(bpp_t))))
   {
      free(surf);
      surf = NULL;
      return false;
   }

   surf->width  = FB_WIDTH;
   surf->height = FB_HEIGHT;
   surf->pitch  = FB_PITCH;
   return true;
}

static void set_input_descriptors(void)
{
#define PAD(port) \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "D-Pad Left" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "D-Pad Up" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "D-Pad Down" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "D-Pad Right" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "II" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "I" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "IV" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "III" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "V" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "VI" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Mode Switch" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" }, \
   { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Run" }

   static const struct retro_input_descriptor desc[] =
   {
      PAD(0),
      PAD(1),
      PAD(2),
      PAD(3),
      PAD(4),
      { 0, 0, 0, 0, NULL }
   };

   environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*)desc);

#undef PAD
}

/* Has to hold from the first call to the last, so it is the most that the
 * state can come to, and the rest of a smaller one is zero. */
static size_t measure_state(void)
{
   /* Plugging in other controllers */
   const size_t ports = MAX_PLAYERS * 256;
   StateMem st;

   memset(&st, 0, sizeof(st));
   if (!MDFNSS_SaveSM(&st))
      return 0;
   return st.len + HuC_StateGrowth() + ports;
}

size_t retro_serialize_size(void)
{
   return state_size;
}

/* A state that only ever comes back here, and soon */
static bool is_fast_state(void)
{
   int av_enable = 0;
   return environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av_enable)
      && (av_enable & RETRO_AV_ENABLE_FAST_SAVESTATES);
}

static bool is_same_instance(void)
{
   int context = RETRO_SAVESTATE_CONTEXT_NORMAL;
   return environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context)
      && context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
}

bool retro_serialize(void *data, size_t size)
{
   StateMem st;
   const bool fast   = is_fast_state();

   st.data           = (uint8_t*)data;
   st.loc            = 0;
   st.len            = 0;
   st.capacity       = size;
   st.same_instance  = fast && is_same_instance();

   if (!MDFNSS_SaveSM(&st))
      return false;

   if (st.len > size)
   {
      if (log_cb)
         log_cb(RETRO_LOG_WARN, "Save state size has increased\n");
      return false;
   }

   /* It may be compared to others */
   if (!fast)
      memset((uint8_t*)data + st.len, 0, size - st.len);

   return true;
}

bool retro_unserialize(const void *data, size_t size)
{
   StateMem st;

   st.data           = (uint8_t*)data;
   st.loc            = 0;
   st.len            = size;
   st.capacity       = 0;
   st.same_instance  = is_fast_state() && is_same_instance();

   return MDFNSS_LoadSM(&st);
}

bool retro_load_game(const struct retro_game_info *info)
{
   const struct retro_game_info_ext *info_ext = NULL;
   const uint8_t *data                        = NULL;
   const char *path                           = NULL;
   const char *ext                            = NULL;
   size_t size                                = 0;
   bool persistent                            = false;

   if (failed_init)
      return false;

   if (environ_cb(RETRO_ENVIRONMENT_GET_GAME_INFO_EXT, &info_ext) && info_ext)
   {
      data       = (const uint8_t*)info_ext->data;
      size       = info_ext->size;
      persistent = info_ext->persistent_data;
      path       = info_ext->full_path;
      ext        = info_ext->ext;
   }
   else
   {
      if (!info || !info->path)
         return false;

      path       = info->path;
      if ((ext = strrchr(path, '.')))
         ext++;
   }

   set_input_descriptors();

   /* The frontend has to be told for each game. */
   frameskip             = FRAMESKIP_OFF;
   audio_latency_changed = false;

   check_load_variables();
   check_variables();

   if (!init_surface()
         || !load_content(path, ext ? ext : "", data, size, persistent))
      return false;

   set_memory_map();
   state_size               = measure_state();

   pce_led_state[LED_POWER] = 1;
   palette_valid            = false;

   return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info,
      size_t count)
{
   return false;
}

void retro_unload_game(void)
{
   cheats_clear();
   PCE_CloseGame();
   unload_discs();
}

void retro_reset(void)
{
   PCE_Power();
}

void retro_init(void)
{
   unsigned i;
   struct retro_log_callback log;
   unsigned level  = 5;
   bool yes        = true;
   const char *dir = NULL;
#if defined(WANT_32BPP)
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
#elif defined(FRONTEND_SUPPORTS_RGB565)
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_RGB565;
#else
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_0RGB1555;
#endif

   log_cb          = no_log;
   if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log) && log.log)
      log_cb       = log.log;

   if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir)
   {
      size_t last;

      strlcpy(retro_base_directory, dir, sizeof(retro_base_directory));

      /* Slashes at the end break Windows */
      for (last = strlen(retro_base_directory); last && (
               retro_base_directory[last - 1] == '/'
            || retro_base_directory[last - 1] == '\\'); last--)
         retro_base_directory[last - 1] = '\0';
   }
   else
   {
      log_cb(RETRO_LOG_ERROR, "System directory is not defined.\n");
      failed_init  = true;
   }

   if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format))
   {
      log_cb(RETRO_LOG_ERROR, "The pixel format is not supported by the frontend.\n");
      failed_init  = true;
   }

   environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &yes);
   environ_cb(RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL, &level);
   set_disc_control(environ_cb);

   for (i = 0; i < MAX_PLAYERS; i++)
      retro_set_controller_port_device(i, RETRO_DEVICE_JOYPAD);

   supports_bitmasks = environ_cb(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, NULL);
}

void retro_deinit(void)
{
   if (surf)
   {
      free(surf->pixels);
      free(surf);
      surf = NULL;
   }

   if (log_cb && video_frames && audio_frames)
   {
      log_cb(RETRO_LOG_DEBUG, "[%s]: Samples / Frame: %.5f\n",
            CORE_NAME, (double)audio_frames / video_frames);
      log_cb(RETRO_LOG_DEBUG, "[%s]: Estimated FPS: %.5f\n",
            CORE_NAME, video_frames * PCE_SOUND_RATE / audio_frames);
   }

   supports_option_categories = false;
   supports_bitmasks          = false;
   failed_init                = false;
   video_width                = 0;
   video_height               = 0;
   video_frames               = 0;
   audio_frames               = 0;

   memset(input_buf, 0, sizeof(input_buf));
   memset(avpad6_enable, 0, sizeof(avpad6_enable));
   memset(avpad6_toggle_down, 0, sizeof(avpad6_toggle_down));
   memset(turbo_enable, 0, sizeof(turbo_enable));
   memset(turbo_counter, 0, sizeof(turbo_counter));
   memset(turbo_toggle_down, 0, sizeof(turbo_toggle_down));
}

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = CORE_NAME;
   info->library_version  = CORE_VERSION GIT_VERSION;
   info->valid_extensions = CORE_EXTENSIONS;
   info->need_fullpath    = true;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->timing.fps            = CORE_FPS;
   info->timing.sample_rate    = PCE_SOUND_RATE;
   info->geometry.base_width   = 256;
   info->geometry.base_height  = 224;
   info->geometry.max_width    = FB_WIDTH;
   info->geometry.max_height   = FB_HEIGHT;
   info->geometry.aspect_ratio = 6.0f / 5.0f;
}

unsigned retro_get_region(void)
{
   return RETRO_REGION_NTSC;
}

unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
   const char *type = "gamepad";

   if (port >= MAX_PLAYERS)
      return;

   device &= RETRO_DEVICE_MASK;
   if (device == RETRO_DEVICE_NONE)
      type   = "none";
   else if (device == RETRO_DEVICE_MOUSE)
      type   = "mouse";
   else
      device = RETRO_DEVICE_JOYPAD;

   input_type[port] = device;
   memset(input_buf[port], 0, sizeof(input_buf[port]));
   PCEINPUT_SetInput(port, type, input_buf[port]);
}

void retro_set_environment(retro_environment_t cb)
{
   static const struct retro_controller_description pads[] =
   {
      { "PCE Joypad", RETRO_DEVICE_JOYPAD },
      { "PCE Mouse",  RETRO_DEVICE_MOUSE }
   };

   static const struct retro_controller_info ports[] =
   {
      { pads, 2 },
      { pads, 2 },
      { pads, 2 },
      { pads, 2 },
      { pads, 2 },
      { NULL, 0 }
   };

   /* HuCards can be lent by the frontend */
   static const struct retro_system_content_info_override overrides[] =
   {
      { "pce|sgx", false, true },
      { NULL, false, false }
   };

   struct retro_vfs_interface_info vfs;
   struct retro_led_interface led;
   bool option_categories = false;

   environ_cb = cb;

   libretro_set_core_options(environ_cb, &option_categories);
   supports_option_categories |= option_categories;

   if (supports_option_categories)
   {
      struct retro_core_option_display display;

      display.visible = false;
      display.key     = "pce_show_advanced_input_settings";
      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
   }
   else
   {
      struct retro_core_options_update_display_callback update;

      update.callback = update_option_visibility;
      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK,
            &update);
   }

   environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports);
   environ_cb(RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE, (void*)overrides);

   vfs.required_interface_version = 2;
   vfs.iface                      = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs))
      filestream_vfs_init(&vfs);

   if (environ_cb(RETRO_ENVIRONMENT_GET_LED_INTERFACE, &led) && led.set_led_state)
      led_state_cb = led.set_led_state;
}

void retro_set_audio_sample(retro_audio_sample_t cb)
{
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
   audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb)
{
   input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb)
{
   input_state_cb = cb;
}

void retro_set_video_refresh(retro_video_refresh_t cb)
{
   video_cb = cb;
}

void *retro_get_memory_data(unsigned type)
{
   size_t size;

   switch (type)
   {
      case RETRO_MEMORY_SAVE_RAM:
         return HuC_GetBatteryRAM(&size);

      case RETRO_MEMORY_SYSTEM_RAM:
         return BaseRAM;
   }

   return NULL;
}

size_t retro_get_memory_size(unsigned type)
{
   size_t size = 0;

   switch (type)
   {
      case RETRO_MEMORY_SAVE_RAM:
         HuC_GetBatteryRAM(&size);
         break;

      case RETRO_MEMORY_SYSTEM_RAM:
         size = sizeof(BaseRAM) - 8192;
         break;
   }

   return size;
}

void retro_cheat_reset(void)
{
   cheats_clear();
   PCE_CheatsChanged();
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   /* Entries without a code are common */
   if (!enabled || (code && !*code))
      code = NULL;

   if (!cheats_set(index, code))
      log_cb(RETRO_LOG_WARN, "Cheat %u is not understood: %s\n", index, code);

   PCE_CheatsChanged();
}
