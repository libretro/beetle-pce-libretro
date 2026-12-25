#include <stdarg.h>

#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <formats/rm3u.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <encodings/crc32.h>
#include <libretro.h>
#include "libretro_core_options.h"
#include <math.h>

#include "mednafen/mednafen.h"
#include "mednafen/git.h"
#include "mednafen/general.h"

#include "mednafen/pce/pce.h"
#include "mednafen/pce/pcecd.h"
#include "mednafen/pce/input.h"
#include "mednafen/pce/huc.h"
#include "mednafen/pce/vce.h"
#include "mednafen/pce/cheats.h"
#include "mednafen/cdrom/cdromif.h"
#include "mednafen/cdrom/CDUtility.h"
#include "mednafen/cdrom/disc_list.h"

#ifdef _MSC_VER
#include "mednafen/msvc_compat.h"
#endif

#define MEDNAFEN_CORE_NAME_MODULE "pce"
#define MEDNAFEN_CORE_NAME "Beetle PCE"
#define MEDNAFEN_CORE_VERSION "v1.29.0"
#define MEDNAFEN_CORE_EXTENSIONS "pce|sgx|cue|ccd|chd|toc|m3u"
#define MEDNAFEN_CORE_TIMING_FPS 7159090.90909090 / 455.0 / 263.0
#define MEDNAFEN_CORE_GEOMETRY_BASE_W 256
#define MEDNAFEN_CORE_GEOMETRY_BASE_H 224
#define MEDNAFEN_CORE_GEOMETRY_MAX_W 2048
#define MEDNAFEN_CORE_GEOMETRY_MAX_H 264
#define MEDNAFEN_CORE_GEOMETRY_ASPECT_RATIO 6.0 / 5.0
#define FB_WIDTH 2048
#define FB_HEIGHT 264

static bool cdimagecache = false;
static bool show_advanced_input_settings = true;
static bool use_palette = false;
static bool palette_valid = false; /* current_palette is what the core uses */
static const uint8_t *current_palette = NULL;

static int hires_blend = 0;
static int blur_passes = 1;
static int aspect_ratio = 0;

static unsigned video_width = 0;
static unsigned video_height = 0;

/* Composite palette 2020/09/14
 * authors: Dshadoff, Turboxray, Furrtek, Kitrinx and others
 */
static const uint8_t composite_palette[] = {
	0, 0, 0, 
	0, 0, 27, 
	1, 2, 61, 
	0, 0, 88, 
	1, 4, 123, 
	0, 0, 149, 
	2, 5, 184, 
	0, 2, 211, 
	28, 0, 4, 
	32, 4, 39, 
	29, 1, 65, 
	33, 6, 100, 
	29, 2, 127, 
	34, 7, 162, 
	30, 4, 188, 
	34, 9, 223, 
	64, 6, 16, 
	60, 3, 43, 
	65, 8, 78, 
	61, 5, 104, 
	66, 10, 139, 
	62, 6, 166, 
	66, 11, 200, 
	62, 8, 227, 
	92, 5, 20, 
	88, 2, 47, 
	93, 7, 82, 
	89, 4, 108, 
	94, 9, 143, 
	90, 5, 170, 
	94, 10, 205, 
	90, 7, 231, 
	120, 4, 25, 
	125, 9, 59, 
	121, 6, 86, 
	125, 11, 121, 
	122, 8, 147, 
	126, 13, 182, 
	122, 9, 209, 
	127, 14, 243, 
	156, 11, 37, 
	153, 8, 63, 
	157, 13, 98, 
	153, 10, 125, 
	158, 15, 160, 
	154, 12, 186, 
	158, 17, 221, 
	155, 13, 247, 
	184, 10, 41, 
	181, 7, 68, 
	185, 12, 102, 
	181, 9, 129, 
	186, 14, 164, 
	182, 10, 190, 
	186, 15, 225, 
	183, 12, 252, 
	212, 9, 45, 
	217, 14, 80, 
	213, 11, 106, 
	218, 16, 141, 
	214, 13, 168, 
	218, 18, 203, 
	214, 14, 229, 
	219, 19, 255, 
	9, 37, 2, 
	5, 34, 29, 
	9, 39, 64, 
	6, 36, 90, 
	10, 41, 125, 
	6, 37, 152, 
	11, 42, 186, 
	7, 39, 213, 
	37, 36, 6, 
	33, 33, 33, 
	37, 38, 68, 
	34, 35, 94, 
	38, 40, 129, 
	34, 36, 156, 
	39, 41, 190, 
	35, 38, 217, 
	65, 35, 10, 
	69, 40, 45, 
	65, 37, 72, 
	70, 42, 107, 
	66, 39, 133, 
	70, 44, 168, 
	67, 40, 194, 
	71, 45, 229, 
	101, 42, 23, 
	97, 39, 49, 
	102, 44, 84, 
	98, 41, 111, 
	102, 46, 145, 
	98, 43, 172, 
	103, 48, 207, 
	99, 44, 233, 
	129, 41, 27, 
	125, 38, 53, 
	130, 43, 88, 
	126, 40, 115, 
	130, 45, 150, 
	126, 42, 176, 
	131, 47, 211, 
	127, 43, 237, 
	157, 40, 31, 
	161, 45, 66, 
	158, 42, 92, 
	162, 47, 127, 
	158, 44, 154, 
	163, 49, 188, 
	159, 45, 215, 
	163, 50, 250, 
	193, 47, 43, 
	189, 44, 70, 
	194, 49, 105, 
	190, 46, 131, 
	194, 51, 166, 
	191, 48, 192, 
	195, 53, 227, 
	191, 49, 254, 
	221, 46, 47, 
	217, 43, 74, 
	222, 48, 109, 
	218, 45, 135, 
	222, 50, 170, 
	219, 47, 197, 
	223, 52, 231, 
	219, 48, 255, 
	9, 66, 0, 
	14, 71, 31, 
	10, 68, 58, 
	14, 73, 92, 
	10, 70, 119, 
	15, 75, 154, 
	11, 71, 180, 
	16, 76, 215, 
	45, 73, 9, 
	42, 70, 35, 
	46, 75, 70, 
	42, 72, 97, 
	47, 77, 131, 
	43, 74, 158, 
	39, 70, 184, 
	44, 75, 219, 
	73, 72, 13, 
	70, 69, 39, 
	74, 74, 74, 
	70, 71, 101, 
	75, 76, 135, 
	71, 73, 162, 
	75, 78, 197, 
	72, 74, 223, 
	101, 71, 17, 
	106, 76, 52, 
	102, 73, 78, 
	106, 78, 113, 
	103, 75, 139, 
	107, 80, 174, 
	103, 77, 201, 
	108, 82, 236, 
	138, 78, 29, 
	134, 75, 56, 
	138, 80, 90, 
	134, 77, 117, 
	139, 82, 152, 
	135, 79, 178, 
	131, 75, 205, 
	136, 80, 240, 
	166, 77, 33, 
	162, 74, 60, 
	166, 79, 95, 
	162, 76, 121, 
	167, 81, 156, 
	163, 78, 182, 
	168, 83, 217, 
	164, 79, 244, 
	194, 76, 37, 
	198, 81, 72, 
	194, 78, 99, 
	199, 83, 133, 
	195, 80, 160, 
	199, 85, 195, 
	196, 82, 221, 
	200, 87, 255, 
	230, 84, 50, 
	226, 80, 76, 
	230, 85, 111, 
	227, 82, 137, 
	223, 79, 164, 
	227, 84, 199, 
	224, 81, 225, 
	228, 86, 255, 
	18, 103, 0, 
	14, 100, 25, 
	18, 105, 60, 
	15, 102, 86, 
	19, 107, 121, 
	15, 104, 148, 
	20, 109, 183, 
	16, 105, 209, 
	46, 102, 3, 
	50, 107, 37, 
	46, 104, 64, 
	51, 109, 99, 
	47, 106, 125, 
	52, 111, 160, 
	48, 108, 187, 
	52, 113, 221, 
	74, 101, 7, 
	78, 106, 42, 
	74, 103, 68, 
	79, 108, 103, 
	75, 105, 129, 
	80, 110, 164, 
	76, 107, 191, 
	80, 112, 226, 
	110, 108, 19, 
	106, 105, 46, 
	111, 110, 80, 
	107, 107, 107, 
	111, 112, 142, 
	108, 109, 168, 
	112, 114, 203, 
	108, 110, 230, 
	138, 107, 23, 
	142, 112, 58, 
	139, 109, 84, 
	143, 114, 119, 
	139, 111, 146, 
	144, 116, 181, 
	140, 113, 207, 
	144, 118, 242, 
	166, 106, 27, 
	170, 111, 62, 
	167, 108, 89, 
	171, 113, 123, 
	167, 110, 150, 
	172, 115, 185, 
	168, 112, 211, 
	172, 117, 246, 
	202, 114, 40, 
	198, 110, 66, 
	203, 115, 101, 
	199, 112, 127, 
	204, 117, 162, 
	200, 114, 189, 
	204, 119, 224, 
	200, 116, 250, 
	230, 112, 44, 
	235, 117, 78, 
	231, 114, 105, 
	235, 119, 140, 
	232, 116, 166, 
	236, 121, 201, 
	232, 118, 228, 
	237, 123, 255, 
	18, 132, 0, 
	23, 137, 27, 
	19, 134, 54, 
	23, 139, 89, 
	20, 136, 115, 
	24, 141, 150, 
	20, 138, 177, 
	25, 143, 211, 
	55, 139, 5, 
	51, 136, 31, 
	55, 141, 66, 
	51, 138, 93, 
	56, 143, 128, 
	52, 140, 154, 
	57, 145, 189, 
	53, 141, 215, 
	83, 138, 9, 
	87, 143, 44, 
	83, 140, 70, 
	88, 145, 105, 
	84, 142, 132, 
	88, 147, 166, 
	85, 144, 193, 
	89, 149, 228, 
	111, 137, 13, 
	115, 142, 48, 
	111, 139, 74, 
	116, 144, 109, 
	112, 141, 136, 
	116, 146, 171, 
	113, 143, 197, 
	117, 148, 232, 
	147, 145, 25, 
	143, 141, 52, 
	147, 146, 87, 
	144, 143, 113, 
	148, 148, 148, 
	144, 145, 175, 
	149, 150, 209, 
	145, 147, 236, 
	175, 143, 29, 
	179, 148, 64, 
	175, 145, 91, 
	180, 150, 126, 
	176, 147, 152, 
	181, 152, 187, 
	177, 149, 213, 
	181, 154, 248, 
	203, 142, 34, 
	207, 147, 68, 
	203, 144, 95, 
	208, 149, 130, 
	204, 146, 156, 
	209, 151, 191, 
	205, 148, 218, 
	209, 153, 252, 
	239, 150, 46, 
	235, 146, 72, 
	240, 151, 107, 
	236, 148, 134, 
	240, 153, 169, 
	237, 150, 195, 
	241, 155, 230, 
	237, 152, 255, 
	27, 169, 0, 
	31, 174, 30, 
	28, 171, 56, 
	32, 176, 91, 
	28, 173, 118, 
	33, 178, 152, 
	29, 175, 179, 
	25, 171, 205, 
	55, 168, 0, 
	59, 173, 34, 
	56, 170, 60, 
	60, 175, 95, 
	56, 172, 122, 
	61, 177, 156, 
	57, 174, 183, 
	61, 179, 218, 
	91, 176, 11, 
	87, 172, 38, 
	92, 177, 73, 
	88, 174, 99, 
	93, 179, 134, 
	89, 176, 160, 
	93, 181, 195, 
	89, 178, 222, 
	119, 175, 15, 
	124, 180, 50, 
	120, 176, 77, 
	124, 181, 111, 
	121, 178, 138, 
	117, 175, 165, 
	121, 180, 199, 
	117, 177, 226, 
	147, 173, 19, 
	152, 178, 54, 
	148, 175, 81, 
	152, 180, 116, 
	149, 177, 142, 
	153, 182, 177, 
	149, 179, 203, 
	154, 184, 238, 
	183, 181, 32, 
	180, 177, 58, 
	184, 182, 93, 
	180, 179, 120, 
	185, 184, 154, 
	181, 181, 181, 
	185, 186, 216, 
	182, 183, 242, 
	211, 180, 36, 
	216, 185, 71, 
	212, 181, 97, 
	217, 186, 132, 
	213, 183, 158, 
	209, 180, 185, 
	213, 185, 220, 
	210, 182, 246, 
	239, 179, 40, 
	244, 184, 75, 
	240, 180, 101, 
	245, 185, 136, 
	241, 182, 163, 
	245, 187, 197, 
	241, 184, 224, 
	246, 189, 255, 
	36, 207, 0, 
	32, 203, 24, 
	36, 208, 58, 
	33, 205, 85, 
	37, 210, 120, 
	33, 207, 146, 
	38, 212, 181, 
	34, 209, 208, 
	64, 206, 1, 
	60, 202, 28, 
	64, 207, 63, 
	61, 204, 89, 
	65, 209, 124, 
	61, 206, 150, 
	66, 211, 185, 
	62, 208, 212, 
	92, 205, 5, 
	96, 210, 40, 
	92, 206, 67, 
	97, 211, 101, 
	93, 208, 128, 
	97, 213, 163, 
	94, 210, 189, 
	98, 215, 224, 
	128, 212, 18, 
	124, 208, 44, 
	129, 213, 79, 
	125, 210, 105, 
	129, 215, 140, 
	125, 212, 167, 
	130, 217, 202, 
	126, 214, 228, 
	156, 211, 22, 
	152, 207, 48, 
	157, 212, 83, 
	153, 209, 110, 
	157, 214, 144, 
	153, 211, 171, 
	158, 216, 206, 
	154, 213, 232, 
	184, 210, 26, 
	188, 215, 61, 
	185, 211, 87, 
	189, 216, 122, 
	185, 213, 148, 
	190, 218, 183, 
	186, 215, 210, 
	190, 220, 245, 
	220, 217, 38, 
	216, 214, 65, 
	221, 219, 99, 
	217, 215, 126, 
	221, 220, 161, 
	218, 217, 187, 
	222, 222, 222, 
	218, 219, 249, 
	248, 216, 42, 
	244, 213, 69, 
	249, 218, 103, 
	245, 214, 130, 
	249, 219, 165, 
	246, 216, 191, 
	250, 221, 226, 
	246, 218, 253, 
	36, 236, 0, 
	41, 241, 26, 
	37, 237, 52, 
	41, 242, 87, 
	37, 239, 114, 
	42, 244, 149, 
	38, 241, 175, 
	43, 246, 210, 
	72, 243, 3, 
	69, 240, 30, 
	73, 245, 65, 
	69, 241, 91, 
	74, 246, 126, 
	70, 243, 153, 
	74, 248, 187, 
	71, 245, 214, 
	100, 242, 8, 
	97, 238, 34, 
	101, 243, 69, 
	97, 240, 95, 
	102, 245, 130, 
	98, 242, 157, 
	102, 247, 192, 
	99, 244, 218, 
	128, 241, 12, 
	133, 246, 46, 
	129, 242, 73, 
	133, 247, 108, 
	130, 244, 134, 
	134, 249, 169, 
	130, 246, 196, 
	135, 251, 230, 
	165, 248, 24, 
	161, 245, 50, 
	165, 250, 85, 
	161, 246, 112, 
	166, 251, 147, 
	162, 248, 173, 
	167, 253, 208, 
	163, 250, 235, 
	193, 247, 28, 
	189, 244, 55, 
	193, 249, 89, 
	189, 245, 116, 
	194, 250, 151, 
	190, 247, 177, 
	195, 252, 212, 
	191, 249, 239, 
	221, 246, 32, 
	225, 251, 67, 
	221, 248, 93, 
	226, 253, 128, 
	222, 249, 155, 
	226, 254, 190, 
	223, 251, 216, 
	227, 255, 251, 
	255, 253, 44, 
	253, 250, 71, 
	255, 255, 106, 
	254, 251, 132, 
	255, 255, 167, 
	254, 253, 194, 
	255, 255, 228, 
	255, 255, 255
};

/* The disc in the drive is the only one that is open */
#define NO_DISC (~0u)
static CDIF *disc;
static unsigned disc_index = NO_DISC;
static bool disc_ejected;

/* What the frontend wants to start with */
static unsigned initial_index;
static std::string initial_path;

static void close_disc(void)
{
   delete disc;
   disc = NULL;
}

static void unload_discs(void)
{
   close_disc();
   disc_list_clear();
   disc_index    = NO_DISC;
   disc_ejected  = false;
   initial_index = 0;
   initial_path.clear();
}

static CDIF *open_disc(unsigned index)
{
   CDIF *cdif       = NULL;
   const char *path = disc_list_path(index);

   if (path && !(cdif = CDIF_Open(path, cdimagecache)))
      log_cb(RETRO_LOG_ERROR, "Error opening CD: %s\n", path);
   return cdif;
}

static void log_tracks(void)
{
   TOC toc;
   int32 track;

   disc->ReadTOC(&toc);

   log_cb(RETRO_LOG_DEBUG, "CD %u layout:\n", disc_index + 1);
   for (track = toc.first_track; track <= toc.last_track; track++)
      log_cb(RETRO_LOG_DEBUG, " Track %2d, LBA: %6d  %s\n", (int)track,
            (int)toc.tracks[track].lba,
            (toc.tracks[track].control & 0x4) ? "DATA" : "AUDIO");
   log_cb(RETRO_LOG_DEBUG, " Leadout: %6d\n", (int)toc.tracks[100].lba);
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
   CDIF *cdif = NULL;

   if (!disc_ejected)
      return false;

   if (index >= disc_list_count())
      index = NO_DISC;
   else if (index == disc_index && disc)
      return true;
   else if (!(cdif = open_disc(index)))
      return false;

   close_disc();
   disc       = cdif;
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
   initial_path  = path;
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

static bool MDFNI_LoadCD(const char *path)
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
   disc_index = initial && initial_path == initial ? initial_index : 0;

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

static bool MDFNI_LoadGame(const char *path, const char *ext,
      const uint8_t *data, size_t size, bool persistent)
{
   MDFNFILE *GameFile          = NULL;
   const uint8_t *content_data = NULL;
   size_t content_size         = 0;

   if(ext &&
      (!strcasecmp(ext, "cue") ||
       !strcasecmp(ext, "ccd") ||
       !strcasecmp(ext, "chd") ||
       !strcasecmp(ext, "toc") ||
       !strcasecmp(ext, "m3u")))
      return MDFNI_LoadCD(path);

   /* Check whether we already have a valid
    * data buffer */
   if (data)
   {
      content_data = data;
      content_size = size;
   }
   else
   {
      if (!path)
      {
         log_cb(RETRO_LOG_ERROR, "Error loading content - invalid path\n");
         goto error;
      }

      /* Load content from file */
      GameFile = file_open(path);

      if(!GameFile)
         goto error;

      content_data = GameFile->data;
      content_size = GameFile->size;
   }

   /* Takes over GameFile */
   if(PCE_Load(content_data, content_size, GameFile, persistent, ext) <= 0)
      goto error;

   return true;

error:
   return false;
}

retro_log_printf_t log_cb;
static retro_set_led_state_t led_state_cb = NULL;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_environment_t environ_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static double last_sound_rate = 0.0;
static size_t state_size;

static size_t measure_state(void);

static bool libretro_supports_option_categories = false;
static bool libretro_supports_bitmasks = false;

static MDFN_Surface *surf = NULL;

static bool failed_init = false;

std::string retro_base_directory;

static void check_system_specs(void)
{
   unsigned level = 5;
   environ_cb(RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL, &level);
}

#define MAX_PLAYERS 5

/* LED interface */
enum
{
   RETRO_LED_POWER = 0,
   RETRO_LED_CD,
   RETRO_LED_NUM
};

unsigned int pce_led_state[RETRO_LED_NUM] = {0};
static unsigned int retro_led_state[RETRO_LED_NUM] = {0};
static void retro_led_interface(void)
{
   /* 0: Power
    * 1: CD */

   unsigned int led_state[RETRO_LED_NUM] = {0};
   unsigned int l                        = 0;

   led_state[RETRO_LED_POWER] = pce_led_state[RETRO_LED_POWER];
   led_state[RETRO_LED_CD]    = pce_led_state[RETRO_LED_CD];

   for (l = 0; l < RETRO_LED_NUM; l++)
   {
      if (retro_led_state[l] != led_state[l])
      {
         retro_led_state[l] = led_state[l];
         led_state_cb(l, led_state[l]);
      }
   }
}

static void RETRO_CALLCONV no_log(enum retro_log_level level, const char *fmt, ...)
{
}

void retro_init(void)
{
   struct retro_log_callback log;
   const char *dir = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log) && log.log)
      log_cb = log.log;
   else
      log_cb = no_log;

   if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir)
   {
      size_t last;
      retro_base_directory = dir;
      // Make sure that we don't have any lingering slashes, etc, as they break Windows.
      last = retro_base_directory.find_last_not_of("/\\");
      if (last != std::string::npos)
         last++;

      retro_base_directory = retro_base_directory.substr(0, last);
   }
   else
   {
      /* TODO: Add proper fallback */
      if (log_cb)
         log_cb(RETRO_LOG_WARN, "System directory is not defined. Fallback on using same dir as ROM for system directory later ...\n");
      failed_init = true;
   }

#if defined(WANT_16BPP) && defined(FRONTEND_SUPPORTS_RGB565)
   enum retro_pixel_format rgb565 = RETRO_PIXEL_FORMAT_RGB565;
   if (environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &rgb565) && log_cb)
      log_cb(RETRO_LOG_DEBUG, "Frontend supports RGB565 - will use that instead of XRGB1555.\n");
#elif defined(WANT_32BPP)
   enum retro_pixel_format rgb888 = RETRO_PIXEL_FORMAT_XRGB8888;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &rgb888))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "Pixel format XRGB8888 not supported by platform, cannot use %s.\n", MEDNAFEN_CORE_NAME);
      return;
   }
#endif

   bool yes = true;
   environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &yes);

   setting_pce_initial_scanline = 0;
   setting_pce_last_scanline = 242;

   check_system_specs();
   set_disc_control(environ_cb);

   for (unsigned i = 0; i < MAX_PLAYERS; i++)
      retro_set_controller_port_device(i, RETRO_DEVICE_JOYPAD);

   libretro_supports_bitmasks = false;
   if (environ_cb(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, NULL))
      libretro_supports_bitmasks = true;
}

void retro_reset(void)
{
   DoSimpleCommand(MDFN_MSC_RESET);
}

bool retro_load_game_special(unsigned, const struct retro_game_info *, size_t)
{
   return false;
}

#define MAX_BUTTONS 15
/* As the devices take it: two bytes of buttons, or for a mouse how far it
 * went on each axis and then its buttons. Little endian. */
static uint8_t input_buf[MAX_PLAYERS][5];
static unsigned input_type[MAX_PLAYERS];

static float mouse_sensitivity = 1.0f;
static bool disable_softreset = false;
static bool up_down_allowed = false;

static int avpad6_enable[MAX_PLAYERS] = {0};
static bool avpad6_toggle_down[MAX_PLAYERS] = {0};

// Array to keep track of whether a given player's button is turbo
static int turbo_enable[MAX_PLAYERS][MAX_BUTTONS] = {};
// Array to keep track of each buttons turbo status
static int turbo_counter[MAX_PLAYERS][MAX_BUTTONS] = {};
// The number of frames between each firing of a turbo button
static int Turbo_Delay;
static int Turbo_Toggling = 1;
static bool turbo_toggle_alt = false;
static int turbo_toggle_down[MAX_PLAYERS][MAX_BUTTONS] = {};

static bool update_option_visibility(void)
{
   struct retro_variable var = {0};
   bool updated = false;

   if (libretro_supports_option_categories)
      return false;

   /* decide if input/turbo settings should be shown */
   var.key = "pce_show_advanced_input_settings";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      bool show_advanced_input_settings_prev = show_advanced_input_settings;

      show_advanced_input_settings = (strcmp(var.value, "enabled") == 0);

      if (show_advanced_input_settings != show_advanced_input_settings_prev)
      {
         struct retro_core_option_display option_display;
         size_t i;
         const char av_keys[22][32] = {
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
            "pce_default_joypad_type_p5",
         };

         option_display.visible = show_advanced_input_settings;

         for (i = 0; i < 22; i++)
         {
            option_display.key = av_keys[i];
            environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
         }

         updated = true;
      }
   }

   return updated;
}

static void check_variables(bool loaded)
{
   struct retro_variable var = {0};

   if (!loaded)
   {
      var.key      = "pce_cdimagecache";
      cdimagecache = false;

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
         if (strcmp(var.value, "enabled") == 0)
            cdimagecache = true;

      var.key = "pce_cdbios";

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      {
         if (strcmp(var.value, "System Card 3") == 0)
            setting_pce_cdbios = "syscard3.pce";
         else if (strcmp(var.value, "System Card 2") == 0)
            setting_pce_cdbios = "syscard2.pce";
         else if (strcmp(var.value, "System Card 1") == 0)
            setting_pce_cdbios = "syscard1.pce";
         else if (strcmp(var.value, "Games Express") == 0)
            setting_pce_cdbios = "gexpress.pce";
         else if (strcmp(var.value, "System Card 3 US") == 0)
            setting_pce_cdbios = "syscard3u.pce";
         else if (strcmp(var.value, "System Card 2 US") == 0)
            setting_pce_cdbios = "syscard2u.pce";
      }

      var.key = "pce_arcadecard";

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      {
         setting_pce_arcadecard = (strcmp(var.value, "enabled") == 0);
      }

      var.key = "pce_psgrevision";

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      {
         if (strcmp(var.value, "auto") == 0)
            setting_pce_psgrevision = 2;
         else if (strcmp(var.value, "HuC6280") == 0)
            setting_pce_psgrevision = 0;
         else if (strcmp(var.value, "HuC6280A") == 0)
            setting_pce_psgrevision = 1;
      }

      char key[64] = {0};

      var.key = key;
      for (int i = 0; i < MAX_PLAYERS; i++)
      {
         snprintf(key, sizeof(key), "pce_default_joypad_type_p%d", i + 1);
         if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
         {
            if (strcmp(var.value, "2 Buttons") == 0)
               avpad6_enable[i] = 0;
            else if (strcmp(var.value, "6 Buttons") == 0)
               avpad6_enable[i] = (1 << RETRO_DEVICE_ID_JOYPAD_L2);
         }
      }
   }

   var.key = "pce_nospritelimit";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_nospritelimit = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_ocmultiplier";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_overclocked = atoi(var.value);
   }

   var.key = "pce_palette";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (strcmp(var.value, "Composite") == 0)
         use_palette = true;
      else
         use_palette = false;
   }

   var.key = "pce_aspect_ratio";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (strcmp(var.value, "auto") == 0)
         aspect_ratio = 0;
      else if (strcmp(var.value, "6:5") == 0)
         aspect_ratio = 1;
      else if (strcmp(var.value, "4:3") == 0)
         aspect_ratio = 2;
      else if (strcmp(var.value, "uncorrected") == 0)
         aspect_ratio = 3;
   }

   var.key = "pce_h_overscan";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_h_overscan = (strcmp(var.value, "disabled") != 0);
      setting_pce_crop_h_overscan = (strcmp(var.value, "auto") == 0);
   }

   var.key = "pce_hires_blend";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      hires_blend = !(strcmp(var.value, "disabled") == 0);
      if (hires_blend)
         blur_passes = atoi(var.value);
   }

   var.key = "pce_initial_scanline";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_initial_scanline = atoi(var.value);
   }

   var.key = "pce_last_scanline";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_last_scanline = atoi(var.value);
   }

   var.key = "pce_cddavolume";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_cddavolume = atoi(var.value);
   }

   var.key = "pce_adpcmvolume";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_adpcmvolume = atoi(var.value);
   }

   var.key = "pce_cdpsgvolume";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_cdpsgvolume = atoi(var.value);
   }

   var.key = "pce_cdspeed";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_cdspeed = atoi(var.value);
   }

   var.key = "pce_adpcmextraprec";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_adpcmextraprec = (strcmp(var.value, "12-bit") == 0);
   }

   var.key = "pce_resamp_quality";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_resamp_quality = atoi(var.value);

      last_sound_rate = 0;
   }

   var.key = "pce_multitap";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      setting_pce_multitap = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_scaling";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if(strcmp(var.value, "auto") == 0)
         setting_pce_scaling = 0;
      else if(strcmp(var.value, "lores") == 0)
         setting_pce_scaling = 1;
      else if(strcmp(var.value, "hires") == 0)
         setting_pce_scaling = 2;
   }

   // Set Turbo_Toggling
   var.key = "pce_Turbo_Toggling";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if(strcmp(var.value, "disabled") == 0)
         Turbo_Toggling = 0;
      else if(strcmp(var.value, "toggle") == 0)
         Turbo_Toggling = 1;
      else if(strcmp(var.value, "always") == 0)
         Turbo_Toggling = 2;

      int mode = (Turbo_Toggling == 2);
      for(int lcv = 0; lcv < MAX_PLAYERS; lcv++)
      {
         turbo_enable[lcv][8] = mode;
         turbo_enable[lcv][9] = mode;
      }
   }

   // Set TURBO_DELAY
   var.key = "pce_Turbo_Delay";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (strcmp(var.value, "Fast") == 0)
         Turbo_Delay = 3;
      else if (strcmp(var.value, "Medium") == 0)
         Turbo_Delay = 8;
      else if (strcmp(var.value, "Slow") == 0)
         Turbo_Delay = 15;
   }

   //  False sets turbo hotkey X/Y, true assigns hotkey to L3/R3
   var.key = "pce_turbo_toggle_hotkey";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_toggle_alt = (strcmp(var.value, "enabled") == 0);
   }

   // Enable turbo for each player's I+II buttons
   var.key = "pce_p0_turbo_I_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[0][0] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p0_turbo_II_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[0][1] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p1_turbo_I_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[1][0] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p1_turbo_II_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[1][1] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p2_turbo_I_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[2][0] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p2_turbo_II_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[2][1] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p3_turbo_I_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[3][0] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p3_turbo_II_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[3][1] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p4_turbo_I_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[4][0] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_p4_turbo_II_enable";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      turbo_enable[4][1] = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_mouse_sensitivity";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      mouse_sensitivity = atof(var.value);
   }

   var.key = "pce_disable_softreset";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      disable_softreset = (strcmp(var.value, "enabled") == 0);
   }

   var.key = "pce_up_down_allowed";

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      up_down_allowed = (strcmp(var.value, "enabled") == 0);
   }

   update_option_visibility();

   if (loaded)
      SettingsChanged();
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

bool retro_load_game(const struct retro_game_info *info)
{
   struct retro_input_descriptor desc[] = {
      #define button_ids(INDEX) \
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,    "D-Pad Up" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,     "II" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,     "I" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,     "IV" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,     "III" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,     "V" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,     "VI" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,    "Mode Switch" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT,    "Select" },\
      { INDEX, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,    "Run" },
      button_ids(0)
      button_ids(1)
      button_ids(2)
      button_ids(3)
      button_ids(4)

      { 0 },
   };

   const struct retro_game_info_ext *info_ext = NULL;
   const uint8_t *content_data                = NULL;
   size_t content_size                        = 0;
   bool content_persistent                    = false;
   const char *content_path                   = NULL;
   char content_ext[8];

   content_ext[0] = '\0';

   if (failed_init)
      return false;

   /* Attempt to fetch extended game info */
   if (environ_cb(RETRO_ENVIRONMENT_GET_GAME_INFO_EXT, &info_ext))
   {
      content_data = (const uint8_t *)info_ext->data;
      content_size = info_ext->size;
      content_persistent = info_ext->persistent_data;

      /* Content path information is only required
       * if we do not have a valid data buffer */
      if (!content_data)
         content_path = info_ext->full_path;

      if (info_ext->ext)
      {
         strncpy(content_ext, info_ext->ext, sizeof(content_ext));
         content_ext[sizeof(content_ext) - 1] = '\0';
      }
   }
   else
   {
      const char *ext = NULL;

      if (!info || !info->path)
         return false;

      content_data = NULL;
      content_size = 0;
      content_path = info->path;

      if ((ext = strrchr(info->path, '.')))
      {
         strncpy(content_ext, ext + 1, sizeof(content_ext));
         content_ext[sizeof(content_ext) - 1] = '\0';
      }
   }

   environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, desc);

   check_variables(false);

   if (!MDFNI_LoadGame(content_path, content_ext,
         content_data, content_size, content_persistent))
      return false;

   /* Kept until retro_deinit, so a second load reuses it */
   if (!surf)
   {
      if (!(surf = (MDFN_Surface*)calloc(1, sizeof(*surf))))
         return false;

      surf->width  = FB_WIDTH;
      surf->height = FB_HEIGHT;
      surf->pitch  = FB_WIDTH;
      surf->pixels = (bpp_t*) calloc(sizeof(bpp_t), FB_WIDTH * FB_HEIGHT);

      if (!surf->pixels)
      {
         free(surf);
         surf = NULL;
         return false;
      }
   }

   set_memory_map();
   state_size = measure_state();

   pce_led_state[RETRO_LED_POWER] = 1;
   palette_valid = false;

   return true;
}

void retro_unload_game(void)
{
   cheats_clear();

   PCE_CloseGame();

   unload_discs();
}

static void update_input(void)
{
   unsigned i,j;
   int16_t joy_bits[MAX_PLAYERS] = {0};

   static const int turbo_map[]     = { -1,-1,-1,-1,-1,-1,-1,-1, 1, 0,-1,-1,-1,-1,-1 };
   static const int turbo_map_alt[] = { -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, 1, 0 };
   static const unsigned map[] = {
      RETRO_DEVICE_ID_JOYPAD_A,
      RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_SELECT,
      RETRO_DEVICE_ID_JOYPAD_START,
      RETRO_DEVICE_ID_JOYPAD_UP,
      RETRO_DEVICE_ID_JOYPAD_RIGHT,
      RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_LEFT,
      RETRO_DEVICE_ID_JOYPAD_Y,
      RETRO_DEVICE_ID_JOYPAD_X,
      RETRO_DEVICE_ID_JOYPAD_L,
      RETRO_DEVICE_ID_JOYPAD_R,
      RETRO_DEVICE_ID_JOYPAD_L2,
      RETRO_DEVICE_ID_JOYPAD_L3,
      RETRO_DEVICE_ID_JOYPAD_R3
   };

   for (j = 0; j < MAX_PLAYERS; j++)
   {
      if (input_type[j] != RETRO_DEVICE_JOYPAD)
         continue;

      if (libretro_supports_bitmasks)
         joy_bits[j] = input_state_cb(j, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
      else
      {
         for (i = 0; i < (RETRO_DEVICE_ID_JOYPAD_R3+1); i++)
            joy_bits[j] |= input_state_cb(j, RETRO_DEVICE_JOYPAD, 0, i) ? (1 << i) : 0;
      }
   }

   for (j = 0; j < MAX_PLAYERS; j++)
   {
      if (input_type[j] == RETRO_DEVICE_JOYPAD)             // Joypad
      {
         uint16_t input_state = 0;

         for (i = 0; i < MAX_BUTTONS; i++)
         {
            if (turbo_enable[j][i] == 1) //Check whether a given button is turbo-capable
            {
               turbo_counter[j][i]++;

               if (turbo_counter[j][i] > (Turbo_Delay)) //When the counter exceeds turbo delay, fire and return to zero
               {
                  if(Turbo_Toggling == 2 && (i == 8 || i == 9) && !avpad6_enable[j])
                     input_state |= (joy_bits[j] & (1 << map[i])) ? (1 << turbo_map[i]) : 0;
                  else
                     input_state |= (joy_bits[j] & (1 << map[i])) ? (1 << i) : 0;

                  turbo_counter[j][i] = 0;
               }
            }
            else if ((!turbo_toggle_alt ? turbo_map[i] : turbo_map_alt[i]) != -1 && Turbo_Toggling == 1 && !avpad6_enable[j])
            {
               if (joy_bits[j] & (1 << map[i]))
               {
                  if (turbo_toggle_down[j][i] == 0)
                  {
                     turbo_toggle_down[j][i] = 1;
                     turbo_enable[j][(!turbo_toggle_alt ? turbo_map[i] : turbo_map_alt[i])] = turbo_enable[j][(!turbo_toggle_alt ? turbo_map[i] : turbo_map_alt[i])] ^ 1;
                     MDFN_DispMessage("Pad %i Button %s Turbo %s", j + 1,
                        i == (!turbo_toggle_alt ? 9 : 14) ? "I" : "II",
                        turbo_enable[j][(!turbo_toggle_alt ? turbo_map[i] : turbo_map_alt[i])] ? "ON" : "OFF" );
                  }
               }
               else
                  turbo_toggle_down[j][i] = 0;
            }
            else if(i == RETRO_DEVICE_ID_JOYPAD_L2)
            {
               if (joy_bits[j] & (1 << map[i]))
               {
                  if (avpad6_toggle_down[j] == 0)
                  {
                     avpad6_toggle_down[j] = 1;
                     avpad6_enable[j] ^= (1 << RETRO_DEVICE_ID_JOYPAD_L2);

                     MDFN_DispMessage("Pad %i %s", j + 1, avpad6_enable[j] ? "6-buttons" : "2-buttons" );

                     int mode = !avpad6_enable[j] && (Turbo_Toggling == 2);
                     for(int lcv = 0; lcv < MAX_PLAYERS; lcv++)
                     {
                        turbo_enable[lcv][8] = mode;
                        turbo_enable[lcv][9] = mode;
                     }
                  }
               }
               else
                  avpad6_toggle_down[j] = 0;

               input_state |= avpad6_enable[j];
            }
            else
               input_state |= (joy_bits[j] & (1 << map[i])) ? (1 << i) : 0;
         }

         if (disable_softreset == true)
            if ((input_state & 0xC) == 0xC) input_state &= ~0xC;

         if (up_down_allowed == false)
         {
            if ((input_state & 0x50) == 0x50) input_state &= ~0x50;
            if ((input_state & 0xA0) == 0xA0) input_state &= ~0xA0;
         }

         // Input data must be little endian.
         input_buf[j][0] = (input_state >> 0) & 0xff;
         input_buf[j][1] = (input_state >> 8) & 0xff;
      }

      else if (input_type[j] == RETRO_DEVICE_MOUSE)
      {
         uint8_t mouse_buttons = 0;

         float _x = input_state_cb(j, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
         float _y = input_state_cb(j, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);

         MDFN_en16lsb(&input_buf[j][0], (int)roundf(_x * mouse_sensitivity));
         MDFN_en16lsb(&input_buf[j][2], (int)roundf(_y * mouse_sensitivity));

         if (input_state_cb(j, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT))
            mouse_buttons |= (1 << 0); // left mouse button
         if (input_state_cb(j, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT))
            mouse_buttons |= (1 << 1); // right mouse button
         if (input_state_cb(j, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT))
            mouse_buttons |= (1 << 2); // select
         if (input_state_cb(j, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START) ||
            input_state_cb(j, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_MIDDLE))
            mouse_buttons |= (1 << 3); // start

         input_buf[j][4] = mouse_buttons;
      }
   }
}

static uint64_t video_frames, audio_frames;

#define PAR_4_3      (4.0 / 3.0)
#define PAR_6_5      (6.0 / 5.0)
#define CLOCK_FREQ_NTSC  (135.0 / 11.0 * 1000000.0) // NTSC Square Interlaced Pixels

static float get_aspect_ratio(unsigned width, unsigned height)
{
   if(aspect_ratio == 0)
   {
      float par = (CLOCK_FREQ_NTSC / 2.0);

      switch(vce_resolution.max_rate)
      {
         case 0: par /= 5369317.5; break;
         case 1: par /= 7159090.0; break;
         case 2:
         case 3: par /= 10738635.0; break;
         case 4: par /= 21477270.0; break;
      }

      return (float) width / (float) height * par;
   }
   else if(aspect_ratio == 1)
      return 6.0 / 5.0;
   else if(aspect_ratio == 2)
      return 4.0 / 3.0;
   else if(aspect_ratio == 3)
   {
      float aspect = (float) width / (float) height;

      if(vce_resolution.max_rate == 4)
      {
         if(vce_resolution.res_512)
            aspect /= 2.0;

         else if(vce_resolution.res_352)
            aspect /= 3.0;

         else
            aspect /= 4.0;
      }

      return aspect;
   }
   return 4.0 / 3.0;
}

void update_geometry(unsigned width, unsigned height)
{
   struct retro_system_av_info info;

   memset(&info, 0, sizeof(info));
   info.timing.fps            = MEDNAFEN_CORE_TIMING_FPS;
   info.timing.sample_rate    = 44100;
   info.geometry.max_width    = MEDNAFEN_CORE_GEOMETRY_MAX_W;
   info.geometry.max_height   = MEDNAFEN_CORE_GEOMETRY_MAX_H;

   info.geometry.base_width   = width;
   info.geometry.base_height  = height;
   info.geometry.aspect_ratio = get_aspect_ratio(width, height);

   environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &info);
}

static void hires_blending(bpp_t *fb, int width, int height, int pitch)
{
   int x, y, z;

   /* Rounds down per channel: the lowest bit of each is dropped before the
    * shift, so that it does not reach the channel below. */
#if defined(WANT_32BPP)
  #define AVERAGE(el0, el1) (((el0) & (el1)) + ((((el0) ^ (el1)) & 0xFEFEFEFE) >> 1))
#elif defined(FRONTEND_SUPPORTS_RGB565)
  #define AVERAGE(el0, el1) (((el0) & (el1)) + ((((el0) ^ (el1)) & 0xF7DE) >> 1))
#else
  #define AVERAGE(el0, el1) (((el0) & (el1)) + ((((el0) ^ (el1)) & 0x7BDE) >> 1))
#endif

   if (vce_resolution.max_rate == 4 && hires_blend == 1) /* Blur method */
   {
      /* Every pixel but the first takes in its left neighbour. Right to left,
       * that needs no copy of the line. */
      const int last = (width / 2) * 2 - 2;

      for (y = 0; y < height; y++)
      {
         bpp_t *line = &fb[y * pitch];

         for (z = 0; z < blur_passes; z++)
            for (x = last; x > 0; x--)
               line[x] = AVERAGE(line[x - 1], line[x]);
      }
   }
}

void retro_run(void)
{
   input_poll_cb();

   update_input();

   static int16_t sound_buf[0x10000];
   bool resolution_changed = false;
   int av_enable = 0;
   const uint8_t *palette = use_palette ? composite_palette : NULL;

   EmulateSpecStruct spec;

   spec.surface = surf;
   spec.VideoFormatChanged = !palette_valid || palette != current_palette;
   current_palette = palette;
   palette_valid = true;

   spec.DisplayRect.x = 0;
   spec.DisplayRect.y = 0;
   spec.DisplayRect.w = 0;
   spec.DisplayRect.h = 0;

   spec.CustomPalette = palette;
   spec.CustomPaletteNumEntries = use_palette ? 512 : 0;

   spec.InterlaceOn = false;
   spec.InterlaceField = false;

   /* Frames the frontend will not show, as during run-ahead, are not drawn */
   spec.skip = environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av_enable)
      && !(av_enable & 1);

   spec.SoundFormatChanged = false;

   spec.SoundRate = 44100;

   spec.SoundBuf = sound_buf;
   spec.SoundBufMaxSize = sizeof(sound_buf) / 2;
   spec.SoundBufSize = 0;

   spec.SoundVolume = 1.0;
   spec.soundmultiplier = 1.0;

   spec.NeedRewind = false;
   spec.NeedSoundReverse = false;

   if (spec.SoundRate != last_sound_rate)
   {
      spec.SoundFormatChanged = true;
      last_sound_rate = spec.SoundRate;
   }

   Emulate(&spec);

   /* LED interface */
   if (led_state_cb)
      retro_led_interface();

#define PCE_SOUNDCHANS 2
   const int32 SoundBufMaxSize = spec.SoundBufMaxSize;

   if (video_width != spec.DisplayRect.w || video_height != spec.DisplayRect.h)
      resolution_changed = true;

   video_width  = spec.DisplayRect.w;
   video_height = spec.DisplayRect.h;

   bpp_t *fb = surf->pixels + spec.DisplayRect.x + surf->pitch * spec.DisplayRect.y;
   
   if (!spec.skip)
      hires_blending(fb, video_width, video_height, FB_WIDTH);

   video_cb(fb, video_width, video_height, FB_WIDTH * sizeof(bpp_t));
   audio_batch_cb(spec.SoundBuf, spec.SoundBufSize);

   bool updated = false;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
   {
      check_variables(true);
      update_geometry(video_width, video_height);
   }
   else if (resolution_changed)
      update_geometry(video_width, video_height);

   video_frames++;
   audio_frames += spec.SoundBufSize;
}

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = MEDNAFEN_CORE_NAME;
#ifndef GIT_VERSION
#define GIT_VERSION ""
#endif
   info->library_version  = MEDNAFEN_CORE_VERSION GIT_VERSION;
   info->need_fullpath    = true;
   info->valid_extensions = MEDNAFEN_CORE_EXTENSIONS;
   info->block_extract    = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->timing.fps            = MEDNAFEN_CORE_TIMING_FPS;
   info->timing.sample_rate    = 44100;
   info->geometry.base_width   = MEDNAFEN_CORE_GEOMETRY_BASE_W;
   info->geometry.base_height  = MEDNAFEN_CORE_GEOMETRY_BASE_H;
   info->geometry.max_width    = MEDNAFEN_CORE_GEOMETRY_MAX_W;
   info->geometry.max_height   = MEDNAFEN_CORE_GEOMETRY_MAX_H;
   info->geometry.aspect_ratio = MEDNAFEN_CORE_GEOMETRY_ASPECT_RATIO;
}

void retro_deinit()
{
   if (surf)
   {
      if (surf->pixels)
         free(surf->pixels);
      surf->pixels = NULL;
      free(surf);
   }
   surf = NULL;

   if (log_cb)
   {
      log_cb(RETRO_LOG_DEBUG, "[%s]: Samples / Frame: %.5f\n",
            MEDNAFEN_CORE_NAME, (double)audio_frames / video_frames);
      log_cb(RETRO_LOG_DEBUG, "[%s]: Estimated FPS: %.5f\n",
            MEDNAFEN_CORE_NAME, (double)video_frames * 44100 / audio_frames);
   }

   libretro_supports_option_categories = false;
   libretro_supports_bitmasks = false;
   video_width = 0;
   video_height = 0;
   last_sound_rate = 0.0;
   failed_init = false;

   memset(input_buf, 0, sizeof(input_buf));
   memset(avpad6_enable, 0, sizeof(avpad6_enable));
   memset(avpad6_toggle_down, 0, sizeof(avpad6_toggle_down));
   memset(turbo_enable, 0, sizeof(turbo_enable));
   memset(turbo_counter, 0, sizeof(turbo_counter));
   memset(turbo_toggle_down, 0, sizeof(turbo_toggle_down));
}

unsigned retro_get_region(void)
{
   return RETRO_REGION_NTSC; // FIXME: Regions for other cores.
}

unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

void retro_set_controller_port_device(unsigned in_port, unsigned device)
{
   const char *type = "gamepad";

   if (in_port >= MAX_PLAYERS)
      return;

   device &= RETRO_DEVICE_MASK;
   if (device == RETRO_DEVICE_NONE)
      type   = "none";
   else if (device == RETRO_DEVICE_MOUSE)
      type   = "mouse";
   else
      device = RETRO_DEVICE_JOYPAD;

   input_type[in_port] = device;
   memset(input_buf[in_port], 0, sizeof(input_buf[in_port]));
   PCEINPUT_SetInput(in_port, type, input_buf[in_port]);
}

void retro_set_environment(retro_environment_t cb)
{
   struct retro_vfs_interface_info vfs_iface_info;
   struct retro_led_interface led_interface;
   bool option_categories = false;
   environ_cb = cb;

   static const struct retro_controller_description pads[] = {
      { "PCE Joypad", RETRO_DEVICE_JOYPAD },
      { "PCE Mouse", RETRO_DEVICE_MOUSE },
   };

   static const struct retro_controller_info ports[] = {
      { pads, 2 },
      { pads, 2 },
      { pads, 2 },
      { pads, 2 },
      { pads, 2 },
      { 0 },
   };

   static const struct retro_system_content_info_override content_overrides[] = {
      {
         "pce|sgx", /* extensions */
         false,     /* need_fullpath */
         true       /* persistent_data */
      },
      { NULL, false, false }
   };

   libretro_set_core_options(environ_cb, &option_categories);
   libretro_supports_option_categories |= option_categories;

   if (libretro_supports_option_categories)
   {
      struct retro_core_option_display option_display;

      option_display.visible = false;
      option_display.key     = "pce_show_advanced_input_settings";

      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY,
            &option_display);
   }
   else
   {
      struct retro_core_options_update_display_callback update_display_cb;
      update_display_cb.callback = update_option_visibility;

      environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK,
            &update_display_cb);
   }

   environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports);
   environ_cb(RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE, (void*)content_overrides);

   vfs_iface_info.required_interface_version = 2;
   vfs_iface_info.iface                      = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs_iface_info))
      filestream_vfs_init(&vfs_iface_info);

   if (environ_cb(RETRO_ENVIRONMENT_GET_LED_INTERFACE, &led_interface))
      if (led_interface.set_led_state && !led_state_cb)
         led_state_cb = led_interface.set_led_state;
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

/* Has to hold from the first call to the last, so it is the most that the
 * state can come to, and the rest of a smaller one is zero. */
static size_t measure_state(void)
{
   /* Plugging in other controllers */
   const size_t ports = MAX_PLAYERS * 256;
   StateMem st;

   memset(&st, 0, sizeof(st));
   if (!MDFNSS_SaveSM(&st, 0, 0, NULL, NULL, NULL))
      return 0;
   return st.len + HuC_StateGrowth() + ports;
}

size_t retro_serialize_size(void)
{
   return state_size;
}

bool retro_serialize(void *data, size_t size)
{
   StateMem st;
   int av_enable = 0;

   st.data           = (uint8_t*)data;
   st.loc            = 0;
   st.len            = 0;
   st.capacity       = size;

   if (!MDFNSS_SaveSM(&st, 0, 0, NULL, NULL, NULL))
      return false;

   if (st.len > size)
   {
      if (log_cb)
         log_cb(RETRO_LOG_WARN, "Save state size has increased\n");
      return false;
   }

   /* A state that only ever comes back here is not compared to others */
   if (     !environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &av_enable)
         || !(av_enable & RETRO_AV_ENABLE_FAST_SAVESTATES))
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

   return MDFNSS_LoadSM(&st, 0, 0);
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

      default:
         break;
   }

   return NULL;
}

size_t retro_get_memory_size(unsigned type)
{
   size_t size;

   switch (type)
   {
   case RETRO_MEMORY_SAVE_RAM:
      HuC_GetBatteryRAM(&size);
      return size;

   case RETRO_MEMORY_SYSTEM_RAM:
      return sizeof(BaseRAM) - 8192;

   default:
      break;
   }

   return 0;
}

void retro_cheat_reset(void)
{
   cheats_clear();
   PCE_CheatsChanged();
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   /* Entries without a code are common */
   if (code && !*code)
      code = NULL;

   if (!cheats_set(index, enabled ? code : NULL))
      log_cb(RETRO_LOG_WARN, "Cheat %u is not understood: %s\n", index, code);

   PCE_CheatsChanged();
}

void MDFN_DispMessage(const char *format, ...)
{
   struct retro_message msg;
   va_list ap;
   char str[1024];

   va_start(ap,format);
   vsnprintf(str, sizeof(str), format,ap);
   va_end(ap);

   msg.frames = 180;
   msg.msg    = str;

   environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
}

void MDFN_MidSync(EmulateSpecStruct *espec)
{
   PCEINPUT_TransformInput();
}
