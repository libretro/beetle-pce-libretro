#include <stdlib.h>
#include <string.h>

#include <formats/rvorbis.h>

#include "vorbis_file.h"

#define WINDOW_BYTES    16384
#define PAGE_HEADER_MAX (27 + 255)
#define PAGE_MAX        (PAGE_HEADER_MAX + 255 * 255)
#define NO_GRANULE      (~(uint64_t)0)

/* More than a page can decode past its granule: a quarter of the largest
 * block */
#define OVERHANG_MAX    2048

/* Read through in one go rather than bisected further */
#define BISECT_MIN      32768

#define PAGE_CONTINUED  0x01
#define PAGE_FIRST      0x02

/* A file may hold several streams, one after the other */
struct link
{
   int64_t  start;
   int64_t  end;
   uint64_t frames;
   uint32_t serial;
};

struct page
{
   int64_t  start;
   int64_t  next;
   uint64_t granule;
   uint32_t serial;
   unsigned packets;   /* that both begin and end here */
   uint8_t  flags;
   uint8_t  vorbis;    /* starts with a Vorbis identification header */
};

struct vorbis_file
{
   vorbis_file_read_t read;
   void              *ud;
   const uint8_t     *mem;
   int64_t            size;
   rvorbis_stream_t  *stream;
   struct link       *links;
   unsigned           num_links;
   uint64_t           frames;
   int                channels;
   int64_t            pos;       /* next byte for the decoder */
   int64_t            win_start;
   size_t             win_len;
   uint8_t            win[WINDOW_BYTES];
};

/* Lends the bytes at an offset: at least want of them, or what is left */
static const uint8_t *vf_view(vorbis_file_t *v, int64_t offset, size_t want,
      size_t *avail)
{
   size_t at = 0;

   *avail = 0;
   if (offset < 0 || offset >= v->size)
      return NULL;

   if (v->mem)
   {
      int64_t left = v->size - offset;
      *avail       = left > 0x40000000 ? 0x40000000 : (size_t)left;
      return v->mem + offset;
   }

   if (offset >= v->win_start && offset < v->win_start + (int64_t)v->win_len)
      at = (size_t)(offset - v->win_start);

   if (offset < v->win_start || v->win_len - at < want
         || offset >= v->win_start + (int64_t)v->win_len)
   {
      at           = 0;
      v->win_start = offset;
      v->win_len   = 0;
      while (v->win_len < want)
      {
         size_t got = v->read(v->ud, v->win + v->win_len,
               WINDOW_BYTES - v->win_len, offset + (int64_t)v->win_len);
         if (!got || got > WINDOW_BYTES - v->win_len)
            break;
         v->win_len += got;
      }
   }

   *avail = v->win_len - at;
   return *avail ? v->win + at : NULL;
}

/* The page at an offset. A capture pattern inside a packet is told apart by
 * the header, and by what follows the page. */
static int vf_page_at(vorbis_file_t *v, int64_t offset, struct page *pg)
{
   size_t         avail;
   unsigned       i, segs;
   const uint8_t *h = vf_view(v, offset, PAGE_HEADER_MAX + 7, &avail);

   if (!h || avail < 27 || memcmp(h, "OggS", 4) || h[4] || (h[5] & ~0x07))
      return 0;
   segs = h[26];
   if (avail < 27 + segs)
      return 0;

   pg->start   = offset;
   pg->next    = offset + 27 + segs;
   pg->flags   = h[5];
   pg->granule = 0;
   pg->serial  = 0;
   pg->packets = 0;
   pg->vorbis  = avail >= 27 + segs + 7
      && !memcmp(h + 27 + segs, "\001vorbis", 7);
   for (i = 0; i < 8; i++)
      pg->granule |= (uint64_t)h[6 + i] << (8 * i);
   for (i = 0; i < 4; i++)
      pg->serial  |= (uint32_t)h[14 + i] << (8 * i);
   for (i = 0; i < segs; i++)
   {
      pg->next += h[27 + i];
      if (h[27 + i] < 255)
         pg->packets++;
   }
   if ((pg->flags & PAGE_CONTINUED) && pg->packets)
      pg->packets--;

   if (pg->next > v->size)
      return 0;
   if (v->size - pg->next >= 4)
   {
      const uint8_t *n = vf_view(v, pg->next, 4, &avail);
      if (!n || avail < 4 || memcmp(n, "OggS", 4))
         return 0;
   }
   return 1;
}

/* The first page that starts in [offset, end) */
static int vf_next_page(vorbis_file_t *v, int64_t offset, int64_t end,
      struct page *pg)
{
   while (offset < end)
   {
      size_t         avail;
      const uint8_t *hit;
      const uint8_t *p = vf_view(v, offset, 1, &avail);

      if (!p)
         return 0;
      if ((int64_t)avail > end - offset)
         avail = (size_t)(end - offset);
      if (!(hit = (const uint8_t*)memchr(p, 'O', avail)))
      {
         offset += avail;
         continue;
      }
      offset += hit - p;
      if (vf_page_at(v, offset, pg))
         return 1;
      offset++;
   }
   return 0;
}

static struct link *vf_add_link(vorbis_file_t *v, const struct page *pg)
{
   struct link *links = (struct link*)realloc(v->links,
         (v->num_links + 1) * sizeof(*links));

   if (!links)
      return NULL;
   v->links      = links;
   links        += v->num_links++;
   links->start  = pg->start;
   links->end    = v->size;
   links->frames = 0;
   links->serial = pg->serial;
   return links;
}

/* Finds the streams and their lengths, from page headers alone */
static int vf_find_links(vorbis_file_t *v)
{
   struct page  pg;
   struct link *link = NULL;
   int64_t      offset;
   int64_t      back;
   int          heads = 1;

   for (offset = 0; vf_next_page(v, offset, v->size, &pg); offset = pg.next)
   {
      if (!(pg.flags & PAGE_FIRST))
         return 0;
      if (pg.vorbis)
         break;
   }
   if (offset >= v->size || !pg.vorbis || !(link = vf_add_link(v, &pg)))
      return 0;

   /* The last page usually belongs to the first stream, and has its length */
   for (back = PAGE_MAX; ; back *= 2)
   {
      int64_t from = v->size > back ? v->size - back : 0;
      int     last = 0;

      for (offset = from; vf_next_page(v, offset, v->size, &pg);
            offset = pg.next)
      {
         if ((last = (pg.serial == link->serial)) && pg.granule != NO_GRANULE)
            link->frames = pg.granule;
      }
      if (last && link->frames)
         return 1;
      if (!from || (offset > from && !last))
         break;
   }

   /* It does not: walk all of them */
   link->frames = 0;
   for (offset = link->start; vf_next_page(v, offset, v->size, &pg);
         offset = pg.next)
   {
      if (!(pg.flags & PAGE_FIRST))
         heads = 0;
      else if (!heads && pg.vorbis)
      {
         link->end = pg.start;
         if (!(link = vf_add_link(v, &pg)))
            return 0;
         heads     = 1;
      }
      if (pg.serial == link->serial && pg.granule != NO_GRANULE)
         link->frames = pg.granule;
   }
   return 1;
}

/* Runs the decoder over what there is in the window */
static int vf_step(vorbis_file_t *v, size_t *wrote)
{
   size_t         avail;
   size_t         used = 0;
   const uint8_t *in   = vf_view(v, v->pos, 1, &avail);
   int            ret;

   *wrote  = 0;
   rvorbis_stream_set_in(v->stream, in, avail);
   ret     = rvorbis_stream_process(v->stream, &used, wrote);
   v->pos += used;

   if (ret == RVORBIS_STREAM_ERROR || ret == RVORBIS_STREAM_EOS)
      return 0;
   /* Out of input, and nothing left to drain */
   if (ret == RVORBIS_STREAM_NEED_IN && !used && !*wrote)
      return 0;
   return 1;
}

/* Reads the setup headers of a stream */
static int vf_open_link(vorbis_file_t *v, const struct link *link)
{
   size_t wrote;

   v->pos = link->start;
   rvorbis_stream_set_out_s16(v->stream, NULL, 0);
   while (!rvorbis_stream_info(v->stream, NULL))
   {
      if (!vf_step(v, &wrote) || v->pos >= link->end)
         return rvorbis_stream_info(v->stream, NULL);
   }
   return 1;
}

vorbis_file_t *vorbis_file_open(vorbis_file_read_t read, void *ud,
      const uint8_t *mem, int64_t size)
{
   rvorbis_info   info;
   unsigned       i;
   vorbis_file_t *v = (vorbis_file_t*)malloc(sizeof(*v));

   if (!v)
      return NULL;

   /* All but the window */
   memset(v, 0, offsetof(vorbis_file_t, win));
   v->read = read;
   v->ud   = ud;
   v->mem  = mem;
   v->size = size;

   if (     !vf_find_links(v)
         || !(v->stream = rvorbis_stream_new())
         || !vf_open_link(v, &v->links[0])
         || !rvorbis_stream_info(v->stream, &info)
         || info.channels < 1 || info.channels > 2)
   {
      vorbis_file_close(v);
      return NULL;
   }

   v->channels = info.channels;
   for (i = 0; i < v->num_links; i++)
      v->frames += v->links[i].frames;
   return v;
}

void vorbis_file_close(vorbis_file_t *v)
{
   if (!v)
      return;
   rvorbis_stream_free(v->stream);
   free(v->links);
   free(v);
}

uint64_t vorbis_file_frames(const vorbis_file_t *v)
{
   return v->frames;
}

/* Where to start decoding to reach a frame with the least of it: the last
 * page that is sure to end before it, and has a packet to prime the overlap.
 * 0 if that is the head of the stream. */
static int64_t vf_page_before(vorbis_file_t *v, const struct link *link,
      uint64_t frame, uint64_t *ends)
{
   int64_t lo    = link->start;
   int64_t hi    = link->end;
   int64_t start = 0;

   *ends = 0;
   if (frame < OVERHANG_MAX)
      return 0;
   frame -= OVERHANG_MAX;

   while (lo < hi)
   {
      struct page pg;
      int64_t     mid   = hi - lo > BISECT_MIN ? lo + (hi - lo) / 2 : lo;
      int         found = vf_next_page(v, mid, hi, &pg);

      while (found && (pg.serial != link->serial
               || pg.granule == NO_GRANULE || !pg.packets))
         found = vf_next_page(v, pg.next, hi, &pg);

      if (found && pg.granule <= frame)
      {
         start = pg.granule ? pg.start : 0;
         *ends = pg.granule;
         lo    = pg.next;
      }
      else
         hi    = mid;
   }
   return start;
}

int vorbis_file_seek(vorbis_file_t *v, uint64_t frame)
{
   const struct link *link = v->links;
   int64_t            start;
   uint64_t           ends;

   if (frame >= v->frames)
      return 0;
   while (frame >= link->frames)
   {
      frame -= link->frames;
      link++;
   }

   /* Any of the streams may be the one being decoded */
   if (v->num_links > 1)
   {
      rvorbis_stream_reuse(v->stream);
      if (!vf_open_link(v, link))
         return 0;
   }

   if ((start = vf_page_before(v, link, frame, &ends)))
   {
      rvorbis_stream_reset(v->stream);
      v->pos = start;
      for (;;)
      {
         size_t   wrote;
         uint64_t want = frame - ends;

         /* The position is known from the end of that page on, and not
          * before: until then, no more than would still not pass the frame */
         if (rvorbis_stream_pos_known(v->stream))
         {
            uint64_t at = rvorbis_stream_tell(v->stream);
            if (at == frame)
               return 1;
            if (at > frame)
               break;
            want = frame - at;
         }
         if (want > 1024)
            want = 1024;
         rvorbis_stream_set_out_skip(v->stream, (size_t)want);
         if (!vf_step(v, &wrote))
            break;
      }
   }

   /* From the head, which always leads there */
   rvorbis_stream_rewind(v->stream);
   v->pos = link->start;
   while (frame)
   {
      size_t wrote;
      rvorbis_stream_set_out_skip(v->stream,
            frame > 1024 ? 1024 : (size_t)frame);
      if (!vf_step(v, &wrote))
         return 0;
      frame -= wrote;
   }
   return 1;
}

size_t vorbis_file_read(vorbis_file_t *v, int16_t *out, size_t frames)
{
   size_t done = 0;

   while (done < frames)
   {
      size_t   i, wrote;
      size_t   left = frames - done;
      int16_t *dst  = out + done * 2;
      /* Mono goes to the back half, and is spread out from there */
      int16_t *src  = v->channels == 1 ? dst + left : dst;
      int      more;

      rvorbis_stream_set_out_s16(v->stream, src, left);
      more = vf_step(v, &wrote);
      if (src != dst)
      {
         for (i = 0; i < wrote; i++)
         {
            const int16_t s = src[i];
            dst[i * 2 + 0]  = s;
            dst[i * 2 + 1]  = s;
         }
      }
      done += wrote;
      if (!more)
         break;
   }
   return done;
}
