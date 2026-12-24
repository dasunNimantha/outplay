#include "lyrics.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/util.h"

static int by_time(const void *a, const void *b) {
    int64_t x = ((const LyricLine *)a)->ms, y = ((const LyricLine *)b)->ms;
    return x < y ? -1 : x > y;
}

/* "[mm:ss]" or "[mm:ss.xx]" / "[mm:ss.xxx]" at text: its time, and where it ends; -1 if not one. */
static int64_t timestamp(const char *text, const char **end) {
    unsigned minutes = 0, seconds = 0;
    int used = 0;
    if (sscanf(text, "[%u:%u%n", &minutes, &seconds, &used) != 2) return -1;
    const char *p = text + used;
    int64_t fraction_ms = 0;
    if (*p == '.' || *p == ':') {
        p++;
        int digits = 0, value = 0;
        while (isdigit((unsigned char)*p) && digits < 3) value = value * 10 + (*p++ - '0'), digits++;
        while (isdigit((unsigned char)*p)) p++;
        fraction_ms = digits == 1 ? value * 100 : digits == 2 ? value * 10 : value;
    }
    if (*p != ']') return -1;
    *end = p + 1;
    return (int64_t)minutes * 60000 + seconds * 1000 + fraction_ms;
}

bool lyrics_parse(const char *text, Lyrics *out) {
    *out = (Lyrics){0};
    int capacity = 0;
    int64_t offset_ms = 0;
    char *copy = strdup(text), *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        int offset;
        if (sscanf(line, "[offset:%d]", &offset) == 1) {
            offset_ms = offset; /* positive: the lyrics come sooner */
            continue;
        }
        int64_t times[16];
        int time_count = 0;
        const char *rest = line, *end;
        for (int64_t ms; time_count < 16 && (ms = timestamp(rest, &end)) >= 0; rest = end) times[time_count++] = ms;
        if (!time_count) continue; /* [ar:...] and other tags, or untimed text */
        char *words = str_trim((char *)rest);
        for (int i = 0; i < time_count; i++) {
            if (out->count == capacity) {
                capacity = capacity ? capacity * 2 : 64;
                out->lines = realloc(out->lines, sizeof *out->lines * (size_t)capacity);
            }
            out->lines[out->count++] = (LyricLine){MAX(0, times[i] - offset_ms), strdup(words)};
        }
    }
    free(copy);
    if (out->count) qsort(out->lines, (size_t)out->count, sizeof *out->lines, by_time);
    return out->count > 0;
}

bool lyrics_load_for(const char *media_path, char *(*read)(const char *path, size_t *length), Lyrics *out) {
    *out = (Lyrics){0};
    const char *dot = strrchr(media_path, '.'), *slash = strrchr(media_path, '/');
    if (!dot || (slash && dot < slash)) return false;
    char *path = str_printf("%.*s.lrc", (int)(dot - media_path), media_path);
    char *text = read(path, NULL);
    free(path);
    bool ok = text && lyrics_parse(text, out);
    free(text);
    return ok;
}

int lyrics_line_at(const Lyrics *lyrics, int64_t ms) {
    int low = 0, high = lyrics->count - 1, found = -1;
    while (low <= high) {
        int middle = (low + high) / 2;
        if (lyrics->lines[middle].ms <= ms) found = middle, low = middle + 1;
        else high = middle - 1;
    }
    return found;
}

void lyrics_free(Lyrics *lyrics) {
    for (int i = 0; i < lyrics->count; i++) free(lyrics->lines[i].text);
    free(lyrics->lines);
    *lyrics = (Lyrics){0};
}
