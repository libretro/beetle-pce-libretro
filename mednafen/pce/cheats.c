#include <stdlib.h>

#include "cheats.h"

#define ADDR_MAX 0x1fffff

static cheat_patch_t *patches;
static size_t         num_patches;
static size_t         max_patches;

static const char *skip_blanks(const char *s)
{
   while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
      s++;
   return s;
}

/* Returns what follows the number, or NULL if there is none or it is above
 * the limit */
static const char *read_hex(const char *s, uint32_t max, uint32_t *value)
{
   uint32_t v = 0;
   int digits = 0;

   for (s = skip_blanks(s); ; s++, digits++)
   {
      unsigned c = (unsigned char)*s;
      if (c >= '0' && c <= '9')
         c -= '0';
      else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f')
         c  = (c | 0x20) - 'a' + 10;
      else
         break;
      v = (v << 4) | c;
      if (v > max)
         return NULL;
   }

   *value = v;
   return digits ? skip_blanks(s) : NULL;
}

static void remove_index(unsigned index)
{
   size_t i;
   size_t kept = 0;

   for (i = 0; i < num_patches; i++)
      if (patches[i].index != index)
         patches[kept++] = patches[i];
   num_patches = kept;
}

static int add_patch(unsigned index, uint32_t addr, uint32_t value)
{
   if (num_patches == max_patches)
   {
      size_t max         = max_patches ? max_patches * 2 : 32;
      cheat_patch_t *mem = (cheat_patch_t*)realloc(patches,
            max * sizeof(*mem));
      if (!mem)
         return 0;
      patches            = mem;
      max_patches        = max;
   }

   patches[num_patches].addr  = addr;
   patches[num_patches].index = index;
   patches[num_patches].value = (uint8_t)value;
   num_patches++;
   return 1;
}

int cheats_set(unsigned index, const char *code)
{
   remove_index(index);

   if (!code)
      return 1;

   for (;;)
   {
      uint32_t addr, value;

      if (     !(code = read_hex(code, 0xffffff, &addr)) || *code != ':'
            || !(code = read_hex(code + 1, 0xff, &value))
            || (*code && *code != '+'))
         break;

      if (addr > ADDR_MAX)
         addr = ((addr >> 16) << 13) | (addr & 0x1fff);

      if (!add_patch(index, addr, value))
         break;

      if (!*code)
         return 1;
      code++;
   }

   remove_index(index);
   return 0;
}

void cheats_clear(void)
{
   free(patches);
   patches     = NULL;
   num_patches = 0;
   max_patches = 0;
}

const cheat_patch_t *cheats_get(size_t *count)
{
   *count = num_patches;
   return patches;
}
