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

#include <string.h>

#include "mednafen.h"
#include "state.h"

static int smem_read(StateMem *st, void *buffer, uint32_t len)
{
   if (len > st->len - st->loc)
      return 0;

   memcpy(buffer, st->data + st->loc, len);
   st->loc += len;
   return 1;
}

static int smem_skip(StateMem *st, uint32_t len)
{
   if (len > st->len - st->loc)
      return 0;

   st->loc += len;
   return 1;
}

static int smem_read32le(StateMem *st, uint32_t *b)
{
   uint8_t s[4];

   if (!smem_read(st, s, 4))
      return 0;

   *b = MDFN_de32lsb(s);
   return 1;
}

/* Never writes past the caller's buffer, but keeps counting, so that a pass
 * without one measures the state and a short one is recognised by st->len. */
static void smem_write(StateMem *st, const void *buffer, uint32_t len)
{
   if ((len + st->loc) <= st->capacity)
      memcpy(st->data + st->loc, buffer, len);

   st->loc += len;

   if (st->loc > st->len)
      st->len = st->loc;
}

static void smem_write32le(StateMem *st, uint32_t b)
{
   uint8_t s[4];
   MDFN_en32lsb(s, b);
   smem_write(st, s, 4);
}

#ifdef MSB_FIRST
/* To little endian and back are the same swap */
static void swap_field(const SFORMAT *sf, void *v)
{
   if (sf->flags & MDFNSTATE_RLSB64)
      Endian_A64_NE_to_LE(v, sf->size / sizeof(uint64_t));
   else if (sf->flags & MDFNSTATE_RLSB32)
      Endian_A32_NE_to_LE(v, sf->size / sizeof(uint32_t));
   else if (sf->flags & MDFNSTATE_RLSB16)
      Endian_A16_NE_to_LE(v, sf->size / sizeof(uint16_t));
   else if (sf->flags & MDFNSTATE_RLSB)
      Endian_V_NE_to_LE(v, sf->size);
}
#else
#define swap_field(sf, v)
#endif

static void write_fields(StateMem *st, const SFORMAT *sf)
{
   for (; sf->name; sf++)
   {
      uint8_t name_len;
      void *v = sf->v;

      if (!sf->size || !sf->v)
         continue;

      if (sf->flags & MDFNSTATE_LEND)
         v = ((state_lend_t*)v)->v;

      name_len = (uint8_t)strlen(sf->name);

      smem_write(st, &name_len, 1);
      smem_write(st, sf->name, name_len);
      smem_write32le(st, sf->size);

      swap_field(sf, v);

      /* One byte each in a state, whatever they are here */
      if ((sf->flags & MDFNSTATE_BOOL) && sizeof(bool) != 1)
      {
         uint32_t i;
         for (i = 0; i < sf->size; i++)
         {
            uint8_t b = ((const bool*)v)[i];
            smem_write(st, &b, 1);
         }
      }
      else
         smem_write(st, v, sf->size);

      swap_field(sf, v);
   }
}

static void write_section(StateMem *st, const char *name, const SFORMAT *sf)
{
   char header[32];
   uint32_t start, end;
   size_t len = strlen(name);

   memset(header, 0, sizeof(header));
   memcpy(header, name, (len < sizeof(header)) ? len : sizeof(header));

   smem_write(st, header, sizeof(header));
   smem_write32le(st, 0);       /* Its size, once it is known */

   start   = st->loc;
   write_fields(st, sf);
   end     = st->loc;

   st->loc = start - 4;
   smem_write32le(st, end - start);
   st->loc = end;
}

static int is_field(const SFORMAT *sf, const char *name, uint32_t len)
{
   return sf->size && sf->v && strlen(sf->name) == len
      && !memcmp(sf->name, name, len);
}

static int read_fields(StateMem *st, const SFORMAT *list, uint32_t size)
{
   uint32_t end;
   const SFORMAT *next = list; /* They normally come in the order listed */

   if (size > st->len - st->loc)
      return 0;

   end = st->loc + size;

   while (st->loc < end)
   {
      const SFORMAT *sf;
      const char *name;        /* Stays in the state, and is not terminated */
      uint8_t name_len;
      uint32_t recorded_size;

      if (!smem_read(st, &name_len, 1))
         return 0;

      name = (const char*)st->data + st->loc;

      if (!smem_skip(st, name_len) || !smem_read32le(st, &recorded_size))
         return 0;

      while (next->name && !next->size)
         next++;

      if (next->name && is_field(next, name, name_len))
         sf = next;
      else
         for (sf = list; sf->name && !is_field(sf, name, name_len); sf++);

      if (sf->name)
         next = sf + 1;

      if (!sf->name || recorded_size != sf->size)
      {
         if (!smem_skip(st, recorded_size))
            return 0;
         continue;
      }

      if (sf->flags & MDFNSTATE_LEND)
      {
         ((state_lend_t*)sf->v)->lent = st->data + st->loc;
         if (!smem_skip(st, recorded_size))
         {
            ((state_lend_t*)sf->v)->lent = NULL;
            return 0;
         }
         continue;
      }

      if (!smem_read(st, sf->v, recorded_size))
         return 0;

      /* From the last, in case that they are larger here */
      if (sf->flags & MDFNSTATE_BOOL)
      {
         uint32_t i;
         for (i = recorded_size; i--; )
            ((bool*)sf->v)[i] = ((const uint8_t*)sf->v)[i] != 0;
      }

      swap_field(sf, sf->v);
   }

   return st->loc == end;
}

bool MDFNSS_HasSection(const StateMem *st, const char *name)
{
   char header[32];
   uint32_t size;
   StateMem at = *st;

   while (smem_read(&at, header, sizeof(header)) && smem_read32le(&at, &size))
   {
      if (!strncmp(header, name, sizeof(header)))
         return true;
      if (!smem_skip(&at, size))
         break;
   }

   return false;
}

int MDFNSS_StateAction(StateMem *st, int load, int data_only, SFORMAT *sf,
      const char *name, bool optional)
{
   uint32_t start;
   char header[32];

   if (!load)
   {
      write_section(st, name, sf);
      return 1;
   }

   start = st->loc;

   while (smem_read(st, header, sizeof(header)))
   {
      uint32_t size;

      if (!smem_read32le(st, &size))
         return 0;

      if (!strncmp(header, name, sizeof(header)))
      {
         if (!read_fields(st, sf, size))
            return 0;
         st->loc = start;
         return 1;
      }

      if (!smem_skip(st, size))
         return 0;
   }

   st->loc = start;
   return optional;
}

size_t MDFNSS_FieldSize(const char *name, size_t size)
{
   return 1 + strlen(name) + 4 + size;
}

int MDFNSS_SaveSM(StateMem *st)
{
   uint8_t header[32];
   uint32_t end;

   memset(header, 0, sizeof(header));
   memcpy(header, "MDFNSVST", 8);

   MDFN_en32lsb(header + 16, MEDNAFEN_VERSION_NUMERIC);
   smem_write(st, header, sizeof(header));

   if (!StateAction(st, 0, 0))
      return 0;

   end     = st->loc;
   st->loc = 16 + 4;
   smem_write32le(st, end);
   st->loc = end;

   return 1;
}

int MDFNSS_LoadSM(StateMem *st)
{
   uint8_t header[32];
   uint32_t recorded_len;

   if (!smem_read(st, header, sizeof(header)))
      return 0;

   if (     memcmp(header, "MEDNAFENSVESTATE", 16)
         && memcmp(header, "MDFNSVST", 8))
      return 0;

   /* What comes after the state is padding */
   recorded_len = MDFN_de32lsb(header + 20);
   if (recorded_len >= sizeof(header) && recorded_len < st->len)
      st->len = recorded_len;

   return StateAction(st, MDFN_de32lsb(header + 16), 0);
}
