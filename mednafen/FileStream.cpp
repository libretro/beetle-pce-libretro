// TODO/WIP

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


#include "mednafen.h"
#include "Stream.h"
#include "FileStream.h"

#include <stdarg.h>
#include <string.h>

FileStream::FileStream(const char *path, const int mode)
{
   fp            = filestream_open(path, (mode == MODE_WRITE) ? RETRO_VFS_FILE_ACCESS_WRITE : RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

FileStream::~FileStream()
{
   if (fp)
   {
      filestream_close(fp);
      fp = NULL;
   }
}

uint64_t FileStream::read(void *data, uint64_t count)
{
   int64_t ret;

   if (!fp || (ret = filestream_read(fp, data, count)) < 0)
      return 0;
   return ret;
}

void FileStream::write(const void *data, uint64_t count)
{
   if (!fp)
      return;
   filestream_write(fp, data, count);
}

void FileStream::seek(int64_t offset, int whence)
{
   if (!fp)
      return;
   filestream_seek(fp, offset, whence);
}

int64_t FileStream::tell(void)
{
   if (!fp)
      return -1;
   return filestream_tell(fp);
}

uint64_t FileStream::read_at(void *data, uint64_t count, int64_t offset)
{
   int64_t ret;

   if (!fp)
      return 0;

   /* One call where the file system can do it, and no read-ahead buffer in
    * between */
   if ((ret = filestream_read_at(fp, data, count, offset)) < 0)
   {
      if (filestream_seek(fp, offset, RETRO_VFS_SEEK_POSITION_START) < 0)
         return 0;
      if ((ret = filestream_read(fp, data, count)) < 0)
         return 0;
   }

   return ret;
}

int64_t FileStream::size(void)
{
   if (!fp)
      return -1;
   return filestream_get_size(fp);
}

void FileStream::close(void)
{
   if (!fp)
      return;
   filestream_close(fp);
   fp = NULL;
}
