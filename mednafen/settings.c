/* Mednafen - Multi-system Emulator
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "settings.h"

int setting_pce_arcadecard = 1;
int setting_pce_initial_scanline = 0;
int setting_pce_last_scanline = 242;
int setting_pce_h_overscan = 0;
int setting_pce_crop_h_overscan = 0;
int setting_pce_max_width_352 = 0;
int setting_pce_nospritelimit = 0;
int setting_pce_overclocked = 1;
int setting_pce_psgrevision = 2;
int setting_pce_cddavolume = 100;
int setting_pce_adpcmvolume = 100;
int setting_pce_cdpsgvolume = 100;
int setting_pce_adpcmextraprec = 0;
int setting_pce_cdignoreerrors = 0;
int setting_pce_channel_volume[6] = { 100, 100, 100, 100, 100, 100 };
int setting_pce_resamp_quality = 3;
int setting_pce_sound_resample = 0;
int setting_pce_multitap = 1;
int setting_pce_scaling = 0;
uint32_t setting_pce_cdspeed = 1;
const char *setting_pce_cdbios = "syscard3.pce";
const char *setting_pce_gecdbios = "gexpress.pce";
