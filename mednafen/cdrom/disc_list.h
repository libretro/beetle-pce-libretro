#ifndef __MDFN_DISC_LIST_H
#define __MDFN_DISC_LIST_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The discs that can go in the drive. None of them is opened here. */

/* Takes a disc image, or the ones in an M3U playlist and in those it lists.
 * Returns 0 if that leaves no disc. */
int disc_list_load(const char *path);

void disc_list_clear(void);

unsigned disc_list_count(void);

/* NULL if there is no such disc, or no image for it yet.
 * Good until the list changes. */
const char *disc_list_path(unsigned index);

/* From the playlist, or the name of the file */
int disc_list_label(unsigned index, char *s, size_t len);

/* Adds a disc without an image */
int disc_list_add(void);

int disc_list_replace(unsigned index, const char *path);

/* The ones after it move up */
void disc_list_remove(unsigned index);

#ifdef __cplusplus
}
#endif

#endif
