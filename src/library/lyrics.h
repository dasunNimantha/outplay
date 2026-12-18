#pragma once
/* Synced lyrics from an .lrc file beside a song ("Song.mp3" → "Song.lrc"): "[01:23.45]text" lines,
 * several timestamps on one line, and an "[offset:+250]" tag in milliseconds. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int64_t ms;
    char *text;
} LyricLine;

typedef struct {
    LyricLine *lines; /* in time order */
    int count;
} Lyrics;

bool lyrics_parse(const char *text, Lyrics *out);
/* False when the song has no .lrc file (or it holds no timed lines). read: reads a whole file (local
   or on a share), NULL when there is none. */
bool lyrics_load_for(const char *media_path, char *(*read)(const char *path, size_t *length), Lyrics *out);
/* The line sung at ms: the last one starting at or before it, -1 before the first. */
int lyrics_line_at(const Lyrics *lyrics, int64_t ms);
void lyrics_free(Lyrics *lyrics);
