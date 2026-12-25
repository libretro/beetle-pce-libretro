#include <stdlib.h>
#include <string.h>

#include <array/array_storage.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <formats/rm3u.h>
#include <streams/file_stream.h>

#include "disc_list.h"

/* Of playlists in playlists. Keeps one that lists itself from going on. */
#define MAX_DEPTH 8

typedef struct
{
   char *path;
   char *label;
} disc_t;

static disc_t *discs;
static struct retro_array_size discs_size;

/* Takes over both strings, also when it fails */
static int append(char *path, char *label)
{
   if (!RETRO_ARRAY_RESERVE(disc_t, discs, discs_size, discs_size.count + 1))
   {
      free(path);
      free(label);
      return 0;
   }
   discs[discs_size.count].path    = path;
   discs[discs_size.count++].label = label;
   return 1;
}

static char *copy_string(const char *s)
{
   size_t size = strlen(s) + 1;
   char *copy  = (char*)malloc(size);
   if (copy)
      memcpy(copy, s, size);
   return copy;
}

static int is_absolute(const char *path)
{
   if (path[0] == '/' || path[0] == '\\')
      return 1;
#if defined(_WIN32) || defined(DOS)
   if (path[0] && path[1] == ':')
      return 1;
#endif
   return path_is_absolute(path);
}

/* An entry is relative to the playlist it is in */
static char *entry_path(const char *playlist, const char *path)
{
   const char *slash = is_absolute(path) ? NULL : find_last_slash(playlist);
   size_t dir_len    = slash ? (size_t)(slash + 1 - playlist) : 0;
   size_t size       = strlen(path) + 1;
   char *full        = (char*)malloc(dir_len + size);
   if (full)
   {
      memcpy(full, playlist, dir_len);
      memcpy(full + dir_len, path, size);
   }
   return full;
}

static int load_playlist(const char *path, unsigned depth)
{
   size_t i;
   rm3u_t *m3u;
   int64_t len = 0;
   void *data  = NULL;
   int ok      = 0;

   if (depth == MAX_DEPTH || !filestream_read_file(path, &data, &len))
      return 0;

   m3u = rm3u_init(path);
   ok  = m3u && rm3u_parse(m3u, (const char*)data);
   free(data);

   for (i = 0; ok && i < rm3u_get_size(m3u); i++)
   {
      char *full;
      rm3u_entry_t *entry;

      if (!rm3u_get_entry(m3u, i, &entry) || !entry->path
            || !(full = entry_path(path, entry->path)))
         ok = 0;
      else if (rm3u_is_m3u(full))
      {
         /* The others are still good without it */
         if (strcmp(full, path))
            load_playlist(full, depth + 1);
         free(full);
      }
      else
      {
         ok           = append(full, entry->label);
         entry->label = NULL;
      }
   }

   rm3u_free(m3u);
   return ok;
}

int disc_list_load(const char *path)
{
   char *copy;

   disc_list_clear();

   if (rm3u_is_m3u(path))
   {
      if (load_playlist(path, 0) && discs_size.count)
         return 1;
      disc_list_clear();
      return 0;
   }

   return (copy = copy_string(path)) && append(copy, NULL);
}

void disc_list_clear(void)
{
   size_t i;

   for (i = 0; i < discs_size.count; i++)
   {
      free(discs[i].path);
      free(discs[i].label);
   }
   RETRO_ARRAY_FREE(discs, discs_size);
}

unsigned disc_list_count(void)
{
   return (unsigned)discs_size.count;
}

const char *disc_list_path(unsigned index)
{
   return index < discs_size.count ? discs[index].path : NULL;
}

int disc_list_label(unsigned index, char *s, size_t len)
{
   const char *path = disc_list_path(index);

   if (!path || !len)
      return 0;

   if (discs[index].label)
      strlcpy(s, discs[index].label, len);
   else
   {
      strlcpy(s, path_basename(path), len);
      path_remove_extension(s);
   }
   return 1;
}

int disc_list_add(void)
{
   return append(NULL, NULL);
}

int disc_list_replace(unsigned index, const char *path)
{
   char *copy;

   if (index >= discs_size.count || !(copy = copy_string(path)))
      return 0;

   free(discs[index].path);
   free(discs[index].label);
   discs[index].path  = copy;
   discs[index].label = NULL;
   return 1;
}

void disc_list_remove(unsigned index)
{
   if (index >= discs_size.count)
      return;

   free(discs[index].path);
   free(discs[index].label);
   discs_size.count--;
   memmove(&discs[index], &discs[index + 1],
         (discs_size.count - index) * sizeof(*discs));
}
