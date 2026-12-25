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

#ifndef __MDFN_CDROM_CDROMIF_H
#define __MDFN_CDROM_CDROMIF_H

#include "CDAccess.h"

class CDIF
{
 public:

 CDIF(CDAccess *cda);
 ~CDIF();

 static const int32_t LBA_Read_Minimum = -150;
 static const int32_t LBA_Read_Maximum = 449849;	// 100 * 75 * 60 - 150 - 1

 inline void ReadTOC(TOC *read_target)
 {
  *read_target = disc_toc;
 }

 // Reads 2352+96 bytes of data into buf.
 bool ReadRawSector(uint8_t *buf, int32_t lba);

 // Reads a mode 1 or mode 2 form 1 sector into buf, which must hold 2352+96 bytes. Only the subchannels(at 2352) and the 2048
 // bytes of user data(at DataOffset()) are sure to be filled in.
 // Returns the mode, 0 if the sector is of another kind or damaged beyond correction, or -1 if it is not on the disc.
 int ReadDataSector(uint8_t *buf, int32_t lba);

 static inline unsigned DataOffset(int mode)
 {
  return mode == 2 ? 24 : 16;
 }

 private:
 CDIF(const CDIF&);	// No copy constructor.
 CDIF& operator=(const CDIF&); // No assignment operator.

 TOC disc_toc;
 CDAccess *disc_cdaccess;
};

CDIF *CDIF_Open(const std::string& path, bool image_memcache);

#endif
