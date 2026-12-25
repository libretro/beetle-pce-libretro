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

#include "../mednafen.h"
#include "cdromif.h"
#include "sector_lec.h"

CDIF::CDIF(CDAccess *cda) : disc_cdaccess(cda)
{
   disc_cdaccess->Read_TOC(&disc_toc);
}

CDIF::~CDIF()
{
   delete disc_cdaccess;
}

bool CDIF::ReadRawSector(uint8_t *buf, int32_t lba)
{
   if(lba < LBA_Read_Minimum || lba > LBA_Read_Maximum)
   {
      memset(buf, 0, 2352 + 96);
      return false;
   }

   disc_cdaccess->Read_Raw_Sector(buf, lba);

   return true;
}

int CDIF::ReadDataSector(uint8_t *buf, int32_t lba)
{
   int mode;

   if(lba < LBA_Read_Minimum || lba > LBA_Read_Maximum)
      return -1;

   if(disc_cdaccess->Read_Mode1_Data(buf, lba))
      return 1;

   disc_cdaccess->Read_Raw_Sector(buf, lba);

   mode = buf[12 + 3];

   if((mode != 1 && mode != 2) || !sector_lec_validate(buf, mode == 2))
      return 0;

   return mode;
}

CDIF *CDIF_Open(const std::string& path, bool image_memcache)
{
   CDAccess *cda = CDAccess_Open(path, image_memcache);

   if(!cda)
      return NULL;

   return new CDIF(cda);
}
