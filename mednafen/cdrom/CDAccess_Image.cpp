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

/*
 Notes and TODO:

	POSTGAP in CUE sheets may not be handled properly, should the directive automatically increment the index number?

	INDEX nn where 02 <= nn <= 99 is not supported in CUE sheets.

	TOC reading code is extremely barebones, leaving out support for more esoteric features.

	A PREGAP statement in the first track definition in a CUE sheet may not work properly(depends on what is proper);
	it will be added onto the implicit default 00:02:00 of pregap.
*/

#include "../mednafen.h"

#include <stdint.h>

#include <string.h>
#include <errno.h>
#include <time.h>
#include <memory>

#include "../general.h"
#include "../mednafen-endian.h"
#include "../FileStream.h"
#include "../MemoryStream.h"

#include "CDAccess.h"
#include "CDAccess_Image.h"

#include "CDAFReader.h"

#include <map>
#include <algorithm>

enum
{
   CDRF_SUBM_NONE = 0,
   CDRF_SUBM_RW = 1,
   CDRF_SUBM_RW_RAW = 2
};

// Disk-image(rip) track/sector formats
enum
{
   DI_FORMAT_AUDIO       = 0x00,
   DI_FORMAT_MODE1       = 0x01,
   DI_FORMAT_MODE1_RAW   = 0x02,
   DI_FORMAT_MODE2       = 0x03,
   DI_FORMAT_MODE2_FORM1 = 0x04,
   DI_FORMAT_MODE2_FORM2 = 0x05,
   DI_FORMAT_MODE2_RAW   = 0x06,
   DI_FORMAT_CDI_RAW     = 0x07,
   _DI_FORMAT_COUNT
};

static const int32_t DI_Size_Table[8] =
{
   2352, // Audio
   2048, // MODE1
   2352, // MODE1 RAW
   2336, // MODE2
   2048, // MODE2 Form 1
   2324, // Mode 2 Form 2
   2352, // MODE2 RAW
   2352  // CD-I RAW
};

static const char *DI_CDRDAO_Strings[8] = 
{
   "AUDIO",
   "MODE1",
   "MODE1_RAW",
   "MODE2",
   "MODE2_FORM1",
   "MODE2_FORM2",
   "MODE2_RAW",
   "CDI_RAW"
};

static const char *DI_CUE_Strings[8] = 
{
   "AUDIO",
   "MODE1/2048",
   "MODE1/2352",
   "MODE2/2336",	// FIXME: A guess
   "MODE2/2048",	// FIXME: A guess
   "MODE2/2324",	// FIXME: A guess
   "MODE2/2352",	// FIXME: A guess
   "CDI/2352"
};

// Should return an offset to the start of the next argument(past any whitespace), or if there isn't a next argument,
// it'll return the length of the src string.
static size_t UnQuotify(const std::string &src, size_t source_offset, std::string &dest, bool parse_quotes = true)
{
   const size_t source_len = src.length();
   bool in_quote = 0;
   bool already_normal = 0;

   dest.clear();

   while(source_offset < source_len)
   {
      if(src[source_offset] == ' ' || src[source_offset] == '\t')
      {
         if(!in_quote)
         {
            if(already_normal)	// Trailing whitespace(IE we're done with this argument)
               break;
            else		// Leading whitespace, ignore it.
            {
               source_offset++;
               continue;
            }
         }
      }

      if(src[source_offset] == '"' && parse_quotes)
      {
         if(in_quote)
         {
            source_offset++;
            // Not sure which behavior is most useful(or correct :b).
            break;
         }
         else
            in_quote = 1;
      }
      else
      {
         dest.push_back(src[source_offset]);
         already_normal = 1;
      }
      source_offset++;
   }

   while(source_offset < source_len)
   {
      if(src[source_offset] != ' ' && src[source_offset] != '\t')
         break;

      source_offset++;
   }

   return source_offset;
}

/* The samples of a WAV file. Other files are taken as they are. */
static void FindWAVData(CDRFILE_FILE *file)
{
   uint8_t hdr[16];
   bool known  = false;
   int64_t pos = 12;

   if(file->fp->read_at(hdr, 12, 0) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4))
      return;

   while(file->fp->read_at(hdr, 8, pos) == 8)
   {
      uint32_t size = MDFN_de32lsb(hdr + 4);

      pos += 8;

      if(!memcmp(hdr, "fmt ", 4) && size >= 16 && file->fp->read_at(hdr, 16, pos) == 16)
         known = MDFN_de16lsb(hdr + 2) == 2 && MDFN_de32lsb(hdr + 4) == 44100 && MDFN_de16lsb(hdr + 14) == 16;
      else if(!memcmp(hdr, "data", 4))
      {
         if(!known)
            log_cb(RETRO_LOG_WARN, "\"%s\" is not 16-bit stereo at 44100 Hz, it will not sound right.\n", file->name.c_str());

         file->wav   = true;
         file->start = pos;
         if(size < file->end - pos)
            file->end = pos + size;
         return;
      }

      pos += (int64_t)size + (size & 1);
   }
}

/* Files stay open, and are shared by the tracks in them. Returns NULL if the file cannot be used. */
const CDRFILE_FILE *CDAccess_Image::OpenFile(const std::string &path, bool image_memcache, bool decode)
{
   CDRFILE_FILE *file;

   if(NumFiles == (int32_t)(sizeof(Files) / sizeof(Files[0])))
   {
      log_cb(RETRO_LOG_ERROR, "Too many files.\n");
      return NULL;
   }

   file          = &Files[NumFiles++];
   file->name    = path;
   file->AReader = NULL;
   file->start   = 0;
   file->wav     = false;
   file->fp      = new FileStream(path.c_str(), MODE_READ);
   file->end     = file->fp->size();

   /* Far more than a disc holds. A directory can report such a size. */
   if(file->end > INT32_MAX)
      file->end  = 0;

   if(image_memcache && file->end > 0)
   {
      file->fp   = new MemoryStream(file->fp);
      file->end  = file->fp->size();
   }

   if(file->end <= 0)
   {
      log_cb(RETRO_LOG_ERROR, "Cannot open \"%s\".\n", path.c_str());
      return NULL;
   }

   FindWAVData(file);

   if(decode && !file->wav && !(file->AReader = CDAFR_Open(file->fp)))
   {
      log_cb(RETRO_LOG_ERROR, "Unsupported audio track file format: %s\n", path.c_str());
      return NULL;
   }

   return file;
}

/* Reads from the file, and clears what is not there */
static void ReadPadded(const CDRFILE_FILE *file, uint8_t *buf, uint32_t len, int64_t pos)
{
   uint64_t got = 0;

   if(pos >= 0 && pos < file->end)
      got = file->fp->read_at(buf, std::min<int64_t>(len, file->end - pos), pos);

   if(got < len)
      memset(buf + got, 0, len - got);
}

int32_t CDAccess_Image::GetSectorCount(const CDRFILE_TRACK_INFO *track) const
{
   int64_t size        = track->file->end;
   int64_t sector_size = DI_Size_Table[track->DIFormat];

   if(track->DIFormat == DI_FORMAT_AUDIO && track->file->AReader)
      size = track->file->AReader->FrameCount() * 4;

   if(track->SubchannelMode)
      sector_size += 96;

   return std::max<int64_t>(size - track->FileOffset, 0) / sector_size;
}

bool CDAccess_Image::ParseTOCFileLineInfo(CDRFILE_TRACK_INFO *track, const int tracknum, const std::string &filename, const char *binoffset, const char *msfoffset, const char *length, bool image_memcache)
{
   int64_t offset = 0; // In bytes!
   long tmp_long;
   int m, s, f;
   uint32_t sector_mult;
   long sectors;
   const std::string efn = MDFN_EvalFIP(base_dir, filename);

   if(tracknum < 0)
   {
      log_cb(RETRO_LOG_ERROR, "File \"%s\" is outside of a TRACK definition!\n", filename.c_str());
      return false;
   }

   track->file              = NULL;
   track->FirstFileInstance = false;

   for(int32_t i = 0; i < NumFiles; i++)
   {
      if(Files[i].name == efn)
         track->file = &Files[i];
   }

   if(!track->file)
   {
      const bool audio = filename.length() >= 4 && !strcasecmp(filename.c_str() + filename.length() - 4, ".wav");

      if(!(track->file = OpenFile(efn, image_memcache, audio)))
         return false;

      track->FirstFileInstance = true;
   }

   if(track->file->wav)
      track->RawAudioMSBFirst = false;

   sector_mult = DI_Size_Table[track->DIFormat];

   if(track->SubchannelMode)
      sector_mult += 96;

   if(binoffset && sscanf(binoffset, "%ld", &tmp_long) == 1)
   {
      offset += tmp_long;
   }

   if(msfoffset && sscanf(msfoffset, "%d:%d:%d", &m, &s, &f) == 3)
   {
      offset += ((m * 60 + s) * 75 + f) * sector_mult;
   }

   if(offset < 0)
   {
      log_cb(RETRO_LOG_ERROR, "Offset specified in TOC file for track %d is negative!\n", tracknum);
      return false;
   }

   track->FileOffset = track->file->start + offset; // Make sure this is set before calling GetSectorCount()!
   sectors = GetSectorCount(track);

   if(length)
   {
      tmp_long = sectors;

      if(sscanf(length, "%d:%d:%d", &m, &s, &f) == 3)
         tmp_long = (m * 60 + s) * 75 + f;
      else if(track->DIFormat == DI_FORMAT_AUDIO)
      {
         char *endptr = NULL;

         tmp_long = strtol(length, &endptr, 10);

         // Error?
         if(endptr == length)
         {
            tmp_long = sectors;
         }
         else
            tmp_long /= 588;

      }

      if(tmp_long > sectors)
      {
         log_cb(RETRO_LOG_ERROR, "Length specified in TOC file for track %d is too large by %ld sectors!\n", tracknum, (long)(tmp_long - sectors));
         return false;
      }
      sectors = std::max<long>(tmp_long, 0);
   }

   track->sectors = sectors;

   return true;
}

static void MDFN_strtoupper(std::string &str)
{
   size_t x;
   const size_t len = str.length();

   for(x = 0; x < len; x++)
   {
      if(str[x] >= 'a' && str[x] <= 'z')
         str[x] = str[x] - 'a' + 'A';
   }
}

bool CDAccess_Image::LoadSBI(const std::string& sbi_path)
{
   uint8_t header[4];
   uint8_t ed[4 + 10];
   uint8_t tmpq[12];

   log_cb(RETRO_LOG_INFO, "Loading SBI file \"%s\"...\n", sbi_path.c_str());

   FileStream sbis(sbi_path.c_str(), MODE_READ);

   /* SBI file not available, but don't error out. */
   if(sbis.size() < 0)
      return true;

   if(sbis.read(header, 4) != 4 || memcmp(header, "SBI\0", 4))
   {
      log_cb(RETRO_LOG_ERROR, "Not recognized a valid SBI file.");
      return false;
   }

   while(sbis.read(ed, sizeof(ed)) == sizeof(ed))
   {
      if(!BCD_is_valid(ed[0]) || !BCD_is_valid(ed[1]) || !BCD_is_valid(ed[2]))
      {
         log_cb(RETRO_LOG_ERROR, "Bad BCD MSF offset in SBI file: %02x:%02x:%02x\n", ed[0], ed[1], ed[2]);
         return false;
      }

      if(ed[3] != 0x01)
      {
         log_cb(RETRO_LOG_ERROR, "Unrecognized boogly oogly in SBI file: %02x\n", ed[3]);
         return false;
      }

      memcpy(tmpq, &ed[4], 10);

      //
      subq_generate_checksum(tmpq);
      tmpq[10] ^= 0xFF;
      tmpq[11] ^= 0xFF;
      //

      uint32_t aba = AMSF_to_ABA(BCD_to_U8(ed[0]), BCD_to_U8(ed[1]), BCD_to_U8(ed[2]));

      memcpy(SubQReplaceMap[aba].data(), tmpq, 12);
   }

   log_cb(RETRO_LOG_INFO, "Loaded Q subchannel replacements for %zu sectors.\n", SubQReplaceMap.size());
   return true;
}

static bool StringToMSF(const char* str, unsigned* m, unsigned* s, unsigned* f)
{
   if(sscanf(str, "%u:%u:%u", m, s, f) != 3)
   {
      log_cb(RETRO_LOG_ERROR, "M:S:F time \"%s\" is malformed.\n", str);
      return false;
   }

   if(*m > 99 || *s > 59 || *f > 74)
   {
      log_cb(RETRO_LOG_ERROR, "M:S:F time \"%s\" contains component(s) out of range.\n", str);
      return false;
   }

   return true;
}

bool CDAccess_Image::ImageOpen(const std::string& path, bool image_memcache)
{
   MemoryStream fp(new FileStream(path.c_str(), MODE_READ));
   static const unsigned max_args = 4;
   std::string linebuf;
   std::string cmdbuf, args[max_args];
   bool IsTOC = false;
   int32_t active_track = -1;
   int32_t AutoTrackInc = 1; // For TOC
   CDRFILE_TRACK_INFO TmpTrack;
   std::string file_base, file_ext;

   disc_type = DISC_TYPE_CDDA_OR_M1;
   memset(&TmpTrack, 0, sizeof(TmpTrack));

   MDFN_GetFilePathComponents(path, &base_dir, &file_base, &file_ext);

   if(!strcasecmp(file_ext.c_str(), ".toc"))
   {
      log_cb(RETRO_LOG_INFO, "TOC file detected.\n");
      IsTOC = true;
   }

   // Check for annoying UTF-8 BOM.
   if(!IsTOC)
   {
      uint8_t bom_tmp[3];

      if(fp.read(bom_tmp, 3) == 3 && bom_tmp[0] == 0xEF && bom_tmp[1] == 0xBB && bom_tmp[2] == 0xBF)
      {
         // Print an annoying error message, but don't actually error out.
         log_cb(RETRO_LOG_WARN, "UTF-8 BOM detected at start of CUE sheet.\n");
      }
      else
         fp.seek(0, SEEK_SET);
   }


   // Assign opposite maximum values so our tests will work!
   FirstTrack = 99;
   LastTrack = 0;

   linebuf.reserve(1024);
   while(fp.get_line(linebuf) >= 0)
   {
      unsigned argcount = 0;

      if(IsTOC)
      {
         // Handle TOC format comments
         size_t ss_loc = linebuf.find("//");

         if(ss_loc != std::string::npos)
            linebuf.resize(ss_loc);
      }

      // Call trim AFTER we handle TOC-style comments, so we'll be sure to remove trailing whitespace in lines like: MONKEY  // BABIES
      MDFN_rtrim(linebuf);
      MDFN_ltrim(linebuf);

      if(linebuf.length() == 0)	// Skip blank lines.
         continue;

      // Grab command and arguments.
      {
         size_t offs = 0;

         offs = UnQuotify(linebuf, offs, cmdbuf, false);
         for(argcount = 0; argcount < max_args && offs < linebuf.length(); argcount++)
            offs = UnQuotify(linebuf, offs, args[argcount]);

         // Make sure unused arguments are cleared out so we don't have inter-line leaks!
         for(unsigned x = argcount; x < max_args; x++)
            args[x].clear();

         MDFN_strtoupper(cmdbuf);
      }

      if(IsTOC)
      {
         if(cmdbuf == "TRACK")
         {
            if(active_track >= 0)
            {
               memcpy(&Tracks[active_track], &TmpTrack, sizeof(TmpTrack));
               memset(&TmpTrack, 0, sizeof(TmpTrack));
               active_track = -1;
            }

            for(int32_t i = 2; i < 100; i++)
               TmpTrack.index[i] = -1;

            if(AutoTrackInc > 99)
            {
               log_cb(RETRO_LOG_ERROR, "Invalid track number: %d", AutoTrackInc);
               return false;
            }

            active_track = AutoTrackInc++;
            if(active_track < FirstTrack)
               FirstTrack = active_track;
            if(active_track > LastTrack)
               LastTrack = active_track;

            int format_lookup;
            for(format_lookup = 0; format_lookup < _DI_FORMAT_COUNT; format_lookup++)
            {
               if(!strcasecmp(args[0].c_str(), DI_CDRDAO_Strings[format_lookup]))
               {
                  TmpTrack.DIFormat = format_lookup;
                  break;
               }
            }

            if(format_lookup == _DI_FORMAT_COUNT)
            {
               log_cb(RETRO_LOG_ERROR, "Invalid track format: %s", args[0].c_str());
               return false;
            }

            if(TmpTrack.DIFormat == DI_FORMAT_AUDIO)
               TmpTrack.RawAudioMSBFirst = true; /* Silly cdrdao... */

            if(!strcasecmp(args[1].c_str(), "RW"))
            {
               TmpTrack.SubchannelMode = CDRF_SUBM_RW;
               log_cb(RETRO_LOG_ERROR, "\"RW\" format subchannel data not supported, only \"RW_RAW\" is!");
            }
            else if(!strcasecmp(args[1].c_str(), "RW_RAW"))
               TmpTrack.SubchannelMode = CDRF_SUBM_RW_RAW;

         } // end to TRACK
         else if(cmdbuf == "SILENCE")
         {
         }
         else if(cmdbuf == "ZERO")
         {
         }
         else if(cmdbuf == "FIFO")
         {
            log_cb(RETRO_LOG_INFO, "Unsupported directive: %s\n", cmdbuf.c_str());
            return false;
         }
         else if(cmdbuf == "FILE" || cmdbuf == "AUDIOFILE")
         {
            const char *binoffset = NULL;
            const char *msfoffset = NULL;
            const char *length = NULL;

            if(args[1].c_str()[0] == '#')
            {
               binoffset = args[1].c_str() + 1;
               msfoffset = args[2].c_str();
               length = args[3].c_str();
            }
            else
            {
               msfoffset = args[1].c_str();
               length = args[2].c_str();
            }
            if (!ParseTOCFileLineInfo(&TmpTrack, active_track, args[0], binoffset, msfoffset, length, image_memcache))
               return false;
         }
         else if(cmdbuf == "DATAFILE")
         {
            const char *binoffset = NULL;
            const char *length = NULL;

            if(args[1].c_str()[0] == '#') 
            {
               binoffset = args[1].c_str() + 1;
               length = args[2].c_str();
            }
            else
               length = args[1].c_str();

            if (!ParseTOCFileLineInfo(&TmpTrack, active_track, args[0], binoffset, NULL, length, image_memcache))
               return false;
         }
         else if(cmdbuf == "INDEX")
         {
            // FIXME
            log_cb(RETRO_LOG_ERROR, "Unsupported directive: %s", cmdbuf.c_str());
            return false;
         }
         else if(cmdbuf == "PREGAP")
         {
            if(active_track < 0)
            {
               log_cb(RETRO_LOG_ERROR, "Command %s is outside of a TRACK definition!\n", cmdbuf.c_str());
               return false;
            }

            unsigned int m,s,f;

            if (!StringToMSF(args[0].c_str(), &m, &s, &f))
               return false;

            TmpTrack.pregap = (m * 60 + s) * 75 + f;
         } // end to PREGAP
         else if(cmdbuf == "START")
         {
            if(active_track < 0)
            {
               log_cb(RETRO_LOG_ERROR, "Command %s is outside of a TRACK definition!\n", cmdbuf.c_str());
               return false;
            }

            unsigned int m,s,f;

            if (!StringToMSF(args[0].c_str(), &m, &s, &f))
               return false;

            TmpTrack.pregap = (m * 60 + s) * 75 + f;
         }
         else if(cmdbuf == "TWO_CHANNEL_AUDIO")
         {
            TmpTrack.subq_control &= ~SUBQ_CTRLF_4CH;
         }
         else if(cmdbuf == "FOUR_CHANNEL_AUDIO")
         {
            TmpTrack.subq_control |= SUBQ_CTRLF_4CH;
         }
         else if(cmdbuf == "NO")
         {
            MDFN_strtoupper(args[0]);

            if(args[0] == "COPY")
            {
               TmpTrack.subq_control &= ~SUBQ_CTRLF_DCP; 
            }
            else if(args[0] == "PRE_EMPHASIS")
            {
               TmpTrack.subq_control &= ~SUBQ_CTRLF_PRE;
            }
            else
            {
               log_cb(RETRO_LOG_ERROR, "Unsupported argument to \"NO\" directive: %s", args[0].c_str());
               return false;
            }
         }
         else if(cmdbuf == "COPY")
         {
            TmpTrack.subq_control |= SUBQ_CTRLF_DCP;
         } 
         else if(cmdbuf == "PRE_EMPHASIS")
         {
            TmpTrack.subq_control |= SUBQ_CTRLF_PRE;
         }
         // TODO: Confirm that these are taken from the TOC of the disc, and not synthesized by cdrdao.
         else if(cmdbuf == "CD_DA")
            disc_type = DISC_TYPE_CDDA_OR_M1;
         else if(cmdbuf == "CD_ROM")
            disc_type = DISC_TYPE_CDDA_OR_M1;
         else if(cmdbuf == "CD_ROM_XA")
            disc_type = DISC_TYPE_CD_XA;
         // TODO: CATALOG

      } /*********** END TOC HANDLING ************/
      else // now for CUE sheet handling
      {
         if(cmdbuf == "FILE")
         {
            if(active_track >= 0)
            {
               memcpy(&Tracks[active_track], &TmpTrack, sizeof(TmpTrack));
               memset(&TmpTrack, 0, sizeof(TmpTrack));
               active_track = -1;
            }

            std::string efn;

            if(args[0].find("cdrom://") == std::string::npos)
               efn = MDFN_EvalFIP(base_dir, args[0]);
            else
               efn = args[0];

            const char *type = args[1].c_str();
            const bool raw   = !strcasecmp(type, "BINARY") || !strcasecmp(type, "WAVE") || !strcasecmp(type, "WAV");

            if(!raw && strcasecmp(type, "OGG") && strcasecmp(type, "VORBIS") && strcasecmp(type, "PCM")
                  && strcasecmp(type, "MPC") && strcasecmp(type, "MP+"))
            {
               log_cb(RETRO_LOG_ERROR, "Unsupported track format: %s\n", type);
               return false;
            }

            if(!(TmpTrack.file = OpenFile(efn, image_memcache, !raw)))
               return false;

            TmpTrack.FirstFileInstance = 1;
         }
         else if(cmdbuf == "TRACK")
         {
            if(active_track >= 0)
            {
               memcpy(&Tracks[active_track], &TmpTrack, sizeof(TmpTrack));
               TmpTrack.FirstFileInstance = 0;
               TmpTrack.pregap = 0;
               TmpTrack.pregap_dv = 0;
               TmpTrack.postgap = 0;
               TmpTrack.index[0] = -1;
               TmpTrack.index[1] = 0;
            }

            for(int32_t i = 2; i < 100; i++)
               TmpTrack.index[i] = -1;

            active_track = atoi(args[0].c_str());

            if(active_track < 1 || active_track > 99)
            {
               log_cb(RETRO_LOG_ERROR, "Invalid track number: %d\n", active_track);
               return false;
            }

            if(active_track < FirstTrack)
               FirstTrack = active_track;
            if(active_track > LastTrack)
               LastTrack = active_track;

            int format_lookup;
            for(format_lookup = 0; format_lookup < _DI_FORMAT_COUNT; format_lookup++)
            {
               if(!strcasecmp(args[1].c_str(), DI_CUE_Strings[format_lookup]))
               {
                  TmpTrack.DIFormat = format_lookup;
                  break;
               }
            }

            if(format_lookup == _DI_FORMAT_COUNT)
            {
               log_cb(RETRO_LOG_ERROR, "Invalid track format: %s\n", args[1].c_str());
               return false;
            }
         }
         else if(cmdbuf == "INDEX")
         {
            if(active_track >= 0)
            {
               unsigned wi;
               unsigned int m,s,f;

               if (!StringToMSF(args[1].c_str(), &m, &s, &f))
                  return false;

               if(sscanf(args[0].c_str(), "%u", &wi) == 1 && wi < 100)
                  TmpTrack.index[wi] = (m * 60 + s) * 75 + f;
               else
               {
                  log_cb(RETRO_LOG_ERROR, "Malformed \"INDEX\" directive: %s\n", cmdbuf.c_str());
                  return false;
               }
            }
         }
         else if(cmdbuf == "PREGAP")
         {
            if(active_track >= 0)
            {
               unsigned int m,s,f;

               if (!StringToMSF(args[0].c_str(), &m, &s, &f))
                  return false;

               TmpTrack.pregap = (m * 60 + s) * 75 + f;
            }
         }
         else if(cmdbuf == "POSTGAP")
         {
            if(active_track >= 0)
            {
               unsigned int m,s,f;

               if (!StringToMSF(args[0].c_str(), &m, &s, &f))
                  return false;

               TmpTrack.postgap = (m * 60 + s) * 75 + f;
            }
         }
         else if(cmdbuf == "REM")
         {

         }
         else if(cmdbuf == "FLAGS")
         {
            TmpTrack.subq_control &= ~(SUBQ_CTRLF_PRE | SUBQ_CTRLF_DCP | SUBQ_CTRLF_4CH);
            for(unsigned i = 0; i < argcount; i++)
            {
               if(args[i] == "DCP")
               {
                  TmpTrack.subq_control |= SUBQ_CTRLF_DCP;
               }
               else if(args[i] == "4CH")
               {
                  TmpTrack.subq_control |= SUBQ_CTRLF_4CH;
               }
               else if(args[i] == "PRE")
               {
                  TmpTrack.subq_control |= SUBQ_CTRLF_PRE;
               }
               else if(args[i] == "SCMS")
               {
                  // Not implemented, likely pointless.  PROBABLY indicates that the copy bit of the subchannel Q control field is supposed to
                  // alternate between 1 and 0 at 9.375 Hz(four 1, four 0, four 1, four 0, etc.).
               }
               else
               {
                  log_cb(RETRO_LOG_ERROR, "Unknown CUE sheet \"FLAGS\" directive flag \"%s\".\n", args[i].c_str());
                  return false;
               }
            }
         }
         else if(cmdbuf == "CDTEXTFILE" || cmdbuf == "CATALOG" || cmdbuf == "ISRC" ||
               cmdbuf == "TITLE" || cmdbuf == "PERFORMER" || cmdbuf == "SONGWRITER")
         {
            log_cb(RETRO_LOG_WARN, "Unsupported CUE sheet directive: \"%s\".\n", cmdbuf.c_str());	/* FIXME, generic logger passed by pointer to constructor */
         }
         else
         {
            log_cb(RETRO_LOG_ERROR, "Unknown CUE sheet directive \"%s\".\n", cmdbuf.c_str());
            return false;
         }
      } // end of CUE sheet handling
   } // end of fgets() loop

   if(active_track >= 0)
      memcpy(&Tracks[active_track], &TmpTrack, sizeof(TmpTrack));

   if(FirstTrack > LastTrack)
   {
      log_cb(RETRO_LOG_ERROR, "No tracks found!\n");
      return false;
   }

   NumTracks = 1 + LastTrack - FirstTrack;

   int32_t RunningLBA = 0;
   int64_t FileOffset = 0;

   RunningLBA -= 150;
   Tracks[FirstTrack].pregap += 150;

   for(int x = FirstTrack; x < (FirstTrack + NumTracks); x++)
   {
      if(!Tracks[x].file)
      {
         log_cb(RETRO_LOG_ERROR, "Missing track %u.\n", x);
         return false;
      }

      if(Tracks[x].DIFormat == DI_FORMAT_AUDIO)
         Tracks[x].subq_control &= ~SUBQ_CTRLF_DATA;
      else
         Tracks[x].subq_control |= SUBQ_CTRLF_DATA;

      if(!IsTOC)	// TOC-format disc_type calculation is handled differently.
      {
         if(disc_type != DISC_TYPE_CD_I)
         {
            switch(Tracks[x].DIFormat)
            {
               default: break;

               case DI_FORMAT_MODE2:
               case DI_FORMAT_MODE2_FORM1:
               case DI_FORMAT_MODE2_FORM2:
               case DI_FORMAT_MODE2_RAW:
                        disc_type = DISC_TYPE_CD_XA;	
                        break;

               case DI_FORMAT_CDI_RAW:
                        disc_type = DISC_TYPE_CD_I;
                        break;
            }
         }
      }

      if(IsTOC)
      {
         RunningLBA += Tracks[x].pregap;
         Tracks[x].LBA = RunningLBA;
         RunningLBA += Tracks[x].sectors;
         RunningLBA += Tracks[x].postgap;
      }
      else // else handle CUE sheet...
      {
         if(Tracks[x].FirstFileInstance) 
            FileOffset = Tracks[x].file->start;

         RunningLBA += Tracks[x].pregap;

         Tracks[x].pregap_dv = 0;

         if(Tracks[x].index[0] != -1)
            Tracks[x].pregap_dv = std::max<int32_t>(Tracks[x].index[1] - Tracks[x].index[0], 0);

         FileOffset += Tracks[x].pregap_dv * DI_Size_Table[Tracks[x].DIFormat];

         RunningLBA += Tracks[x].pregap_dv;

         Tracks[x].LBA = RunningLBA;

         // Make sure FileOffset this is set before the call to GetSectorCount()
         Tracks[x].FileOffset = FileOffset;
         Tracks[x].sectors = GetSectorCount(&Tracks[x]);

         if((x + 1) >= (FirstTrack + NumTracks) || Tracks[x+1].FirstFileInstance)
         {

         }
         else
         { 
            // Fix the sector count if we have multiple tracks per one binary image file.
            if(Tracks[x + 1].index[0] == -1)
               Tracks[x].sectors = Tracks[x + 1].index[1] - Tracks[x].index[1];
            else
               Tracks[x].sectors = Tracks[x + 1].index[0] - Tracks[x].index[1];	//Tracks[x + 1].index - Tracks[x].index;

            // Indexes that go backwards leave nothing
            Tracks[x].sectors = std::max<int32_t>(Tracks[x].sectors, 0);
         }

         RunningLBA += Tracks[x].sectors;
         RunningLBA += Tracks[x].postgap;

         FileOffset += Tracks[x].sectors * DI_Size_Table[Tracks[x].DIFormat];
      } // end to cue sheet handling
   } // end to track loop

   total_sectors = RunningLBA;

   //
   // Adjust indexes for MakeSubPQ()
   //
   for(int x = FirstTrack; x < (FirstTrack + NumTracks); x++)
   {
      const int32_t base = Tracks[x].index[1];

      for(int32_t i = 0; i < 100; i++)
      {
         if(i == 0 || Tracks[x].index[i] == -1)
            Tracks[x].index[i] = INT32_MAX;
         else
            Tracks[x].index[i] = Tracks[x].LBA + (Tracks[x].index[i] - base);
      }
   }

   //
   // Load SBI file, if present
   //
   if(!IsTOC)
   {
      char sbi_ext[4] = { 's', 'b', 'i', 0 };

      if(file_ext.length() == 4 && file_ext[0] == '.')
      {
         for(unsigned i = 0; i < 3; i++)
         {
            if(file_ext[1 + i] >= 'A' && file_ext[1 + i] <= 'Z')
               sbi_ext[i] += 'A' - 'a';
         }
      }

      if (!LoadSBI(MDFN_EvalFIP(base_dir, file_base + std::string(".") + std::string(sbi_ext), true).c_str()))
         return false;
   }

   GenerateTOC();

   return true;
}

CDAccess_Image::CDAccess_Image(const std::string& path, bool image_memcache) : NumTracks(0), FirstTrack(0), LastTrack(0), total_sectors(0), NumFiles(0)
{
   memset(Tracks, 0, sizeof(Tracks));

   Loaded = ImageOpen(path, image_memcache);
}

CDAccess_Image::~CDAccess_Image()
{
   for(int32_t i = 0; i < NumFiles; i++)
   {
      delete Files[i].AReader;
      delete Files[i].fp;
   }
}

bool CDAccess_Image::Read_Raw_Sector(uint8_t *buf, int32_t lba)
{
   int32_t track;
   CDRFILE_TRACK_INFO *ct;

   //
   // Leadout synthesis
   //
   if(lba >= total_sectors)
   {
      uint8_t data_synth_mode = (disc_type == DISC_TYPE_CD_XA ? 0x02 : 0x01);

      switch(Tracks[LastTrack].DIFormat)
      {
         case DI_FORMAT_AUDIO:
            break;

         case DI_FORMAT_MODE1_RAW:
         case DI_FORMAT_MODE1:
            data_synth_mode = 0x01;
            break;

         case DI_FORMAT_MODE2_RAW:
         case DI_FORMAT_MODE2_FORM1:
         case DI_FORMAT_MODE2_FORM2:
         case DI_FORMAT_MODE2:
         case DI_FORMAT_CDI_RAW:
            data_synth_mode = 0x02;
            break;
      }

      synth_leadout_sector_lba(data_synth_mode, toc, lba, buf);
      return true;
   }
   //
   //
   //

   memset(buf + 2352, 0, 96);
   track = MakeSubPQ(lba, buf + 2352);

   ct = &Tracks[track];

   //
   // Handle pregap and postgap reading
   //
   if(lba < (ct->LBA - ct->pregap_dv) || lba >= (ct->LBA + ct->sectors))
   {
      int32_t pg_offset = lba - ct->LBA;
      CDRFILE_TRACK_INFO* et = ct;

      if(pg_offset < -150)
      {
         if((Tracks[track].subq_control & SUBQ_CTRLF_DATA) && (FirstTrack < track) && !(Tracks[track - 1].subq_control & SUBQ_CTRLF_DATA))
            et = &Tracks[track - 1];
      }

      memset(buf, 0, 2352);
      switch(et->DIFormat)
      {
         case DI_FORMAT_AUDIO:
            break;

         case DI_FORMAT_MODE1_RAW:
         case DI_FORMAT_MODE1:
            encode_mode1_sector(lba + 150, buf);
            break;

         case DI_FORMAT_MODE2_RAW:
         case DI_FORMAT_MODE2_FORM1:
         case DI_FORMAT_MODE2_FORM2:
         case DI_FORMAT_MODE2:
         case DI_FORMAT_CDI_RAW:
            buf[12 +  6] = 0x20;
            buf[12 + 10] = 0x20;
            encode_mode2_form2_sector(lba + 150, buf);
            // TODO: Zero out optional(?) checksum bytes?
            break;
      }
   }
   else
   {
      if(ct->file->AReader)
      {
         /* Decoded in place: the sector buffer is as good as any other */
         int16_t *audio       = (int16_t*)buf;
         uint64_t frames_read = ct->file->AReader->Read((ct->FileOffset / 4) + (lba - ct->LBA) * 588, audio, 588);

         if(frames_read > 588)	// This shouldn't happen.
            frames_read = 0;

         if(frames_read < 588)
            memset(buf + frames_read * 2 * sizeof(int16_t), 0, (588 - frames_read) * 2 * sizeof(int16_t));

#ifdef MSB_FIRST
         Endian_A16_Swap(buf, 588 * 2);
#endif
      }
      else	// Binary, woo.
      {
         int64_t SeekPos = ct->FileOffset;
         long LBARelPos = lba - ct->LBA;

         SeekPos += LBARelPos * DI_Size_Table[ct->DIFormat];

         if(ct->SubchannelMode)
            SeekPos += 96 * (lba - ct->LBA);

         long DataLen = DI_Size_Table[ct->DIFormat];

         switch(ct->DIFormat)
         {
            case DI_FORMAT_AUDIO:
               ReadPadded(ct->file, buf, DataLen, SeekPos);

               if(ct->RawAudioMSBFirst)
                  Endian_A16_Swap(buf, 588 * 2);
               break;

            case DI_FORMAT_MODE1:
               ReadPadded(ct->file, buf + 16, DataLen, SeekPos);
               encode_mode1_sector(lba + 150, buf);
               break;

            case DI_FORMAT_MODE1_RAW:
            case DI_FORMAT_MODE2_RAW:
            case DI_FORMAT_CDI_RAW:
               ReadPadded(ct->file, buf, DataLen, SeekPos);
               break;

            case DI_FORMAT_MODE2:
               ReadPadded(ct->file, buf + 16, DataLen, SeekPos);
               encode_mode2_sector(lba + 150, buf);
               break;


               // FIXME: M2F1, M2F2, does sub-header come before or after user data(standards say before, but I wonder
               // about cdrdao...).
            case DI_FORMAT_MODE2_FORM1:
               memset(buf, 0, 24);
               ReadPadded(ct->file, buf + 24, DataLen, SeekPos);
               //encode_mode2_form1_sector(lba + 150, buf);
               break;

            case DI_FORMAT_MODE2_FORM2:
               memset(buf, 0, 24);
               ReadPadded(ct->file, buf + 24, DataLen, SeekPos);
               //encode_mode2_form2_sector(lba + 150, buf);
               break;

         }

         if(ct->SubchannelMode)
            ReadPadded(ct->file, buf + 2352, 96, SeekPos + DataLen);
      }
   } // end if audible part of audio track read.

   return true;
}

bool CDAccess_Image::Read_Mode1_Data(uint8_t *buf, int32_t lba)
{
   const CDRFILE_TRACK_INFO *ct;

   if(lba >= total_sectors)
      return false;

   ct = &Tracks[FindTrack(lba)];

   if(ct->DIFormat != DI_FORMAT_MODE1 || ct->SubchannelMode || lba < (ct->LBA - ct->pregap_dv) || lba >= (ct->LBA + ct->sectors))
      return false;

   memset(buf + 2352, 0, 96);
   MakeSubPQ(lba, buf + 2352);
   ReadPadded(ct->file, buf + 16, 2048, ct->FileOffset + (int64_t)(lba - ct->LBA) * 2048);

   return true;
}

bool CDAccess_Image::Fast_Read_Raw_PW_TSRE(uint8_t* pwbuf, int32_t lba)
{
   int32_t track;

   if(lba >= total_sectors)
   {
      subpw_synth_leadout_lba(toc, lba, pwbuf);
      return(true);
   }

   memset(pwbuf, 0, 96);
   track = MakeSubPQ(lba, pwbuf);

   //
   // If TOC+BIN has embedded subchannel data, we can't fast-read(synthesize) it...
   //
   if(Tracks[track].SubchannelMode && lba >= (Tracks[track].LBA - Tracks[track].pregap_dv) && (lba < Tracks[track].LBA + Tracks[track].sectors))
      return(false);

   return(true);
}

// The tracks and the gaps around them leave no holes
int32_t CDAccess_Image::FindTrack(int32_t lba) const
{
   int32_t track;

   for(track = FirstTrack; track < LastTrack; track++)
   {
      if(lba >= (Tracks[track].LBA - Tracks[track].pregap_dv - Tracks[track].pregap) && lba < (Tracks[track].LBA + Tracks[track].sectors + Tracks[track].postgap))
         break;
   }

   return track;
}

//
// Note: this function makes use of the current contents(as in |=) in SubPWBuf.
//
int32_t CDAccess_Image::MakeSubPQ(int32_t lba, uint8_t *SubPWBuf) const
{
   uint8_t buf[0xC];
   int32_t track;
   uint32_t lba_relative;
   uint32_t ma, sa, fa;
   uint32_t m, s, f;
   uint8_t pause_or = 0x00;

   track = FindTrack(lba);

   if(lba < Tracks[track].LBA)
      lba_relative = Tracks[track].LBA - 1 - lba;
   else
      lba_relative = lba - Tracks[track].LBA;

   f = (lba_relative % 75);
   s = ((lba_relative / 75) % 60);
   m = (lba_relative / 75 / 60);

   fa = (lba + 150) % 75;
   sa = ((lba + 150) / 75) % 60;
   ma = ((lba + 150) / 75 / 60);

   uint8_t adr = 0x1; // Q channel data encodes position
   uint8_t control = Tracks[track].subq_control;

   // Handle pause(D7 of interleaved subchannel byte) bit, should be set to 1 when in pregap or postgap.
   if((lba < Tracks[track].LBA) || (lba >= Tracks[track].LBA + Tracks[track].sectors))
      pause_or = 0x80;

   // Handle pregap between audio->data track
   {
      int32_t pg_offset = (int32_t)lba - Tracks[track].LBA;

      // If we're more than 2 seconds(150 sectors) from the real "start" of the track/INDEX 01, and the track is a data track,
      // and the preceding track is an audio track, encode it as audio(by taking the SubQ control field from the preceding track).
      //
      // TODO: Look into how we're supposed to handle subq control field in the four combinations of track types(data/audio).
      //
      if(pg_offset < -150)
      {
         if((Tracks[track].subq_control & SUBQ_CTRLF_DATA) && (FirstTrack < track) && !(Tracks[track - 1].subq_control & SUBQ_CTRLF_DATA))
            control = Tracks[track - 1].subq_control;
      }
   }


   memset(buf, 0, 0xC);
   buf[0] = (adr << 0) | (control << 4);
   buf[1] = U8_to_BCD(track);

   // Index
   //if(lba < Tracks[track].LBA) // Index is 00 in pregap
   // buf[2] = U8_to_BCD(0x00);
   //else
   // buf[2] = U8_to_BCD(0x01);
   {
      int index = 0;

      for(int32_t i = 0; i < 100; i++)
      {
         if(lba >= Tracks[track].index[i])
            index = i;
      }
      buf[2] = U8_to_BCD(index);
   }

   // Track relative MSF address
   buf[3] = U8_to_BCD(m);
   buf[4] = U8_to_BCD(s);
   buf[5] = U8_to_BCD(f);

   buf[6] = 0; // Zerroooo

   // Absolute MSF address
   buf[7] = U8_to_BCD(ma);
   buf[8] = U8_to_BCD(sa);
   buf[9] = U8_to_BCD(fa);

   subq_generate_checksum(buf);

   if(!SubQReplaceMap.empty())
   {
      std::map<uint32_t, stl_array<uint8_t, 12> >::const_iterator it = SubQReplaceMap.find(LBA_to_ABA(lba));

      if(it != SubQReplaceMap.end())
         memcpy(buf, (void*)it->second.data(), 12);
   }

   for(int i = 0; i < 96; i++)
      SubPWBuf[i] |= (((buf[i >> 3] >> (7 - (i & 0x7))) & 1) ? 0x40 : 0x00) | pause_or;

   return track;
}

bool CDAccess_Image::Read_TOC(TOC *rtoc)
{
   *rtoc = toc;
   return true;
}

void CDAccess_Image::GenerateTOC(void)
{
   toc.Clear();

   toc.first_track = FirstTrack;
   toc.last_track = FirstTrack + NumTracks - 1;
   toc.disc_type = disc_type;

   for(int i = FirstTrack; i < FirstTrack + NumTracks; i++)
   {
      if(Tracks[i].DIFormat == DI_FORMAT_CDI_RAW)
      {
         toc.first_track = std::min<int>(99, i + 1);
         toc.last_track = std::max<int>(toc.first_track, toc.last_track);
      }

      toc.tracks[i].lba = Tracks[i].LBA;
      toc.tracks[i].adr = ADR_CURPOS;
      toc.tracks[i].control = Tracks[i].subq_control;
      toc.tracks[i].valid = true;
   }

   toc.tracks[100].lba = total_sectors;
   toc.tracks[100].adr = ADR_CURPOS;
   toc.tracks[100].control = Tracks[FirstTrack + NumTracks - 1].subq_control;
   toc.tracks[100].valid = true;
}
