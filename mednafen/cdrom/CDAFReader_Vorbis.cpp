/******************************************************************************/
/* Mednafen - Multi-system Emulator                                           */
/******************************************************************************/
/* CDAFReader_Vorbis.cpp:
**  Copyright (C) 2010-2016 Mednafen Team
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

#include <mednafen/mednafen.h>
#include "CDAFReader.h"
#include "CDAFReader_Vorbis.h"

#include "vorbis_file.h"

class CDAFReader_Vorbis : public CDAFReader
{
   public:
      CDAFReader_Vorbis(vorbis_file_t *file) : vf(file) { }
      ~CDAFReader_Vorbis() { vorbis_file_close(vf); }

      uint64_t Read_(int16_t *buffer, uint64_t frames) { return vorbis_file_read(vf, buffer, frames); }
      bool Seek_(uint64_t frame_offset) { return vorbis_file_seek(vf, frame_offset) != 0; }
      uint64_t FrameCount(void) { return vorbis_file_frames(vf); }

   private:
      vorbis_file_t *vf;
};

static size_t vorbis_read_at(void *ud, void *data, size_t len, int64_t offset)
{
   return ((Stream*)ud)->read_at(data, len, offset);
}

CDAFReader* CDAFR_Vorbis_Open(Stream* fp)
{
   vorbis_file_t *vf = vorbis_file_open(vorbis_read_at, fp, fp->map(), fp->size());

   return vf ? new CDAFReader_Vorbis(vf) : NULL;
}
