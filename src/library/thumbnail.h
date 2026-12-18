#pragma once
/* Stills for files that have no artwork: a file's embedded cover (music, some videos), otherwise a
 * keyframe from about a tenth of the way in, scaled to fit max_w x max_h. Software decoding of one
 * keyframe only, so it stays cheap even for 4K HEVC. */
#include <stddef.h>

/* RGBA pixels (malloc'd) and their size, or NULL with a reason in error. */
unsigned char *thumbnail_grab(const char *path, int max_w, int max_h, int *w, int *h, char *error, size_t error_size);
