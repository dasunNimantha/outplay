#pragma once
/* What the viewer chose in Settings (and Quick settings), kept in prefs.json in the data folder. */
#include <stdbool.h>

#include "../player/player.h"
#include "gfx.h"

typedef enum { SUBTITLE_OUTLINE, SUBTITLE_SHADOW, SUBTITLE_BOX, SUBTITLE_BACKGROUND_COUNT } SubtitleBackground;

typedef struct {
    char view[16];  /* how folders show their items: the browser's key for it */
    char theme[32]; /* Theme.id */
    int subtitle_colour; /* index into the colour presets */
    float subtitle_scale; /* SUBTITLE_SCALE_MIN..MAX */
    SubtitleBackground subtitle_background;
    char subtitle_language[4]; /* ISO 639-2 code; "" the file's choice; SUBTITLES_OFF none */
    char audio_language[4];    /* ISO 639-2 code; "" the file's choice */
    int seek_step_s;           /* ←/→ while a film plays */
    bool up_next;              /* the next file in the folder plays after a countdown */
    int slideshow_s;           /* how long a slideshow shows each photo */
    /* The songs slideshows play: a folder key (library/hidden.h), or a DLNA folder's object id with its
       server's control URL; the name it is shown by. "" none chosen; kept while music is off. */
    bool slideshow_music_on;
    char slideshow_music[1024], slideshow_music_server[256], slideshow_music_name[160];
    bool show_hidden_folders;  /* listed dimmed instead of left out */
} Settings;

#define SUBTITLES_OFF PLAYER_SUBTITLES_FORCED_ONLY /* the player still shows forced lines */
#define SUBTITLE_SCALE_MIN 0.6f
#define SUBTITLE_SCALE_MAX 2.0f
#define SUBTITLE_SCALE_STEP 0.1f

/* Reads the file (missing or unreadable: the defaults). */
void settings_load(const char *path);
void settings_save(void);
/* Forgets the file (at shutdown); the values stay readable. */
void settings_close(void);
/* The current settings, to read or change (then settings_save). */
Settings *settings(void);

/* The choices offered for each setting. */
int settings_colour_count(void);
const char *settings_colour_name(int index);
Color settings_colour(int index);
const char *settings_background_name(SubtitleBackground background);
/* Languages offered: index 0 is "" (the file's choice). */
int settings_language_count(void);
const char *settings_language_code(int index);
const char *settings_language_name(const char *code); /* "" → NULL */
int settings_language_index(const char *code);        /* -1 when not offered */
int settings_seek_step_count(void);
int settings_seek_step(int index);
int settings_seek_step_index(int seconds);
int settings_slideshow_time_count(void);
int settings_slideshow_time(int index);
int settings_slideshow_time_index(int seconds);
