#include "entries.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../core/util.h"

Entry *entry_list_add(EntryList *list, EntryKind kind, const char *name, const char *location) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity ? list->capacity * 2 : 32;
        list->items = realloc(list->items, sizeof *list->items * (size_t)list->capacity);
    }
    Entry *entry = &list->items[list->count++];
    *entry = (Entry){.kind = kind, .name = xstrdup(name), .location = xstrdup(location), .size_bytes = -1,
                     .duration_ms = -1, .child_count = -1, .free_bytes = -1, .source_index = -1};
    return entry;
}

static void entry_free(Entry *entry) {
    free(entry->name);
    free(entry->location);
    free(entry->control_url);
    free(entry->art);
    free(entry->synopsis);
    free(entry->facts);
    free(entry->cast);
}

void entry_list_free(EntryList *list) {
    for (int i = 0; i < list->count; i++) entry_free(&list->items[i]);
    free(list->items);
    *list = (EntryList){0};
}

void entry_list_remove(EntryList *list, int index) {
    entry_free(&list->items[index]);
    memmove(&list->items[index], &list->items[index + 1], sizeof *list->items * (size_t)(--list->count - index));
}

int natural_compare(const char *a, const char *b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0') a++;
            while (*b == '0') b++;
            const char *a_digits = a, *b_digits = b;
            while (isdigit((unsigned char)*a)) a++;
            while (isdigit((unsigned char)*b)) b++;
            size_t a_length = (size_t)(a - a_digits), b_length = (size_t)(b - b_digits);
            if (a_length != b_length) return a_length < b_length ? -1 : 1;
            int digits = strncmp(a_digits, b_digits, a_length);
            if (digits) return digits;
            continue;
        }
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++, b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static int kind_rank(EntryKind kind) { return kind == ENTRY_FOLDER || kind == ENTRY_DRIVE || kind == ENTRY_SERVER || kind == ENTRY_SHARE ? 0 : 1; }

static int compare_entries(const void *left, const void *right) {
    const Entry *a = left, *b = right;
    if (kind_rank(a->kind) != kind_rank(b->kind)) return kind_rank(a->kind) - kind_rank(b->kind);
    return natural_compare(a->name, b->name);
}

void entry_list_sort(EntryList *list) {
    if (list->count > 1) qsort(list->items, (size_t)list->count, sizeof *list->items, compare_entries);
}

MediaType media_type_of(const char *filename) {
    static const char *const VIDEO[] = {"mkv", "mp4", "m4v", "avi", "mov", "wmv", "ts", "m2ts", "mts", "webm", "flv",
                                        "mpg", "mpeg", "vob", "ogv", "3gp", "divx", "rmvb", "asf", "m2v", "mxf"};
    static const char *const AUDIO[] = {"mp3", "flac", "m4a", "aac", "ogg", "opus", "wav", "wma", "ac3", "dts",
                                        "mka", "alac", "ape", "wv", "aiff", "eac3", "thd"};
    const char *dot = strrchr(filename, '.');
    if (!dot || dot == filename) return MEDIA_NONE;
    const char *extension = dot + 1;
    for (size_t i = 0; i < ARRAY_LEN(VIDEO); i++)
        if (strcasecmp(extension, VIDEO[i]) == 0) return MEDIA_VIDEO;
    for (size_t i = 0; i < ARRAY_LEN(AUDIO); i++)
        if (strcasecmp(extension, AUDIO[i]) == 0) return MEDIA_AUDIO;
    /* the formats library/picture.c reads */
    static const char *const PHOTO[] = {"jpg", "jpeg", "jpe", "png", "gif", "bmp", "webp", "tif", "tiff", "heic", "heif", "avif"};
    for (size_t i = 0; i < ARRAY_LEN(PHOTO); i++)
        if (strcasecmp(extension, PHOTO[i]) == 0) return MEDIA_PHOTO;
    if (strcasecmp(extension, "pdf") == 0) return MEDIA_DOCUMENT;
    return MEDIA_NONE;
}

void format_size(int64_t bytes, char *out, int size) {
    static const char *const UNITS[] = {"B", "KB", "MB", "GB", "TB"};
    double value = (double)bytes;
    int unit = 0;
    while (value >= 1000 && unit < 4) value /= 1000, unit++;
    if (unit == 0) snprintf(out, (size_t)size, "%lld B", (long long)bytes);
    else snprintf(out, (size_t)size, value < 10 ? "%.1f %s" : "%.0f %s", value, UNITS[unit]);
}

static bool is_release_tag(const char *word, size_t length) {
    static const char *const TAGS[] = {"2160p", "1080p", "1080i", "720p", "576p", "480p", "4k", "uhd", "x264", "x265",
                                       "h264", "h265", "hevc", "avc", "bluray", "blu-ray", "bdrip", "brrip", "webrip",
                                       "web-dl", "webdl", "web", "hdtv", "dvdrip", "remux", "hdr", "hdr10", "dv",
                                       "10bit", "aac", "ac3", "dts", "ddp5", "atmos", "proper", "repack", "extended"};
    for (size_t i = 0; i < ARRAY_LEN(TAGS); i++)
        if (strlen(TAGS[i]) == length && strncasecmp(word, TAGS[i], length) == 0) return true;
    return false;
}

static void tidy_spaces(char *s) {
    char *out = s;
    bool space = true; /* drops leading spaces */
    for (char *p = s; *p; p++) {
        if (*p == ' ') {
            if (!space) *out++ = ' ';
            space = true;
        } else {
            *out++ = *p;
            space = false;
        }
    }
    while (out > s && out[-1] == ' ') out--;
    *out = 0;
    /* trailing separators left by the cut, like "Name -" or "Name ·" */
    for (;;) {
        if (out > s && (out[-1] == '-' || out[-1] == ' ' || out[-1] == '[' || out[-1] == '(')) *--out = 0;
        else if (out - s >= 2 && out[-2] == '\xC2' && out[-1] == '\xB7') out -= 2, *out = 0;
        else break;
    }
}

void display_name(const char *filename, char *title, int title_size, char *episode, int episode_size) {
    char name[512];
    snprintf(name, sizeof name, "%s", filename);
    char *dot = strrchr(name, '.');
    if (dot && dot != name && media_type_of(name) != MEDIA_NONE) *dot = 0;
    bool spaced = strchr(name, ' ') != NULL;
    for (char *p = name; *p; p++)
        if (*p == '_' || (*p == '.' && !spaced)) *p = ' ';
    episode[0] = 0;
    /* SxxEyy marks an episode: what is before it is the show, what follows (up to tags) its title */
    for (char *p = name; *p; p++) {
        unsigned season, number;
        int consumed = 0;
        bool at_word = p == name || p[-1] == ' ' || p[-1] == '-';
        if (!at_word || (p[0] != 'S' && p[0] != 's') || sscanf(p + 1, "%2u%*[eE]%3u%n", &season, &number, &consumed) != 2)
            continue;
        char *after = p + 1 + consumed;
        while (*after == ' ' || *after == '-') after++;
        char episode_title[256] = "";
        for (const char *word = after; *word;) {
            const char *end = strchr(word, ' ');
            size_t length = end ? (size_t)(end - word) : strlen(word);
            if (is_release_tag(word, length)) break;
            size_t used = strlen(episode_title);
            snprintf(episode_title + used, sizeof episode_title - used, "%s%.*s", used ? " " : "", (int)length, word);
            word = end ? end + 1 : word + length;
        }
        tidy_spaces(episode_title);
        snprintf(episode, (size_t)episode_size, "Season %u · Episode %u%s%s", season, number, episode_title[0] ? " · " : "",
                 episode_title);
        *p = 0;
        break;
    }
    /* cut at the first release tag or a year in brackets */
    for (char *word = name; *word;) {
        char *end = strchr(word, ' ');
        size_t length = end ? (size_t)(end - word) : strlen(word);
        char *bare = word;
        while (*bare == '[' || *bare == '(') bare++;
        size_t bare_length = length - (size_t)(bare - word);
        while (bare_length && (bare[bare_length - 1] == ']' || bare[bare_length - 1] == ')')) bare_length--;
        if (word != name && is_release_tag(bare, bare_length)) {
            *word = 0;
            break;
        }
        word = end ? end + 1 : word + length;
    }
    tidy_spaces(name);
    snprintf(title, (size_t)title_size, "%s", name[0] ? name : filename);
}
