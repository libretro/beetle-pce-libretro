#ifndef __MDFN_CDACCESS_IMAGE_H
#define __MDFN_CDACCESS_IMAGE_H

#include <map>
#include <string>

#include "CDUtility.h"

class Stream;
class CDAFReader;

/* A file that tracks are in */
struct CDRFILE_FILE
{
   std::string name;
   Stream *fp;
   CDAFReader *AReader;	/* Ogg Vorbis, NULL if samples or sectors are read directly */
   int64_t start;	/* What there is of them, past the header of a WAV file */
   int64_t end;
   bool wav;
};

struct CDRFILE_TRACK_INFO
{
   int32_t LBA;

   uint32_t DIFormat;
   uint8_t subq_control;

   int32_t pregap;
   int32_t pregap_dv;

   int32_t postgap;

   int32_t index[100];

   int32_t sectors;	// Not including pregap sectors!
   const CDRFILE_FILE *file;
   bool FirstFileInstance;
   bool RawAudioMSBFirst;
   int64_t FileOffset;
   unsigned int SubchannelMode;
};

template<typename T, size_t N>
class stl_array {
   T m_data[N];
   public:
   T* begin()              { return m_data; }
   T* end()                { return m_data + N; }
   T& operator[](size_t i) { return m_data[i]; }
   size_t size()           { return N; }
   bool empty()            { return N == 0; }
   T* data()               { return m_data; }

   const T* begin() const  { return m_data; }
   const T*   end() const  { return m_data + N; }
   const T& operator[](size_t i) const { return m_data[i]; }
   const T*  data() const  { return m_data; }
};

class CDAccess_Image : public CDAccess
{
   public:

      CDAccess_Image(const std::string& path, bool image_memcache);
      virtual ~CDAccess_Image();

      virtual bool Read_Raw_Sector(uint8_t *buf, int32_t lba);

      virtual bool Read_Mode1_Data(uint8_t *buf, int32_t lba);

      virtual bool Fast_Read_Raw_PW_TSRE(uint8_t* pwbuf, int32_t lba);

      virtual bool Read_TOC(TOC *toc);

   private:

      int32_t NumTracks;
      int32_t FirstTrack;
      int32_t LastTrack;
      int32_t total_sectors;
      uint8_t disc_type;
      CDRFILE_TRACK_INFO Tracks[100]; // Track #0(HMM?) through 99
      TOC toc;

      int32_t NumFiles;
      CDRFILE_FILE Files[99];

      std::map<uint32_t, stl_array<uint8_t, 12> > SubQReplaceMap;

      std::string base_dir;

      bool ImageOpen(const std::string& path, bool image_memcache);
      bool LoadSBI(const std::string& sbi_path);
      void GenerateTOC(void);

      const CDRFILE_FILE *OpenFile(const std::string &path, bool image_memcache, bool decode);

      int32_t FindTrack(int32_t lba) const;

      // MakeSubPQ will OR the simulated P and Q subchannel data into SubPWBuf.
      int32_t MakeSubPQ(int32_t lba, uint8_t *SubPWBuf) const;

      bool ParseTOCFileLineInfo(CDRFILE_TRACK_INFO *track, const int tracknum, const std::string &filename, const char *binoffset, const char *msfoffset, const char *length, bool image_memcache);
      int32_t GetSectorCount(const CDRFILE_TRACK_INFO *track) const;
};


#endif
