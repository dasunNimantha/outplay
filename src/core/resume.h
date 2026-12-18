#pragma once
/* Where each file was left, kept in <data dir>/resume.json. */
#include <stdbool.h>
#include <stdint.h>

void resume_open(const char *path);
/* Milliseconds to resume at, or 0. */
int64_t resume_get(const char *location);
/* What is kept with a resume point besides the position. */
typedef struct {
    const char *title, *art; /* art: poster URL or path, may be NULL */
    int audio_stream, subtitle_stream; /* the chosen tracks (stream indices; -1 default, -2 subtitles off) */
} ResumeDetails;

/* Saves position_ms, or forgets the file when it was barely started or nearly finished. */
void resume_set(const char *location, const ResumeDetails *details, int64_t position_ms, int64_t duration_ms,
                int64_t now_epoch_ms);
/* The tracks chosen last time; false when there is no resume point. */
bool resume_tracks(const char *location, int *audio_stream, int *subtitle_stream);

typedef struct {
    char *location, *title, *art;
    int64_t position_ms, duration_ms;
} ResumeItem;

/* The most recently played unfinished files, newest first. Returns the count; free with resume_items_free. */
int resume_recent(ResumeItem *out, int max);
void resume_items_free(ResumeItem *items, int count);
void resume_close(void);
