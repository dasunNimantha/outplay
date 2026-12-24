#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../third_party/cJSON.h"
#include "../core/util.h"

static const struct {
    const char *name;
    Color colour;
} COLOURS[] = {
    {"White", HEX(0xFFFFFFFF)},      {"Yellow", HEX(0xFFE14DFF)}, {"Light grey", HEX(0xD2D6DEFF)},
    {"Cyan", HEX(0x7FE7FFFF)},       {"Green", HEX(0x8CF08CFF)},  {"Pink", HEX(0xFFA6D2FF)},
};

static const char *const BACKGROUNDS[SUBTITLE_BACKGROUND_COUNT] = {"Outline", "Shadow", "Dark box"};

/* The languages people pick most; a file's tags may use either ISO 639-2 form (fre/fra), which the
   player matches by name. */
static const struct {
    const char *code, *name;
} LANGUAGES[] = {
    {"", "The file's choice"}, {"eng", "English"},  {"sin", "Sinhala"},  {"tam", "Tamil"},     {"hin", "Hindi"},
    {"jpn", "Japanese"},       {"kor", "Korean"},   {"chi", "Chinese"},  {"spa", "Spanish"},   {"fre", "French"},
    {"ger", "German"},         {"ita", "Italian"},  {"por", "Portuguese"}, {"rus", "Russian"}, {"ara", "Arabic"},
};

static const int SEEK_STEPS[] = {10, 30, 60};
static const int SLIDESHOW_TIMES[] = {3, 5, 10, 30};

static Settings g_settings;
static bool g_ready; /* defaults or the file read */
static char *g_path;

static void set_defaults(Settings *s) {
    memset(s, 0, sizeof *s);
    s->subtitle_scale = 1.0f;
    s->subtitle_background = SUBTITLE_OUTLINE;
    s->seek_step_s = 30;
    s->up_next = true;
    s->slideshow_s = 5;
}

static void copy_string(const cJSON *root, const char *key, char *out, size_t size) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item) && strlen(item->valuestring) < size) snprintf(out, size, "%s", item->valuestring);
}

/* Clamped, so a hand-edited 1e20 can't overflow the int it becomes. */
static double read_number(const cJSON *root, const char *key, double fallback) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsNumber(item) ? CLAMP(item->valuedouble, -1000.0, 1000.0) : fallback;
}

void settings_load(const char *path) {
    free(g_path);
    g_path = strdup(path);
    Settings *s = &g_settings;
    set_defaults(s);
    g_ready = true;
    char *text = file_read(path, NULL);
    cJSON *root = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!root) return;
    copy_string(root, "view", s->view, sizeof s->view);
    copy_string(root, "theme", s->theme, sizeof s->theme);
    s->subtitle_colour = (int)read_number(root, "subtitle_colour", 0);
    if (s->subtitle_colour < 0 || s->subtitle_colour >= settings_colour_count()) s->subtitle_colour = 0;
    s->subtitle_scale = CLAMP((float)read_number(root, "subtitle_scale", 1.0), SUBTITLE_SCALE_MIN, SUBTITLE_SCALE_MAX);
    int background = (int)read_number(root, "subtitle_background", SUBTITLE_OUTLINE);
    s->subtitle_background = background >= 0 && background < SUBTITLE_BACKGROUND_COUNT ? (SubtitleBackground)background : SUBTITLE_OUTLINE;
    copy_string(root, "subtitle_language", s->subtitle_language, sizeof s->subtitle_language);
    if (strcmp(s->subtitle_language, SUBTITLES_OFF) != 0 && settings_language_index(s->subtitle_language) < 0)
        s->subtitle_language[0] = 0;
    copy_string(root, "audio_language", s->audio_language, sizeof s->audio_language);
    if (settings_language_index(s->audio_language) < 0) s->audio_language[0] = 0;
    s->seek_step_s = settings_seek_step(settings_seek_step_index((int)read_number(root, "seek_step_s", 30)));
    const cJSON *up_next = cJSON_GetObjectItemCaseSensitive(root, "up_next");
    if (cJSON_IsBool(up_next)) s->up_next = cJSON_IsTrue(up_next);
    s->slideshow_s = settings_slideshow_time(settings_slideshow_time_index((int)read_number(root, "slideshow_s", 5)));
    copy_string(root, "slideshow_music", s->slideshow_music, sizeof s->slideshow_music);
    copy_string(root, "slideshow_music_server", s->slideshow_music_server, sizeof s->slideshow_music_server);
    copy_string(root, "slideshow_music_name", s->slideshow_music_name, sizeof s->slideshow_music_name);
    s->slideshow_music_on = s->slideshow_music[0] && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "slideshow_music_on"));
    s->show_hidden_folders = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "show_hidden_folders"));
    cJSON_Delete(root);
}

void settings_save(void) {
    if (!g_path) return;
    const Settings *s = &g_settings;
    cJSON *root = cJSON_CreateObject();
    if (s->view[0]) cJSON_AddStringToObject(root, "view", s->view);
    if (s->theme[0]) cJSON_AddStringToObject(root, "theme", s->theme);
    cJSON_AddNumberToObject(root, "subtitle_colour", s->subtitle_colour);
    cJSON_AddNumberToObject(root, "subtitle_scale", (int)(s->subtitle_scale * 100 + 0.5f) / 100.0);
    cJSON_AddNumberToObject(root, "subtitle_background", s->subtitle_background);
    cJSON_AddStringToObject(root, "subtitle_language", s->subtitle_language);
    cJSON_AddStringToObject(root, "audio_language", s->audio_language);
    cJSON_AddNumberToObject(root, "seek_step_s", s->seek_step_s);
    cJSON_AddBoolToObject(root, "up_next", s->up_next);
    cJSON_AddNumberToObject(root, "slideshow_s", s->slideshow_s);
    if (s->slideshow_music[0]) {
        cJSON_AddBoolToObject(root, "slideshow_music_on", s->slideshow_music_on);
        cJSON_AddStringToObject(root, "slideshow_music", s->slideshow_music);
        cJSON_AddStringToObject(root, "slideshow_music_server", s->slideshow_music_server);
        cJSON_AddStringToObject(root, "slideshow_music_name", s->slideshow_music_name);
    }
    cJSON_AddBoolToObject(root, "show_hidden_folders", s->show_hidden_folders);
    char *text = cJSON_PrintUnformatted(root);
    if (text) file_write_atomic(g_path, text, strlen(text));
    free(text);
    cJSON_Delete(root);
}

void settings_close(void) {
    free(g_path);
    g_path = NULL;
}

Settings *settings(void) {
    if (!g_ready) set_defaults(&g_settings), g_ready = true;
    return &g_settings;
}

int settings_colour_count(void) { return (int)ARRAY_LEN(COLOURS); }
const char *settings_colour_name(int index) { return COLOURS[CLAMP(index, 0, settings_colour_count() - 1)].name; }
Color settings_colour(int index) { return COLOURS[CLAMP(index, 0, settings_colour_count() - 1)].colour; }

const char *settings_background_name(SubtitleBackground background) {
    return BACKGROUNDS[background >= 0 && background < SUBTITLE_BACKGROUND_COUNT ? background : 0];
}

int settings_language_count(void) { return (int)ARRAY_LEN(LANGUAGES); }
const char *settings_language_code(int index) { return LANGUAGES[CLAMP(index, 0, settings_language_count() - 1)].code; }

int settings_language_index(const char *code) {
    for (int i = 0; code && i < settings_language_count(); i++)
        if (strcmp(LANGUAGES[i].code, code) == 0) return i;
    return -1;
}

const char *settings_language_name(const char *code) {
    int index = settings_language_index(code);
    return index > 0 ? LANGUAGES[index].name : NULL;
}

int settings_seek_step_count(void) { return (int)ARRAY_LEN(SEEK_STEPS); }
int settings_seek_step(int index) { return SEEK_STEPS[CLAMP(index, 0, settings_seek_step_count() - 1)]; }

int settings_seek_step_index(int seconds) {
    for (int i = 0; i < settings_seek_step_count(); i++)
        if (SEEK_STEPS[i] == seconds) return i;
    return 1; /* 30 s */
}

int settings_slideshow_time_count(void) { return (int)ARRAY_LEN(SLIDESHOW_TIMES); }
int settings_slideshow_time(int index) { return SLIDESHOW_TIMES[CLAMP(index, 0, settings_slideshow_time_count() - 1)]; }

int settings_slideshow_time_index(int seconds) {
    for (int i = 0; i < settings_slideshow_time_count(); i++)
        if (SLIDESHOW_TIMES[i] == seconds) return i;
    return 1; /* 5 s */
}
