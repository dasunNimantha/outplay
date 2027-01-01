#define _GNU_SOURCE
#include "player_screen.h"

#include <SDL2/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../core/resume.h"
#include "../library/entries.h"
#include "../library/lyrics.h"
#include "../library/vfs.h"
#include "../player/spectrum.h"
#include "../core/util.h"
#include "../platform.h"
#include "../player/player.h"
#include "../tv_settings.h"
#include "artwork.h"
#include "browser.h"
#include "images.h"
#include "font.h"
#include "gfx.h"
#include "icons.h"
#include "motion.h"
#include "settings.h"
#include "subtitle_draw.h"
#include "theme.h"

#define TAG "screen"
#define NS_PER_MS 1000000LL
#define OSD_VISIBLE_MS 4000
#define TOAST_VISIBLE_MS 6000
/* Resume points are also saved while playing, so a crash or power cut loses at most this much. */
#define RESUME_SAVE_INTERVAL_MS 30000
/* Subtitle cues are checked this often while playing; a redraw happens only when what is shown changes. */
#define PLAYING_TICK_MS 33
/* how often a picture decoded here is checked for (frames fall due every ~42 ms at 24 fps) */
#define SOFTWARE_VIDEO_TICK_MS 4
#define MENU_MAX_ROWS (4 + 2 * PLAYER_MAX_TRACKS + 8)
#define SUBTITLE_DELAY_STEP_MS 100
#define SUBTITLE_DELAY_LIMIT_MS 10000
/* The TV reports a frame as ready about this long before its picture processing puts it on the
   panel (measured 140-238 ms on a 43UR7550, the same for H.264 and HEVC, 23.976-59.94 fps, local,
   SMB and DLNA files). Subtitles are drawn at once on the UI layer, so they wait this much. */
#define VIDEO_DISPLAY_LATENCY_MS 190

typedef struct {
    SubtitleItem *item;
    Tex textures[SUBTITLE_MAX_IMAGES];
    bool uploaded;
} ShownSubtitle;

/* Quick settings: the main page, and the track lists it opens. */
typedef enum {
    MENU_HEADING,      /* track: 0 Outplay, 1 TV, 2 Audio, 3 Subtitles */
    MENU_SUBTITLES,    /* opens the subtitle list */
    MENU_AUDIO_TRACKS, /* opens the audio list */
    MENU_SUBTITLE_SIZE,
    MENU_SUBTITLE_DELAY,
    MENU_PICTURE_MODE,
    MENU_SOUND_OUT,
    MENU_SLEEP,
    MENU_AUDIO,        /* list rows */
    MENU_SUBTITLE_OFF,
    MENU_SUBTITLE
} MenuRowKind;

typedef enum { PAGE_MAIN, PAGE_AUDIO, PAGE_SUBTITLES } MenuPage;

typedef struct {
    MenuRowKind kind;
    int track; /* index into the status's audio_tracks / subtitle_tracks */
} MenuRow;

#define UP_NEXT_COUNTDOWN_MS 10000
#define FINISHED_LINGER_MS 2000

/* The music screen's controls, left to right, and the seek bar above them. */
enum { MUSIC_SHUFFLE, MUSIC_PREVIOUS, MUSIC_PLAY, MUSIC_NEXT, MUSIC_REPEAT, MUSIC_BUTTONS, MUSIC_SEEK = MUSIC_BUTTONS };
typedef enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE } RepeatMode;
/* Kept while the app runs, like a music app's toggles. */
static bool g_shuffle;
static RepeatMode g_repeat;
#define MUSIC_SEEK_STEP_NS (10 * 1000000000LL)
/* Previous within this long of a song's start goes to the song before; later it restarts the song. */
#define RESTART_AFTER_NS (3 * 1000000000LL)

static struct {
    Player *player;
    /* what plays now (queue[current]) and what follows it */
    PlayItem *queue;
    int queue_count, current;
    const char *url, *title, *art; /* the current item's fields */
    char *app_id;
    char video_window[64];
    void (*wake)(void);
    bool dirty, show_stats;
    int64_t osd_until_ms;
    PlayerStatus status;
    bool window_placed;
    /* subtitles drained from the player, oldest first */
    SubtitleItem *subtitles;
    unsigned subtitle_generation;
    ShownSubtitle shown[8];
    int shown_count;
    char osd_clock[32];
    /* track menu */
    bool menu_open;
    MenuRow menu_rows[MENU_MAX_ROWS];
    int menu_row_count, menu_focus;
    MenuPage menu_page;
    int main_page_focus; /* restored when a track list closes */
    char toast[128];
    int64_t toast_until_ms;
    int64_t last_resume_save_ms;
    /* animation */
    int64_t last_tick_ms;
    Motion osd_alpha, menu_slide, toast_alpha, pulse;
    Icon pulse_icon;
    float spinner_phase;
    /* Up Next: shown when a file ends and another follows it */
    int64_t up_next_deadline_ms; /* 0 = not showing */
    int64_t ended_ms;            /* when a file with nothing after it ended; 0 while it plays */
    Motion up_next_slide;
    /* music */
    bool failure_button_hovered;
    bool music;            /* the file has sound only */
    bool subtitles_chosen; /* by hand, now or when the file last played */
    int *order;            /* the queue's play order: shuffled, or as listed */
    int music_focus;       /* MUSIC_SEEK, or a button */
    float bars[SPECTRUM_BANDS];
    Lyrics lyrics;
    int lyric_line;
    int64_t music_position_drawn; /* a seek while paused moves the bar */
    Motion lyric_slide;    /* 1 → 0 as a new line moves up into place */
    Motion button_lift[5];
    Motion buffering_alpha;
    int64_t seek_since_ms; /* the latest seek asked for */
} g;

/* No new picture for this long while playing shows "Buffering". */
#define BUFFERING_AFTER_MS 1200
/* A seek still waiting for its picture this long: past what's loaded (a stream fetching from there). */
#define SEEK_BUFFERING_AFTER_MS 700

static void show_toast(const char *text) {
    snprintf(g.toast, sizeof g.toast, "%s", text);
    g.toast_until_ms = mono_ms() + TOAST_VISIBLE_MS;
    g.dirty = true;
}

static void format_clock(int64_t ns, char *out, size_t size);

static void start_player(const PlayerOptions *requested) {
    PlayerOptions options = *requested;
    options.frames_in_gpu_memory = gfx_video_import_supported();
    platform_create_video_window(g.video_window, sizeof g.video_window);
    g.window_placed = false;
    memset(&g.status, 0, sizeof g.status);
    g.player = player_open(g.url, &options, g.app_id, g.video_window, g.wake);
}

/* Lyrics are read off the UI thread: the .lrc can be on a share that answers slowly, or not at all. */
static pthread_mutex_t g_lyrics_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_lyrics_wanted; /* the song they are for */
static struct {
    unsigned song;
    bool ready;
    Lyrics lyrics;
} g_lyrics_found;

typedef struct {
    char *url;
    unsigned song;
} LyricsJob;

static void *lyrics_thread(void *arg) {
    LyricsJob *job = arg;
    Lyrics lyrics;
    lyrics_load_for(job->url, any_file_read, &lyrics);
    pthread_mutex_lock(&g_lyrics_lock);
    if (job->song == g_lyrics_wanted) {
        lyrics_free(&g_lyrics_found.lyrics);
        g_lyrics_found.lyrics = lyrics, g_lyrics_found.song = job->song, g_lyrics_found.ready = true;
    } else {
        lyrics_free(&lyrics);
    }
    pthread_mutex_unlock(&g_lyrics_lock);
    free(job->url);
    free(job);
    return NULL;
}

static void load_lyrics_soon(const char *url) {
    LyricsJob *job = malloc(sizeof *job);
    pthread_mutex_lock(&g_lyrics_lock);
    job->song = ++g_lyrics_wanted;
    pthread_mutex_unlock(&g_lyrics_lock);
    job->url = strdup(url);
    pthread_t thread;
    if (pthread_create(&thread, NULL, lyrics_thread, job) == 0) pthread_detach(thread);
    else free(job->url), free(job);
}

/* The lyrics, once read, for the song still playing. */
static void take_lyrics(void) {
    pthread_mutex_lock(&g_lyrics_lock);
    if (g_lyrics_found.ready && g_lyrics_found.song == g_lyrics_wanted) {
        lyrics_free(&g.lyrics);
        g.lyrics = g_lyrics_found.lyrics;
        g_lyrics_found.lyrics = (Lyrics){0};
        g.lyric_line = -1;
        g.dirty = true;
    }
    g_lyrics_found.ready = false;
    pthread_mutex_unlock(&g_lyrics_lock);
}

/* Plays queue[index]: from its resume point, on the tracks chosen last time. */
static void start_item(int index) {
    g.current = index;
    g.url = g.queue[index].location;
    g.title = g.queue[index].title;
    g.art = g.queue[index].art;
    g.up_next_deadline_ms = 0;
    g.osd_until_ms = mono_ms() + OSD_VISIBLE_MS;
    g.last_resume_save_ms = mono_ms();
    g.music = media_type_of(g.title) == MEDIA_AUDIO || media_type_of(g.url) == MEDIA_AUDIO;
    lyrics_free(&g.lyrics);
    g.lyric_line = -1;
    if (g.music && (g.url[0] == '/' || vfs_is_remote(g.url))) load_lyrics_soon(g.url);
    memset(g.bars, 0, sizeof g.bars);
    /* songs start at the top, as in a music player; films where they were left */
    PlayerOptions options = {.start_ms = g.music ? 0 : resume_get(g.url), .audio_stream = PLAYER_TRACK_DEFAULT,
                             .subtitle_stream = PLAYER_TRACK_DEFAULT};
    resume_tracks(g.url, &options.audio_stream, &options.subtitle_stream);
    g.subtitles_chosen = options.subtitle_stream != PLAYER_TRACK_DEFAULT;
    /* a track picked for this file wins over Settings' languages (the player only uses them then) */
    const Settings *prefs = settings();
    snprintf(options.subtitle_language, sizeof options.subtitle_language, "%s", prefs->subtitle_language);
    snprintf(options.audio_language, sizeof options.audio_language, "%s", prefs->audio_language);
    if (options.start_ms > 0) {
        char clock[32], toast[128];
        format_clock(options.start_ms * NS_PER_MS, clock, sizeof clock);
        snprintf(toast, sizeof toast, "Resumed at %s  ·  Red button starts over", clock);
        show_toast(toast);
    }
    start_player(&options);
    g.dirty = true;
}

static void redraw_soon(void);

/* The play order: as listed, or shuffled with the playing song first. */
static void build_order(int playing) {
    free(g.order);
    g.order = malloc(sizeof *g.order * (size_t)g.queue_count);
    for (int i = 0; i < g.queue_count; i++) g.order[i] = i;
    if (!g_shuffle) return;
    for (int i = g.queue_count - 1; i > 0; i--) {
        int j = rand() % (i + 1), swap = g.order[i];
        g.order[i] = g.order[j], g.order[j] = swap;
    }
    for (int i = 0; i < g.queue_count; i++)
        if (g.order[i] == playing) g.order[i] = g.order[0], g.order[0] = playing;
}

static int order_position(void) {
    for (int i = 0; i < g.queue_count; i++)
        if (g.order[i] == g.current) return i;
    return 0;
}

/* The song after this one (or before: step -1); -1 at the end of the album when it doesn't repeat. */
static int album_step(int step) {
    int position = order_position() + step;
    if (position >= 0 && position < g.queue_count) return g.order[position];
    if (g_repeat != REPEAT_ALL || g.queue_count == 0) return -1;
    return g.order[(position + g.queue_count) % g.queue_count];
}

void player_screen_open(const PlayItem *queue, int count, int start, const char *app_id, void (*wake)(void)) {
    g.queue = calloc((size_t)count, sizeof *g.queue);
    for (int i = 0; i < count; i++)
        g.queue[i] = (PlayItem){strdup(queue[i].location), strdup(queue[i].title), xstrdup(queue[i].art)};
    g.queue_count = count;
    g.app_id = strdup(app_id);
    g.wake = wake;
    g.last_tick_ms = mono_ms();
    tv_settings_refresh(redraw_soon); /* ready by the time Quick settings opens */
    images_pause_frames(true);
    srand((unsigned)mono_ms());
    build_order(CLAMP(start, 0, count - 1));
    g.music_focus = MUSIC_PLAY;
    start_item(CLAMP(start, 0, count - 1));
    /* songs don't compete with a video decoder: their stills (embedded covers) can be made */
    if (g.music) images_pause_frames(false);
}

static int64_t content_position_ms(void) {
    int64_t position = player_position_pts_ns(g.player);
    return position >= 0 ? (position - g.status.start_pts_ns) / NS_PER_MS : -1;
}

/* Subtitles that started by themselves aren't kept: they depend on the sound and on Settings. */
static int subtitle_stream_to_keep(void) {
    if (!g.subtitles_chosen) return PLAYER_TRACK_DEFAULT;
    int track = g.status.subtitle_track_current;
    return track >= 0 ? g.status.subtitle_tracks[track].stream_index : PLAYER_TRACK_OFF;
}

static void save_resume_point(void) {
    if (g.music) return; /* a song isn't something to pick up where it was left */
    int64_t position = content_position_ms();
    if (position < 0 || g.status.state == PLAYER_FAILED) return;
    if (g.status.state == PLAYER_ENDED) position = g.status.duration_ns / NS_PER_MS;
    const PlayerStatus *s = &g.status;
    ResumeDetails details = {
        .title = g.title,
        .art = g.art,
        .audio_stream = s->audio_track_current >= 0 ? s->audio_tracks[s->audio_track_current].stream_index : PLAYER_TRACK_DEFAULT,
        .subtitle_stream = subtitle_stream_to_keep(),
    };
    resume_set(g.url, &details, position, s->duration_ns / NS_PER_MS, epoch_ms());
}

static void free_shown(void);

static void stop_player(void) {
    free_shown();
    subtitle_list_free(g.subtitles);
    g.subtitles = NULL;
    gfx_video_forget(); /* the GPU's hold on the pictures' memory, before the player frees it */
    player_close(g.player);
    g.player = NULL;
    platform_park_video_window(g.video_window);
    platform_destroy_video_window(g.video_window); /* each playback gets a new one */
    g.video_window[0] = 0;
}

/* ←/→ while a film plays: Settings → Playback */
static int64_t seek_step_ns(void) { return (int64_t)settings()->seek_step_s * 1000 * NS_PER_MS; }

static bool has_next(void) { return g.current + 1 < g.queue_count; }

/* The next file plays by itself: always for an album, for films as Settings → Playback says. */
static bool next_plays_on(void) { return has_next() && (g.status.video_width == 0 || settings()->up_next); }

static void play_next(void) {
    save_resume_point();
    stop_player();
    start_item(g.current + 1);
}

static void play_song(int index) {
    if (index < 0 || index >= g.queue_count) return;
    stop_player();
    start_item(index);
}

void player_screen_close(void) {
    if (!g.player) return;
    tv_keep_screen_on(false);
    images_pause_frames(false);
    save_resume_point();
    stop_player();
    for (int i = 0; i < g.queue_count; i++) free(g.queue[i].location), free(g.queue[i].title), free(g.queue[i].art);
    free(g.queue);
    free(g.order);
    g.order = NULL;
    lyrics_free(&g.lyrics);
    free(g.app_id);
    memset(&g, 0, sizeof g);
}

bool player_screen_is_open(void) { return g.player != NULL; }

/* A film that ended with nothing after it: the screen stays a moment on its last picture, then the
   folder comes back. */
bool player_screen_finished(void) {
    /* not while a seek back is landing or the menu is in use */
    return g.ended_ms && g.status.state == PLAYER_ENDED && !g.status.seeking && !g.menu_open &&
           mono_ms() - g.ended_ms >= FINISHED_LINGER_MS;
}
void player_screen_mark_dirty(void) { g.dirty = true; }
bool player_screen_needs_redraw(void) { return g.dirty; }

static void show_osd(void) {
    g.osd_until_ms = mono_ms() + OSD_VISIBLE_MS;
    g.dirty = true;
}

/* ---- track menu */

/* Subtitle timing applies to every file played this session; their size and look are Settings
   (Quick settings changes the same size). */
static int g_subtitle_delay_ms;
/* Sleep timer: the TV turns off when this file ends. */
static bool g_sleep_after_file;

static void add_row(MenuRowKind kind, int track) {
    if (g.menu_row_count < MENU_MAX_ROWS) g.menu_rows[g.menu_row_count++] = (MenuRow){kind, track};
}

static void build_page(MenuPage page) {
    const PlayerStatus *s = &g.status;
    g.menu_page = page;
    g.menu_row_count = 0;
    int focus = -1;
    if (page == PAGE_MAIN) {
        add_row(MENU_HEADING, 0);
        add_row(MENU_SUBTITLES, 0);
        if (s->audio_track_count > 0) add_row(MENU_AUDIO_TRACKS, 0);
        add_row(MENU_SUBTITLE_SIZE, 0);
        add_row(MENU_SUBTITLE_DELAY, 0);
        if (tv_picture_mode()[0] || tv_sound_output()[0] || tv_can_power_off()) add_row(MENU_HEADING, 1);
        if (tv_picture_mode()[0]) add_row(MENU_PICTURE_MODE, 0);
        if (tv_sound_output()[0]) add_row(MENU_SOUND_OUT, 0);
        if (tv_can_power_off()) add_row(MENU_SLEEP, 0);
        focus = g.main_page_focus;
    } else if (page == PAGE_AUDIO) {
        add_row(MENU_HEADING, 2);
        for (int i = 0; i < s->audio_track_count; i++) {
            add_row(MENU_AUDIO, i);
            if (i == s->audio_track_current) focus = g.menu_row_count - 1;
        }
    } else {
        add_row(MENU_HEADING, 3);
        add_row(MENU_SUBTITLE_OFF, -1);
        if (s->subtitle_track_current < 0) focus = g.menu_row_count - 1;
        for (int i = 0; i < s->subtitle_track_count; i++) {
            add_row(MENU_SUBTITLE, i);
            if (i == s->subtitle_track_current) focus = g.menu_row_count - 1;
        }
    }
    if (focus < 1 || focus >= g.menu_row_count || g.menu_rows[focus].kind == MENU_HEADING) focus = 1;
    g.menu_focus = focus;
    g.dirty = true;
}

static bool g_tv_settings_changed; /* set from luna replies; the main page is rebuilt on the next tick */

static void redraw_soon(void) {
    g_tv_settings_changed = true;
    g.dirty = true;
    if (g.wake) g.wake();
}

static void open_menu(void) {
    g.main_page_focus = 1;
    build_page(PAGE_MAIN);
    g.menu_open = true;
}

static void move_menu_focus(int step) {
    int next = g.menu_focus;
    do next += step;
    while (next >= 0 && next < g.menu_row_count && g.menu_rows[next].kind == MENU_HEADING);
    if (next >= 0 && next < g.menu_row_count) g.menu_focus = next;
    g.dirty = true;
}

/* Another audio track can need a different decoder path (TV or software), so the file is reopened
   at the current position with it. */
static void switch_audio(int track) {
    if (track == g.status.audio_track_current) return;
    int64_t position = content_position_ms();
    PlayerOptions options = {
        .start_ms = position > 0 ? position : 0,
        .audio_stream = g.status.audio_tracks[track].stream_index,
        .subtitle_stream = subtitle_stream_to_keep()};
    snprintf(options.subtitle_language, sizeof options.subtitle_language, "%s", settings()->subtitle_language);
    char toast[128];
    snprintf(toast, sizeof toast, "Audio: %s", g.status.audio_tracks[track].label);
    stop_player();
    start_player(&options);
    show_toast(toast);
}

static void close_list(void) {
    MenuPage from = g.menu_page;
    build_page(PAGE_MAIN);
    for (int i = 0; i < g.menu_row_count; i++)
        if (g.menu_rows[i].kind == (from == PAGE_AUDIO ? MENU_AUDIO_TRACKS : MENU_SUBTITLES)) g.menu_focus = i;
}

/* ←/→ on a value row changes it in place. */
static void adjust_row(int direction) {
    const MenuRow *row = &g.menu_rows[g.menu_focus];
    switch (row->kind) {
    case MENU_SUBTITLE_SIZE:
        settings()->subtitle_scale =
            CLAMP(settings()->subtitle_scale + direction * SUBTITLE_SCALE_STEP, SUBTITLE_SCALE_MIN, SUBTITLE_SCALE_MAX);
        settings_save();
        break;
    case MENU_SUBTITLE_DELAY:
        g_subtitle_delay_ms = CLAMP(g_subtitle_delay_ms + direction * SUBTITLE_DELAY_STEP_MS, -SUBTITLE_DELAY_LIMIT_MS,
                                    SUBTITLE_DELAY_LIMIT_MS);
        break;
    case MENU_PICTURE_MODE:
        if (!tv_next_picture_mode(direction)) show_toast("The TV didn't let Outplay change the picture mode");
        break;
    case MENU_SLEEP: g_sleep_after_file = !g_sleep_after_file; break;
    default: break;
    }
    g.dirty = true;
}

static void choose_menu_row(void) {
    const MenuRow *row = &g.menu_rows[g.menu_focus];
    switch (row->kind) {
    case MENU_SUBTITLES: g.main_page_focus = g.menu_focus, build_page(PAGE_SUBTITLES); return;
    case MENU_AUDIO_TRACKS: g.main_page_focus = g.menu_focus, build_page(PAGE_AUDIO); return;
    case MENU_SUBTITLE_SIZE:
    case MENU_SUBTITLE_DELAY:
    case MENU_PICTURE_MODE: adjust_row(1); return;
    case MENU_SLEEP: adjust_row(1); return;
    case MENU_SOUND_OUT: show_toast("Change where sound goes in the TV's settings"); return;
    case MENU_AUDIO:
        g.menu_open = false;
        switch_audio(row->track);
        break;
    case MENU_SUBTITLE_OFF:
    case MENU_SUBTITLE:
        g.subtitles_chosen = true;
        player_select_subtitle(g.player, row->kind == MENU_SUBTITLE ? row->track : -1);
        close_list();
        return;
    default: break;
    }
    show_osd();
}

static bool menu_key(const KeyPress *kp) {
    bool list = g.menu_page != PAGE_MAIN;
    switch (kp->key) {
    case K_UP: move_menu_focus(-1); break;
    case K_DOWN: move_menu_focus(1); break;
    case K_OK:
        if (!kp->repeat) choose_menu_row();
        break;
    case K_LEFT:
    case K_RIGHT:
        if (list && kp->key == K_LEFT) close_list();
        else if (!list) adjust_row(kp->key == K_RIGHT ? 1 : -1);
        break;
    case K_BACK:
        if (list) close_list();
        else g.menu_open = false, g.dirty = true;
        break;
    default: return false;
    }
    return true;
}

static void music_press(int button) {
    switch (button) {
    case MUSIC_SHUFFLE:
        g_shuffle = !g_shuffle;
        build_order(g.current);
        show_toast(g_shuffle ? "Shuffle on" : "Shuffle off");
        break;
    case MUSIC_PREVIOUS: {
        int64_t position = player_position_pts_ns(g.player) - g.status.start_pts_ns;
        int previous = album_step(-1);
        if (position > RESTART_AFTER_NS || previous < 0) player_seek_to(g.player, 0);
        else play_song(previous);
        break;
    }
    case MUSIC_PLAY:
        player_toggle_pause(g.player);
        break;
    case MUSIC_NEXT: {
        int next = album_step(1);
        if (next >= 0) play_song(next);
        else show_toast("That was the last song");
        break;
    }
    case MUSIC_REPEAT:
        g_repeat = (RepeatMode)((g_repeat + 1) % 3);
        show_toast(g_repeat == REPEAT_OFF ? "Repeat off" : g_repeat == REPEAT_ALL ? "Repeating the album" : "Repeating this song");
        break;
    }
    g.dirty = true;
}

/* The music screen's keys: Left/Right move along the controls (or seek, on the bar), OK presses,
   Up reaches the seek bar, CH+/CH- change songs. */
static bool music_key(const KeyPress *kp) {
    g.dirty = true;
    switch (kp->key) {
    case K_LEFT:
    case K_RIGHT: {
        int step = kp->key == K_LEFT ? -1 : 1;
        if (g.music_focus == MUSIC_SEEK) player_seek_relative(g.player, step * MUSIC_SEEK_STEP_NS);
        else g.music_focus = CLAMP(g.music_focus + step, 0, MUSIC_BUTTONS - 1);
        return true;
    }
    case K_UP: g.music_focus = MUSIC_SEEK; return true;
    case K_DOWN:
        if (g.music_focus == MUSIC_SEEK) g.music_focus = MUSIC_PLAY;
        else if (!kp->repeat && g.status.state == PLAYER_PLAYING) open_menu(); /* audio track, sleep timer */
        return true;
    case K_OK:
        if (!kp->repeat) music_press(g.music_focus == MUSIC_SEEK ? MUSIC_PLAY : g.music_focus);
        return true;
    case K_PLAY:
    case K_PAUSE:
    case K_PLAYPAUSE:
        if (!kp->repeat) music_press(MUSIC_PLAY);
        return true;
    case K_CH_UP:
        if (!kp->repeat) music_press(MUSIC_NEXT);
        return true;
    case K_CH_DOWN:
        if (!kp->repeat) music_press(MUSIC_PREVIOUS);
        return true;
    case K_BACK:
    case K_EXIT:
    case K_STOP: return false;
    default: return true;
    }
}

bool player_screen_key(const KeyPress *kp) {
    if (g.music && g.status.state != PLAYER_FAILED && !g.menu_open) return music_key(kp);
    if (g.up_next_deadline_ms) {
        if (kp->key == K_OK && !kp->repeat) play_next();
        else if (kp->key == K_BACK || kp->key == K_EXIT || kp->key == K_STOP) return false;
        return true;
    }
    if (g.menu_open && menu_key(kp)) return true;
    if (g.status.state == PLAYER_FAILED && kp->key == K_OK) return kp->repeat; /* "Go back" */
    switch (kp->key) {
    case K_LEFT:
    case K_RIGHT:
        player_seek_relative(g.player, kp->key == K_LEFT ? -seek_step_ns() : seek_step_ns());
        g.seek_since_ms = mono_ms(); /* held or pressed again: still choosing, not waiting */
        show_osd();
        break;
    case K_OK:
    case K_PLAYPAUSE:
    case K_PLAY:
    case K_PAUSE:
        if (!kp->repeat) {
            player_toggle_pause(g.player);
            /* a glyph pulses in the middle: what the button just did */
            g.pulse_icon = g.status.paused ? ICON_PLAY : ICON_PAUSE;
            motion_snap(&g.pulse, 1);
            motion_to(&g.pulse, 0);
            show_osd();
        }
        break;
    case K_UP:
    case K_DOWN:
        if (!kp->repeat && g.status.state == PLAYER_PLAYING) open_menu();
        break;
    case K_RED:
        if (!kp->repeat) {
            player_seek_to(g.player, 0);
            g.toast_until_ms = 0;
            show_osd();
        }
        break;
    case K_CH_UP:
    case K_CH_DOWN:
        if (!kp->repeat) {
            if (!player_seek_chapter(g.player, kp->key == K_CH_UP ? 1 : -1))
                show_toast(g.status.chapter_count ? "No more chapters this way" : "This file has no chapters");
            show_osd();
        }
        break;
    case K_INFO:
    case K_GREEN:
        if (!kp->repeat) g.show_stats = !g.show_stats, show_osd();
        break;
    case K_BACK:
    case K_EXIT:
    case K_STOP: return false;
    default: show_osd(); break;
    }
    return true;
}

static bool click_as_ok(void) {
    if (g.menu_open) {
        g.menu_open = false;
        show_osd();
        return true;
    }
    return player_screen_key(&(KeyPress){.key = K_OK});
}

/* Where the picture sits on the 1920x1080 screen (letter- or pillar-boxed to its aspect). */
static SDL_Rect video_rect(void) {
    double aspect = g.status.video_aspect > 0 ? g.status.video_aspect : 16.0 / 9;
    SDL_Rect r = {0, 0, UI_W, UI_H};
    if (aspect > (double)UI_W / UI_H) {
        r.h = (int)(UI_W / aspect + 0.5);
        r.y = (UI_H - r.h) / 2;
    } else {
        r.w = (int)(UI_H * aspect + 0.5);
        r.x = (UI_W - r.w) / 2;
    }
    return r;
}

static void place_video_window(void) {
    if (g.window_placed || g.status.video_width <= 0) return;
    SDL_Rect dst = video_rect();
    platform_place_video_window(g.video_window, g.status.video_width, g.status.video_height, dst.x, dst.y, dst.w, dst.h);
    LOGI(TAG, "video %dx%d placed at %d,%d %dx%d", g.status.video_width, g.status.video_height, dst.x, dst.y, dst.w, dst.h);
    g.window_placed = true;
}

static void release_textures(ShownSubtitle *shown) {
    for (int j = 0; j < shown->item->image_count; j++)
        if (shown->textures[j].id) gfx_tex_destroy(&shown->textures[j]);
}

static void free_shown(void) {
    for (int i = 0; i < g.shown_count; i++) release_textures(&g.shown[i]);
    g.shown_count = 0;
}

/* An open-ended subtitle stays up until the next one starts. */
static int64_t effective_end(const SubtitleItem *item) {
    if (item->end_ns != SUBTITLE_OPEN_END) return item->end_ns;
    return item->next ? item->next->start_ns : SUBTITLE_OPEN_END;
}

static bool is_shown(const SubtitleItem *item) {
    for (int i = 0; i < g.shown_count; i++)
        if (g.shown[i].item == item) return true;
    return false;
}

/* Cues are freed once they have ended, unless one is still on screen (its textures are). */
static void drop_finished_subtitles(int64_t position) {
    while (g.subtitles && effective_end(g.subtitles) <= position && !is_shown(g.subtitles)) {
        SubtitleItem *finished = g.subtitles;
        g.subtitles = finished->next;
        subtitle_item_free(finished);
    }
}

/* Picks the cues showing at position; true when that changed since the last frame. */
static bool update_shown_subtitles(int64_t position) {
    SubtitleItem *arrived = NULL;
    unsigned generation = subtitle_queue_drain(player_subtitles(g.player), &arrived);
    bool changed = false;
    if (generation != g.subtitle_generation) {
        /* a seek or track change: what was held is stale, what just arrived is not */
        g.subtitle_generation = generation;
        free_shown();
        subtitle_list_free(g.subtitles);
        g.subtitles = NULL;
        changed = true;
    }
    if (arrived) {
        SubtitleItem **end = &g.subtitles;
        while (*end) end = &(*end)->next;
        *end = arrived;
    }
    if (position < 0) return changed;

    SubtitleItem *visible[ARRAY_LEN(g.shown)];
    int count = 0;
    for (SubtitleItem *item = g.subtitles; item && item->start_ns <= position && count < (int)ARRAY_LEN(g.shown);
         item = item->next)
        if (effective_end(item) > position && (item->image_count || item->text)) visible[count++] = item;

    ShownSubtitle kept[ARRAY_LEN(g.shown)];
    for (int i = 0; i < count; i++) {
        kept[i] = (ShownSubtitle){.item = visible[i]};
        bool was_shown = false;
        for (int j = 0; j < g.shown_count; j++)
            if (g.shown[j].item == visible[i]) {
                kept[i] = g.shown[j];
                g.shown[j].item = NULL;
                was_shown = true;
            }
        if (!was_shown) changed = true;
    }
    for (int j = 0; j < g.shown_count; j++)
        if (g.shown[j].item) {
            release_textures(&g.shown[j]);
            changed = true;
        }
    memcpy(g.shown, kept, sizeof kept[0] * (size_t)count);
    g.shown_count = count;
    drop_finished_subtitles(position);
    return changed;
}

static void format_clock(int64_t ns, char *out, size_t size) {
    int64_t total = ns > 0 ? ns / 1000000000LL : 0;
    int hours = (int)(total / 3600), minutes = (int)(total / 60 % 60), seconds = (int)(total % 60);
    if (hours) snprintf(out, size, "%d:%02d:%02d", hours, minutes, seconds);
    else snprintf(out, size, "%d:%02d", minutes, seconds);
}

static bool osd_visible(void) {
    if (g.up_next_deadline_ms) return false; /* the Up Next card has the screen */
    return g.status.paused || g.status.seeking || g.show_stats || g.menu_open || mono_ms() < g.osd_until_ms ||
           g.status.state != PLAYER_PLAYING;
}

static bool animate(float dt) {
    bool moving = false;
    motion_to(&g.osd_alpha, osd_visible() ? 1 : 0);
    moving |= motion_step(&g.osd_alpha, dt, MOTION_SMOOTH);
    motion_to(&g.menu_slide, g.menu_open ? 1 : 0);
    moving |= motion_step(&g.menu_slide, dt, MOTION_SNAPPY);
    motion_to(&g.toast_alpha, mono_ms() < g.toast_until_ms ? 1 : 0);
    moving |= motion_step(&g.toast_alpha, dt, MOTION_SMOOTH);
    moving |= motion_step(&g.pulse, dt, 3.5f);
    bool stalled = g.status.seeking ? mono_ms() - g.seek_since_ms > SEEK_BUFFERING_AFTER_MS
                                    : !g.status.paused && player_frame_age_ms(g.player) > BUFFERING_AFTER_MS;
    bool buffering = g.status.state == PLAYER_PLAYING && g.status.first_frame_ms > 0 && stalled;
    motion_to(&g.buffering_alpha, buffering ? 1 : 0);
    moving |= motion_step(&g.buffering_alpha, dt, MOTION_SMOOTH);
    if (g.buffering_alpha.value > 0.01f) {
        g.spinner_phase = fmodf(g.spinner_phase + dt * 1.1f, 1.0f);
        moving = true;
    }
    motion_to(&g.up_next_slide, g.up_next_deadline_ms ? 1 : 0);
    moving |= motion_step(&g.up_next_slide, dt, MOTION_SMOOTH);
    if (g.up_next_deadline_ms) moving = true; /* the countdown ring moves */
    if (g.status.first_frame_ms == 0 && g.status.state == PLAYER_OPENING) {
        if (images_pump()) moving = true; /* the poster can arrive while the file opens */
        g.spinner_phase = fmodf(g.spinner_phase + dt * 1.1f, 1.0f);
        moving = true;
    }
    return moving;
}

static bool music_animate(float dt, int64_t position);

int player_screen_tick(void) {
    PlayerStatus previous = g.status;
    player_status(g.player, &g.status);
    if (g.status.seeking && !previous.seeking) g.seek_since_ms = mono_ms();
    if (g.status.state != previous.state || g.status.paused != previous.paused || g.status.seeking != previous.seeking ||
        g.status.subtitle_track_current != previous.subtitle_track_current || g.status.first_frame_ms != previous.first_frame_ms)
        g.dirty = true;
    place_video_window();
    int64_t position = player_position_pts_ns(g.player);
    /* a positive delay shows subtitles later than the file says */
    int64_t subtitle_delay_ms = g_subtitle_delay_ms + (g.music ? 0 : VIDEO_DISPLAY_LATENCY_MS);
    int64_t subtitle_clock = position >= 0 ? position - subtitle_delay_ms * NS_PER_MS : position;
    if (update_shown_subtitles(subtitle_clock)) g.dirty = true;
    if (g.music) { /* the visualizer, the bar and the lyrics move every frame while it plays */
        take_lyrics();
        int64_t now = mono_ms();
        if (music_animate(MIN(0.05f, (now - g.last_tick_ms) / 1000.0f), position)) g.dirty = true;
    }
    if (g.osd_alpha.value > 0) {
        char clock[32];
        format_clock(position - g.status.start_pts_ns, clock, sizeof clock);
        if (strcmp(clock, g.osd_clock) != 0) {
            snprintf(g.osd_clock, sizeof g.osd_clock, "%s", clock);
            g.dirty = true;
        }
    }
    if (mono_ms() - g.last_resume_save_ms > RESUME_SAVE_INTERVAL_MS) {
        save_resume_point();
        g.last_resume_save_ms = mono_ms();
    }
    if (g_tv_settings_changed) {
        g_tv_settings_changed = false;
        if (g.menu_open && g.menu_page == PAGE_MAIN) {
            g.main_page_focus = g.menu_focus;
            build_page(PAGE_MAIN);
        }
    }
    if (g.status.state == PLAYER_ENDED && g_sleep_after_file) {
        g_sleep_after_file = false;
        save_resume_point();
        LOGI(TAG, "sleep timer: the file ended, turning the TV off");
        tv_power_off();
    }
    if (g.music && g.status.state == PLAYER_ENDED) { /* the album plays on, as shuffle and repeat say */
        int next = g_repeat == REPEAT_ONE ? g.current : album_step(1);
        if (next >= 0) play_song(next);
        else if (!g.status.paused) g.dirty = true;
        return next >= 0 ? 0 : 100;
    }
    if (g.status.state != PLAYER_ENDED) g.ended_ms = 0; /* played again from the end */
    /* nothing plays on the TV's video pipeline for music or video decoded here, so its screen saver would come on */
    tv_keep_screen_on((g.music || g.status.software_video) && g.status.state == PLAYER_PLAYING && !g.status.paused);
    if (g.status.state == PLAYER_ENDED && !g.music && !next_plays_on() && !g.ended_ms) {
        save_resume_point(); /* finished: forgets this file's resume point */
        g.ended_ms = mono_ms();
    }
    if (g.status.state == PLAYER_ENDED && next_plays_on() && !g.up_next_deadline_ms) {
        save_resume_point(); /* finished: forgets this file's resume point */
        /* an album plays on at once; a film's next episode waits a moment to be stopped */
        g.up_next_deadline_ms = mono_ms() + (g.status.video_width == 0 ? 0 : UP_NEXT_COUNTDOWN_MS);
    }
    if (g.up_next_deadline_ms && mono_ms() >= g.up_next_deadline_ms) {
        play_next();
        return 0;
    }
    int64_t tick = mono_ms();
    float dt = MIN(0.05f, (tick - g.last_tick_ms) / 1000.0f);
    g.last_tick_ms = tick;
    if (animate(dt)) {
        g.dirty = true;
        return 0; /* next frame */
    }
    if (g.status.software_video && g.status.state == PLAYER_PLAYING && !g.status.paused) {
        /* pictures decoded here are drawn by the UI as each one falls due */
        if (player_video_frame_due(g.player)) g.dirty = true;
        return SOFTWARE_VIDEO_TICK_MS;
    }
    return g.status.state == PLAYER_PLAYING ? PLAYING_TICK_MS : 100;
}

/* A picture decoded here (the TV's video plane shows nothing under it). */
static void draw_software_video(void) {
    const uint8_t *luma, *chroma;
    int width, height;
    bool is_new;
    if (!player_video_frame(g.player, &luma, &chroma, &width, &height, &is_new)) return;
    SDL_Rect r = video_rect();
    int buffer_fd;
    size_t luma_offset, chroma_offset;
    if (player_video_frame_buffer(g.player, &buffer_fd, &luma_offset, &chroma_offset) &&
        gfx_video_nv12_buffer(buffer_fd, luma_offset, chroma_offset, width, height, g.status.sd_colours, g.status.interlaced, r.x, r.y, r.w, r.h))
        return;
    gfx_video_nv12(is_new ? luma : NULL, chroma, width, height, g.status.sd_colours, g.status.interlaced, r.x, r.y, r.w, r.h);
}

/* ---- drawing */

static Color with_alpha(Color c, float alpha) {
    c.a = (uint8_t)CLAMP(c.a * alpha, 0, 255);
    return c;
}

/* Subtitles move up out of the way while the controls are on screen. */
#define OSD_SUBTITLE_LIFT 260

static void draw_subtitle_images(ShownSubtitle *shown, float lift) {
    SubtitleItem *item = shown->item;
    if (!shown->uploaded) {
        /* the textures live while the cue is on screen; the pixels stay with the cue until it is freed,
           because a cue can leave the screen and come back (a timing change, the clock stepping back) */
        for (int i = 0; i < item->image_count; i++)
            shown->textures[i] = gfx_tex_create(item->images[i].w, item->images[i].h, false, item->images[i].rgba);
        shown->uploaded = true;
    }
    SDL_Rect video = video_rect();
    float canvas_w = item->canvas_w > 0 ? item->canvas_w : g.status.video_width;
    float canvas_h = item->canvas_h > 0 ? item->canvas_h : g.status.video_height;
    if (canvas_w <= 0 || canvas_h <= 0) return;
    float scale_x = video.w / canvas_w, scale_y = video.h / canvas_h;
    /* the size setting grows bitmaps about the bottom centre of the picture, where subtitles sit */
    float anchor_x = video.x + video.w / 2.0f, anchor_y = video.y + video.h;
    for (int i = 0; i < item->image_count; i++) {
        const SubtitleImage *image = &item->images[i];
        const Tex *tex = &shown->textures[i];
        float x = video.x + image->x * scale_x, y = video.y + image->y * scale_y;
        float w = image->w * scale_x, h = image->h * scale_y;
        float scale = settings()->subtitle_scale;
        x = anchor_x + (x - anchor_x) * scale;
        y = anchor_y + (y - anchor_y) * scale;
        gfx_image(tex, 0, 0, (float)tex->w, (float)tex->h, x, y - lift, w * scale, h * scale, COLOR_TEXT, 0);
    }
}


static void draw_subtitles(float lift) {
    SDL_Rect video = video_rect();
    for (int i = 0; i < g.shown_count; i++) {
        if (g.shown[i].item->image_count) draw_subtitle_images(&g.shown[i], lift);
        else if (g.shown[i].item->text) subtitle_text_draw(g.shown[i].item->text, 160, UI_W - 320, video.y + video.h * 0.92f - lift);
    }
}

static const char *resolution_label(int width, int height) {
    if (width >= 3200 || height >= 2000) return "4K";
    if (width >= 1800 || height >= 1000) return "1080p";
    if (width >= 1200 || height >= 700) return "720p";
    return "SD";
}

/* A row of small outlined badges ("1080p", "HEVC 10-bit", "DTS 5.1"); returns the width used. */
static float draw_badges(float x, float y, const char *const *labels, int count) {
    float start = x;
    for (int i = 0; i < count; i++) {
        if (!labels[i] || !labels[i][0]) continue;
        float w = text_width(FONT_SEMIBOLD, 22, labels[i]) + 24;
        gfx_rrect_stroke(x, y, w, 38, 10, 1.5f, HEX(0xFFFFFF80));
        text_draw(FONT_SEMIBOLD, 22, x + 12, y + 6, HEX(0xFFFFFFE0), labels[i]);
        x += w + 12;
    }
    return x - start;
}

static void draw_top_bar(void) {
    const PlayerStatus *s = &g.status;
    gfx_gradient(0, 0, UI_W, 220, HEX(0x000000A0), HEX(0x00000000), true);
    float badges_y = 66;
    char video[32], subtitle[48] = "";
    snprintf(video, sizeof video, "%s%s", s->video_format, s->video_bit_depth >= 10 ? " 10-bit" : "");
    if (s->subtitle_track_current >= 0) {
        const char *label = s->subtitle_tracks[s->subtitle_track_current].label;
        const char *format = strstr(label, " · ");
        snprintf(subtitle, sizeof subtitle, "CC %s", format ? format + strlen(" · ") : label);
    }
    const char *badges[] = {resolution_label(s->video_width, s->video_height), video, s->audio_format, subtitle};
    draw_badges(80, badges_y, badges, 4);

    /* the clock makes way for the track panel, which slides in over that corner */
    gfx_alpha(g.osd_alpha.value * (1 - g.menu_slide.value));
    char clock[8];
    time_t now = time(NULL);
    strftime(clock, sizeof clock, "%H:%M", localtime(&now));
    text_draw_fit(FONT_BOLD, 40, UI_W - 80 - 300, 56, 300, 2, COLOR_TEXT, clock);
    int64_t position = player_position_pts_ns(g.player);
    if (s->duration_ns > 0 && position >= 0) {
        time_t ends = now + (time_t)((s->duration_ns - (position - s->start_pts_ns)) / 1000000000LL);
        char ends_text[32], line[48];
        strftime(ends_text, sizeof ends_text, "%H:%M", localtime(&ends));
        snprintf(line, sizeof line, "Ends at %s", ends_text);
        text_draw_fit(FONT_SEMIBOLD, 26, UI_W - 80 - 300, 110, 300, 2, COLOR_DIM, line);
    }
    gfx_alpha(g.osd_alpha.value);
}

/* Key caps with drawn arrows (UI fonts don't all have arrow glyphs), right-aligned at right. */
typedef struct {
    Icon icons[2];
    int icon_count;
    const char *key; /* text key cap ("OK", "CH") when there are no icons */
    const char *action;
} KeyHint;

#define KEY_HINT_GAP 34.0f
#define KEY_HINT_SIZE 24.0f

/* The hints shown now (the skip as Settings has it; Chapters only when there are any). */
static int key_hints(KeyHint *hints, char *skip_label, size_t skip_size) {
    const PlayerStatus *s = &g.status;
    snprintf(skip_label, skip_size, "%d s", settings()->seek_step_s);
    KeyHint all[4] = {{{ICON_BACK, ICON_FORWARD}, 2, NULL, skip_label},
                        {{ICON_PLAY}, 0, "OK", s->paused || s->state == PLAYER_ENDED ? "Play" : "Pause"},
                        {{ICON_UP, ICON_DOWN}, 2, NULL, "Quick settings"},
                        {{ICON_PLAY}, 0, "CH", "Chapters"}};
    int count = s->chapter_count > 1 ? 4 : 3;
    memcpy(hints, all, sizeof all);
    return count;
}

static float key_hint_width(const KeyHint *hint) {
    float caps = hint->icon_count ? hint->icon_count * (40 + 6) - 6 : text_width(FONT_BOLD, 20, hint->key) + 24;
    return caps + 12 + text_width(FONT_SEMIBOLD, KEY_HINT_SIZE, hint->action);
}

/* How wide the hints are, for what shares their row (the title). */
static float key_hints_width(void) {
    KeyHint hints[4];
    char skip_label[16];
    int count = key_hints(hints, skip_label, sizeof skip_label);
    float total = 0;
    for (int i = 0; i < count; i++) total += key_hint_width(&hints[i]) + (i ? KEY_HINT_GAP : 0);
    return total;
}

static void draw_key_hints(float right, float y) {
    KeyHint hints[4];
    char skip_label[16];
    int count = key_hints(hints, skip_label, sizeof skip_label);
    const float cap_h = 40, icon_cap_w = 40, gap = KEY_HINT_GAP, size = KEY_HINT_SIZE;
    float widths[4];
    for (int i = 0; i < count; i++) widths[i] = key_hint_width(&hints[i]);
    float x = right - key_hints_width();
    for (int i = 0; i < count; i++) {
        float cap_x = x;
        if (hints[i].icon_count) {
            for (int j = 0; j < hints[i].icon_count; j++) {
                gfx_rrect(cap_x, y, icon_cap_w, cap_h, 10, HEX(0xFFFFFF26));
                icon_draw(hints[i].icons[j], cap_x + icon_cap_w / 2, y + cap_h / 2, 18, COLOR_TEXT);
                cap_x += icon_cap_w + 6;
            }
            cap_x -= 6;
        } else {
            float key_w = text_width(FONT_BOLD, 20, hints[i].key) + 24;
            gfx_rrect(cap_x, y, key_w, cap_h, 10, HEX(0xFFFFFF26));
            text_draw(FONT_BOLD, 20, cap_x + 12, y + 8, COLOR_TEXT, hints[i].key);
            cap_x += key_w;
        }
        text_draw(FONT_SEMIBOLD, size, cap_x + 12, y + 5, COLOR_DIM, hints[i].action);
        x += widths[i] + gap;
    }
}

static void draw_bottom_bar(int64_t position) {
    const PlayerStatus *s = &g.status;
    gfx_gradient(0, UI_H - 360, UI_W, 360, HEX(0x00000000), HEX(0x000000D8), true);
    /* the file name, then a round play/pause button beside the bar, as in Home Hub's players; the
       name shares its row with the key hints, so it ends before them (all of the row when the menu
       hides them) */
    bool hints_shown = g.menu_slide.value < 0.01f;
    float title_w = UI_W - 80 - 80 - (hints_shown ? key_hints_width() + 48 : 0);
    text_draw_fit(FONT_DISPLAY, 38, 80, UI_H - 250, title_w, 0, COLOR_TEXT, g.title);
    const float button = 84, button_x = 80, row_y = UI_H - 170, mid = row_y + button / 2;
    gfx_shadow(button_x, row_y + 4, button, button, button / 2, 20, HEX(0x00000080));
    gfx_rrect(button_x, row_y, button, button, button / 2, COLOR_FOCUS);
    icon_draw(s->paused || s->state == PLAYER_ENDED ? ICON_PLAY : ICON_PAUSE, button_x + button / 2 + (s->paused ? 3 : 0), mid, 38,
              COLOR_ON_FOCUS);
    int64_t content = position >= 0 ? position - s->start_pts_ns : 0;
    char remaining[40] = "";
    if (s->duration_ns > 0) {
        char clock[32];
        format_clock(s->duration_ns - content, clock, sizeof clock);
        snprintf(remaining, sizeof remaining, "−%s", clock);
    }
    float elapsed_w = text_width(FONT_MONO, 28, "0:00:00") + 24, remaining_w = text_width(FONT_MONO, 28, "−0:00:00") + 8;
    text_draw(FONT_MONO, 28, button_x + button + 24, mid - 18, COLOR_TEXT, g.osd_clock);
    text_draw_fit(FONT_MONO, 28, UI_W - 80 - remaining_w, mid - 18, remaining_w, 2, COLOR_DIM, remaining);
    const float bar_x = button_x + button + 24 + elapsed_w, bar_w = UI_W - 80 - remaining_w - 24 - bar_x, bar_h = 12;
    const float bar_y = mid - bar_h / 2;
    float played = s->duration_ns > 0 ? CLAMP((float)content / (float)s->duration_ns, 0.0f, 1.0f) : 0;
    float buffered = s->duration_ns > 0 && s->buffered_pts_ns > 0
                         ? CLAMP((float)(s->buffered_pts_ns - s->start_pts_ns) / (float)s->duration_ns, played, 1.0f)
                         : played;
    gfx_rrect(bar_x, bar_y, bar_w, bar_h, bar_h / 2, COLOR_TRACK);
    gfx_rrect(bar_x, bar_y, bar_w * buffered, bar_h, bar_h / 2, HEX(0xFFFFFF59));
    gfx_rrect(bar_x, bar_y, MAX(bar_h, bar_w * played), bar_h, bar_h / 2, COLOR_TEXT);
    for (int i = 1; i < s->chapter_count && s->duration_ns > 0; i++) { /* chapter marks: gaps in the bar */
        float mark_x = bar_x + bar_w * (float)s->chapter_starts_ns[i] / (float)s->duration_ns;
        gfx_rect(mark_x - 2, bar_y - 1, 4, bar_h + 2, HEX(0x000000B0));
    }
    float knob_x = bar_x + bar_w * played, knob = s->seeking ? 34 : 26;
    gfx_shadow(knob_x - knob / 2, mid - knob / 2 + 2, knob, knob, knob / 2, 10, HEX(0x00000080));
    gfx_rrect(knob_x - knob / 2, mid - knob / 2, knob, knob, knob / 2, COLOR_TEXT);
    if (s->seeking) {
        /* where the seek is going, above the knob */
        float bubble_w = text_width(FONT_MONO, 30, g.osd_clock) + 44;
        float bubble_x = CLAMP(knob_x - bubble_w / 2, bar_x, bar_x + bar_w - bubble_w);
        gfx_rrect(bubble_x, bar_y - 84, bubble_w, 58, 29, COLOR_FOCUS);
        text_draw(FONT_MONO, 30, bubble_x + 22, bar_y - 74, COLOR_ON_FOCUS, g.osd_clock);
    }
    if (g.menu_slide.value < 0.01f) draw_key_hints(UI_W - 80, UI_H - 246);
}

static void draw_buffering(void) {
    float t = g.buffering_alpha.value;
    if (t <= 0.01f) return;
    const float cx = UI_W / 2.0f, cy = UI_H / 2.0f, radius = 30;
    gfx_alpha(t);
    spinner_draw(cx, cy + 2, radius, g.spinner_phase, HEX(0x00000066)); /* keeps it visible on a bright picture */
    spinner_draw(cx, cy, radius, g.spinner_phase, COLOR_TEXT);
    gfx_alpha(1);
}

static void draw_pulse(void) {
    float t = g.pulse.value; /* 1 → 0 */
    if (t <= 0.01f) return;
    float size = 150 * (1.25f - 0.25f * t);
    float x = UI_W / 2.0f - size / 2, y = UI_H / 2.0f - size / 2;
    gfx_shadow(x, y + 6, size, size, size / 2, 30, with_alpha(HEX(0x00000080), t));
    gfx_frost_rrect(x, y, size, size, size / 2, with_alpha(HEX(0x3A4258D0), t), with_alpha(HEX(0x1A1E2AD8), t));
    gfx_rrect_stroke(x, y, size, size, size / 2, 2, with_alpha(HEX(0xFFFFFF33), t));
    icon_draw(g.pulse_icon, UI_W / 2.0f + (g.pulse_icon == ICON_PLAY ? 6 : 0), UI_H / 2.0f, size * 0.42f, with_alpha(COLOR_TEXT, t));
}

static void draw_stats(void) {
    const PlayerStatus *s = &g.status;
    char lines[5][96];
    snprintf(lines[0], sizeof lines[0], "File opened  %lld ms", (long long)s->opened_ms);
    snprintf(lines[1], sizeof lines[1], "TV decoder ready  %lld ms", (long long)s->loaded_ms);
    snprintf(lines[2], sizeof lines[2], "First picture  %lld ms", (long long)s->first_frame_ms);
    snprintf(lines[3], sizeof lines[3], "Audio  %s",
             s->audio_reencoded ? "decoded by Outplay, sent as Dolby Digital 5.1" : s->audio_in_software ? "decoded by Outplay" : "TV decoder");
    snprintf(lines[4], sizeof lines[4], "%s", s->video_desc);
    const float x = 96, y = 240, w = 620, h = 300;
    gfx_frost_rrect(x, y, w, h, 28, HEX(0x262C3CE6), HEX(0x141824EE));
    gfx_rrect_stroke(x, y, w, h, 28, 1.5f, HEX(0xFFFFFF1C));
    text_draw(FONT_SEMIBOLD, 26, x + 32, y + 26, COLOR_FAINT, "Playback");
    for (int i = 0; i < 5; i++) text_draw_fit(FONT_MEDIUM, 28, x + 32, y + 74 + i * 42, w - 64, 0, COLOR_TEXT, lines[i]);
}

/* While the file opens: its poster, title and a spinner, over a glow in the poster's colour. */
static void draw_opening(void) {
    char title[256], episode[256];
    display_name(g.title, title, sizeof title, episode, sizeof episode);
    Color tint = poster_tint(g.art, g.title);
    tint.a = 60;
    gfx_shadow(UI_W / 2.0f - 700, UI_H / 2.0f - 500, 1400, 1000, 500, 400, tint);
    /* a tall box for posters, a wide one for stills: neither is cropped to the other's shape */
    bool wide = art_is_wide(g.art);
    const float poster_w = wide ? 640 : 280, poster_h = wide ? 360 : 420;
    const float poster_x = (UI_W - poster_w) / 2, poster_y = wide ? 240 : 200;
    gfx_shadow(poster_x, poster_y + 20, poster_w, poster_h, 22, 50, HEX(0x000000B0));
    poster_draw(g.art, g.title, ICON_FILM, poster_x, poster_y, poster_w, poster_h, 22);
    text_draw_fit(FONT_DISPLAY_SEMI, 48, 160, poster_y + poster_h + 48, UI_W - 320, 1, COLOR_TEXT, title);
    float below = poster_y + poster_h + 116;
    if (episode[0]) {
        text_draw_fit(FONT_MEDIUM, 30, 160, below, UI_W - 320, 1, COLOR_DIM, episode);
        below += 56;
    }
    spinner_draw(UI_W / 2.0f, below + 30, 16, g.spinner_phase, COLOR_DIM);
}

/* When a file ends and another follows: the next one, with a ring counting down to it. */
static void draw_up_next(void) {
    float t = g.up_next_slide.value;
    if (t <= 0.01f || g.current + 1 >= g.queue_count) return;
    const PlayItem *next = &g.queue[g.current + 1];
    char title[256], episode[256];
    display_name(next->title, title, sizeof title, episode, sizeof episode);
    const float w = 760, h = 240, x = UI_W - 96 - w, y = UI_H - 96 - h + (1 - t) * 60;
    gfx_alpha(t);
    gfx_shadow(x, y + 16, w, h, 30, 50, HEX(0x000000B0));
    gfx_frost_rrect(x, y, w, h, 30, HEX(0x2A3142F5), HEX(0x161A25F8));
    gfx_rrect_stroke(x, y, w, h, 30, 1.5f, HEX(0xFFFFFF1C));
    const float art_h = h - 48, art_w = art_is_wide(next->art) ? art_h * 16 / 9 : art_h * 2 / 3;
    poster_draw(next->art, next->title, ICON_FILM, x + 24, y + 24, art_w, art_h, 16);
    float text_x = x + 24 + art_w + 28, text_w = w - (text_x - x) - 28;
    text_draw(FONT_SEMIBOLD, 24, text_x, y + 30, COLOR_ACCENT, "UP NEXT");
    text_draw_fit(FONT_BOLD, 36, text_x, y + 64, text_w, 0, COLOR_TEXT, title);
    if (episode[0]) text_draw_fit(FONT_MEDIUM, 26, text_x, y + 112, text_w, 0, COLOR_DIM, episode);
    int64_t left_ms = MAX(0, g.up_next_deadline_ms - mono_ms());
    float done = 1.0f - (float)left_ms / UP_NEXT_COUNTDOWN_MS;
    char button[48];
    snprintf(button, sizeof button, "Play now  ·  %lld", (long long)((left_ms + 999) / 1000));
    float button_w = text_width(FONT_SEMIBOLD, 26, button) + 48, button_y = y + h - 24 - 56;
    gfx_rrect(text_x, button_y, button_w, 56, 16, HEX(0xFFFFFF26));
    gfx_rrect(text_x, button_y, button_w * done, 56, 16, HEX(0xFFFFFFE8)); /* fills as the countdown runs */
    gfx_clip(text_x, button_y, button_w * done, 56);
    text_draw(FONT_SEMIBOLD, 26, text_x + 24, button_y + 13, HEX(0x0B0D12FF), button);
    gfx_clip(text_x + button_w * done, button_y, button_w * (1 - done) + 1, 56);
    text_draw(FONT_SEMIBOLD, 26, text_x + 24, button_y + 13, COLOR_TEXT, button);
    gfx_clip(0, 0, 0, 0);
    text_draw(FONT_MEDIUM, 24, text_x + button_w + 20, button_y + 15, COLOR_FAINT, "OK plays now  ·  Back stops");
    gfx_alpha(1);
}

#define FAILURE_W 960
#define FAILURE_H 430

static SDL_Rect failure_button(void) {
    const int w = 240, h = 64;
    return (SDL_Rect){(UI_W - w) / 2, (UI_H + FAILURE_H) / 2 - 40 - h, w, h};
}

static void draw_failure(const char *detail) {
    const float w = FAILURE_W, h = FAILURE_H, x = (UI_W - w) / 2, y = (UI_H - h) / 2;
    gfx_frost_rrect(x, y, w, h, 36, HEX(0x262C3CF0), HEX(0x141824F5));
    gfx_rrect_stroke(x, y, w, h, 36, 1.5f, HEX(0xFFFFFF1C));
    icon_draw(ICON_WARNING, UI_W / 2.0f, y + 78, 64, HEX(0xF5C518FF));
    text_draw_fit(FONT_DISPLAY_SEMI, 44, x + 48, y + 128, w - 96, 1, COLOR_TEXT, "Can't play this file");
    text_draw_wrapped(FONT_REGULAR, 28, x + 64, y + 192, w - 128, 3, 6, 1, COLOR_DIM, detail);
    SDL_Rect button = failure_button();
    if (g.failure_button_hovered) gfx_scale(button.x + button.w / 2.0f, button.y + button.h / 2.0f, 1.08f);
    gfx_rrect(button.x, button.y, button.w, button.h, button.h / 2.0f, COLOR_FOCUS);
    text_draw_fit(FONT_BOLD, 26, button.x, button.y + (button.h - text_line_height(FONT_BOLD, 26)) / 2, button.w, 1,
                  COLOR_ON_FOCUS, "Go back");
    gfx_scale(0, 0, 1);
}

static void menu_row_text(const MenuRow *row, const char **title, char *value, size_t size, Icon *icon) {
    static const char *const HEADINGS[] = {"Outplay", "TV", "Audio track", "Subtitles"};
    const PlayerStatus *s = &g.status;
    value[0] = 0;
    *icon = ICON_SUBTITLES;
    switch (row->kind) {
    case MENU_HEADING: *title = HEADINGS[row->track]; break;
    case MENU_SUBTITLES:
        *title = "Subtitles";
        snprintf(value, size, "%s", s->subtitle_track_current >= 0 ? s->subtitle_tracks[s->subtitle_track_current].label : "Off");
        break;
    case MENU_AUDIO_TRACKS:
        *title = "Audio track", *icon = ICON_AUDIO;
        if (s->audio_track_current >= 0)
            snprintf(value, size, "%s · %s", s->audio_tracks[s->audio_track_current].label,
                     s->audio_reencoded ? "as Dolby Digital 5.1" : s->audio_in_software ? "decoded by Outplay" : "TV decoder");
        break;
    case MENU_SUBTITLE_SIZE:
        *title = "Subtitle size", *icon = ICON_TEXT_SIZE;
        snprintf(value, size, "%d%%", (int)(settings()->subtitle_scale * 100 + 0.5f));
        break;
    case MENU_SUBTITLE_DELAY:
        *title = "Subtitle timing", *icon = ICON_TIMING;
        if (g_subtitle_delay_ms == 0) snprintf(value, size, "In sync with the file");
        else snprintf(value, size, "%+.1f s %s", g_subtitle_delay_ms / 1000.0, g_subtitle_delay_ms > 0 ? "later" : "earlier");
        break;
    case MENU_PICTURE_MODE:
        *title = "Picture mode", *icon = ICON_PICTURE;
        snprintf(value, size, "%s", tv_picture_mode());
        break;
    case MENU_SOUND_OUT:
        *title = "Sound out", *icon = ICON_SPEAKER;
        snprintf(value, size, "%s", tv_sound_output());
        break;
    case MENU_SLEEP:
        *title = "Sleep timer", *icon = ICON_MOON;
        snprintf(value, size, "%s", g_sleep_after_file ? "When this file ends" : "Off");
        break;
    case MENU_AUDIO:
        *title = s->audio_tracks[row->track].label, *icon = ICON_AUDIO;
        break;
    case MENU_SUBTITLE_OFF: *title = "Off"; break;
    case MENU_SUBTITLE: *title = s->subtitle_tracks[row->track].label; break;
    }
}

static bool menu_row_current(const MenuRow *row) {
    switch (row->kind) {
    case MENU_AUDIO: return row->track == g.status.audio_track_current;
    case MENU_SUBTITLE_OFF: return g.status.subtitle_track_current < 0;
    case MENU_SUBTITLE: return row->track == g.status.subtitle_track_current;
    default: return false;
    }
}

static bool menu_row_adjustable(const MenuRow *row) {
    return row->kind == MENU_SUBTITLE_SIZE || row->kind == MENU_SUBTITLE_DELAY || row->kind == MENU_PICTURE_MODE ||
           row->kind == MENU_SLEEP;
}

/* webOS-style Quick settings: a tall rounded panel at the right edge. */
static void draw_menu(void) {
    float t = g.menu_slide.value;
    if (t <= 0.01f) return;
    const float panel_w = 560, row_h = 104, heading_h = 64, inset = 40;
    const float panel_y = inset, panel_h = UI_H - 2 * inset;
    float panel_x = UI_W - (panel_w + inset) * t; /* slides in from the right */
    gfx_alpha(t);
    gfx_shadow(panel_x, panel_y + 20, panel_w, panel_h, 40, 70, HEX(0x00000090));
    gfx_rrect(panel_x, panel_y, panel_w, panel_h, 40, HEX(0x141A33FA));
    gfx_rrect_stroke(panel_x, panel_y, panel_w, panel_h, 40, 1.5f, HEX(0xFFFFFF14));
    const char *page_title = g.menu_page == PAGE_MAIN ? "Quick settings" : g.menu_page == PAGE_AUDIO ? "Audio track" : "Subtitles";
    if (g.menu_page != PAGE_MAIN) icon_draw(ICON_BACK, panel_x + 52, panel_y + 74, 30, COLOR_DIM);
    text_draw(FONT_DISPLAY, 36, panel_x + (g.menu_page == PAGE_MAIN ? 40 : 82), panel_y + 50, COLOR_TEXT, page_title);
    float list_top = panel_y + 130;
    gfx_clip(panel_x, list_top, panel_w, panel_h - (list_top - panel_y) - 24);
    float focus_y = 0;
    for (int i = 0; i < g.menu_focus; i++) focus_y += g.menu_rows[i].kind == MENU_HEADING ? heading_h : row_h;
    float scroll = MAX(0, focus_y + row_h - (panel_h - (list_top - panel_y) - 40));
    float y = list_top - scroll;
    bool list_page = g.menu_page != PAGE_MAIN;
    for (int i = 0; i < g.menu_row_count; i++) {
        const MenuRow *row = &g.menu_rows[i];
        const char *title = "";
        char value[160];
        Icon icon;
        menu_row_text(row, &title, value, sizeof value, &icon);
        if (row->kind == MENU_HEADING) {
            if (!list_page) {
                if (i > 0) gfx_rect(panel_x + 40, y + 4, panel_w - 80, 1.5f, HEX(0xFFFFFF1A));
                text_draw(FONT_BOLD, 20, panel_x + 44, y + 22, COLOR_ACCENT, row->track == 0 ? "OUTPLAY" : "TV");
                y += heading_h;
            }
            continue;
        }
        bool focused = i == g.menu_focus;
        if (focused) gfx_rrect(panel_x + 20, y, panel_w - 40, row_h - 10, 30, COLOR_FOCUS);
        Color text = focused ? COLOR_ON_FOCUS : COLOR_TEXT, sub = focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT;
        float text_x = panel_x + 40;
        if (list_page) {
            if (menu_row_current(row)) icon_draw(ICON_CHECK, panel_x + 64, y + (row_h - 10) / 2, 28, focused ? COLOR_ON_FOCUS : COLOR_ACCENT);
            text_x = panel_x + 104;
            text_draw_fit(FONT_BOLD, 28, text_x, y + 30, panel_w - (text_x - panel_x) - 40, 0, text, title);
        } else {
            float circle = 64, circle_x = panel_x + 36, circle_y = y + (row_h - 10 - circle) / 2;
            gfx_rrect(circle_x, circle_y, circle, circle, circle / 2, focused ? COLOR_ACCENT : HEX(0xFFFFFF1A));
            icon_draw(icon, circle_x + circle / 2, circle_y + circle / 2, 30, focused ? COLOR_ON_ACCENT : COLOR_DIM);
            text_x = circle_x + circle + 20;
            float text_w = panel_w - (text_x - panel_x) - 40 - (menu_row_adjustable(row) ? 56 : 0);
            text_draw_fit(FONT_DISPLAY_SEMI, 27, text_x, y + 16, text_w, 0, text, title);
            text_draw_fit(FONT_SEMIBOLD, 21, text_x, y + 54, text_w, 0, sub, value);
            if (menu_row_adjustable(row) && focused) {
                /* ‹ › says ←/→ change it */
                icon_draw(ICON_BACK, panel_x + panel_w - 86, y + (row_h - 10) / 2, 22, sub);
                icon_draw(ICON_FORWARD, panel_x + panel_w - 58, y + (row_h - 10) / 2, 22, sub);
            }
        }
        y += row_h;
    }
    gfx_clip(0, 0, 0, 0);
    gfx_alpha(1);
}

static void draw_toast(void) {
    float t = g.toast_alpha.value;
    if (t <= 0.01f) return;
    float width = text_width(FONT_MEDIUM, 30, g.toast) + 72;
    float y = 40 + 24 * t; /* drops in */
    gfx_alpha(t);
    gfx_shadow((UI_W - width) / 2, y + 8, width, 76, 38, 30, HEX(0x00000080));
    gfx_frost_rrect((UI_W - width) / 2, y, width, 76, 38, HEX(0x2A3142F2), HEX(0x181C28F5));
    text_draw(FONT_MEDIUM, 30, (UI_W - width) / 2 + 36, y + 20, COLOR_TEXT, g.toast);
    gfx_alpha(1);
}

/* ---- the music screen */

#define COVER_SIZE 480.0f
#define COVER_X 150.0f
#define COVER_Y 140.0f
#define RIGHT_X 730.0f
#define RIGHT_W (UI_W - RIGHT_X - 140.0f)
#define SEEK_Y 690.0f
#define CONTROLS_Y 810.0f

static const float BUTTON_RADIUS[MUSIC_BUTTONS] = {34, 42, 58, 42, 34};

static void music_button(int button, float *cx, float *r) {
    float x = RIGHT_X;
    for (int i = 0; i < button; i++) x += 2 * BUTTON_RADIUS[i] + 30;
    *r = BUTTON_RADIUS[button];
    *cx = x + *r;
}

static Color mix_color(Color a, Color b, float t) {
    t = CLAMP(t, 0, 1);
    return RGBA((uint8_t)(a.r + (b.r - a.r) * t), (uint8_t)(a.g + (b.g - a.g) * t), (uint8_t)(a.b + (b.b - a.b) * t),
                (uint8_t)(a.a + (b.a - a.a) * t));
}

bool player_screen_pointer(float x, float y, bool click) {
    if (g.status.state == PLAYER_FAILED && !g.menu_open) {
        SDL_Rect button = failure_button();
        bool hovered = x >= button.x && x <= button.x + button.w && y >= button.y && y <= button.y + button.h;
        if (hovered != g.failure_button_hovered) g.failure_button_hovered = hovered, g.dirty = true;
        return !(hovered && click);
    }
    if (!g.music || g.menu_open) return !click || click_as_ok();
    for (int i = 0; i < MUSIC_BUTTONS; i++) {
        float cx, r;
        music_button(i, &cx, &r);
        if ((x - cx) * (x - cx) + (y - CONTROLS_Y) * (y - CONTROLS_Y) > (r + 8) * (r + 8)) continue;
        if (g.music_focus != i) g.music_focus = i, g.dirty = true;
        if (click) music_press(i);
        return true;
    }
    if (x >= RIGHT_X - 10 && x <= RIGHT_X + RIGHT_W + 10 && y >= SEEK_Y - 24 && y <= SEEK_Y + 28) {
        if (g.music_focus != MUSIC_SEEK) g.music_focus = MUSIC_SEEK, g.dirty = true;
        if (click && g.status.duration_ns > 0) /* a click on the bar goes there */
            player_seek_to(g.player, (int64_t)(g.status.duration_ns * (double)CLAMP((x - RIGHT_X) / RIGHT_W, 0, 1)));
        return true;
    }
    if (click) music_press(MUSIC_PLAY);
    return true;
}

/* Per frame: the bars follow the sound (quick up, slow down), the lyric line, the focus lift. False when
   nothing moved. */
static bool music_animate(float dt, int64_t position) {
    uint8_t levels[SPECTRUM_BANDS];
    bool heard = g.player && !g.status.paused && player_spectrum(g.player, levels);
    bool moving = !g.status.paused || position != g.music_position_drawn;
    g.music_position_drawn = position;
    for (int i = 0; i < SPECTRUM_BANDS; i++) {
        float target = heard ? levels[i] / 255.0f : 0;
        float speed = target > g.bars[i] ? 0.55f : 0.12f;
        g.bars[i] += (target - g.bars[i]) * (1 - powf(1 - speed, dt * 60));
        if (!heard && g.bars[i] < 0.004f) g.bars[i] = 0; /* less than a pixel: settled */
        moving |= g.bars[i] > 0;
    }
    if (g.lyrics.count && position >= 0) {
        int line = lyrics_line_at(&g.lyrics, (position - g.status.start_pts_ns) / NS_PER_MS);
        if (line != g.lyric_line) {
            g.lyric_line = line;
            motion_snap(&g.lyric_slide, 1);
            motion_to(&g.lyric_slide, 0);
        }
    }
    moving |= motion_step(&g.lyric_slide, dt, MOTION_SMOOTH);
    for (int i = 0; i < MUSIC_BUTTONS; i++) {
        motion_to(&g.button_lift[i], g.music_focus == i ? 1 : 0);
        moving |= motion_step(&g.button_lift[i], dt, MOTION_SNAPPY);
    }
    return moving;
}

/* The cover, blown up and dimmed behind everything: the room takes the album's colours. */
static void draw_music_backdrop(void) {
    gfx_clear(COLOR_BACKGROUND);
    const Tex *cover = NULL;
    if (g.art && image_get(g.art, &cover) == IMAGE_READY && cover) {
        float aspect = (float)UI_W / UI_H, sw = cover->w, sh = sw / aspect;
        if (sh > cover->h) sh = cover->h, sw = sh * aspect;
        gfx_image(cover, (cover->w - sw) / 2, (cover->h - sh) / 2, sw, sh, -60, -60, UI_W + 120, UI_H + 120, HEX(0xFFFFFF60), 0);
    }
    Color tint = poster_tint(g.art, g.title);
    tint.a = 110;
    gfx_rect(0, 0, UI_W, UI_H, with_alpha(g_theme->music_shade, 0.77f));
    gfx_shadow(-300, -300, 1400, 1300, 600, 500, tint);
    gfx_shadow(UI_W - 900, 400, 1100, 900, 500, 500, with_alpha(g_theme->music_glow, 0.25f));
    gfx_gradient(0, UI_H - 260, UI_W, 260, with_alpha(g_theme->music_shade, 0), with_alpha(g_theme->music_shade, 0.88f), true);
}

static void draw_visualizer(float x, float y, float w, float h, float alpha) {
    const float gap = 6, bar_w = (w - (SPECTRUM_BANDS - 1) * gap) / SPECTRUM_BANDS;
    for (int i = 0; i < SPECTRUM_BANDS; i++) {
        float level = CLAMP(g.bars[i], 0, 1), bar_h = MAX(bar_w, h * level);
        Color color = mix_color(g_theme->spectrum_low, g_theme->spectrum_high, (float)i / SPECTRUM_BANDS);
        color.a = (uint8_t)(color.a * alpha * (0.45f + 0.55f * level));
        gfx_rrect(x + i * (bar_w + gap), y + h - bar_h, bar_w, bar_h, bar_w / 2, color);
    }
}

static void draw_lyrics(float x, float y, float w) {
    float slide = g.lyric_slide.value * 56;
    for (int offset = -1; offset <= 2; offset++) {
        int line = g.lyric_line + offset;
        if (line < 0 || line >= g.lyrics.count) continue;
        bool current = offset == 0;
        float line_y = y + offset * 64 + slide + (offset > 0 ? 14 : 0);
        Color color = current ? COLOR_TEXT : with_alpha(COLOR_DIM, offset == -1 ? 0.35f : offset == 1 ? 0.6f : 0.3f);
        text_draw_fit(current ? FONT_DISPLAY_SEMI : FONT_SEMIBOLD, current ? 42 : 30, x, line_y, w, 0, color,
                      g.lyrics.lines[line].text[0] ? g.lyrics.lines[line].text : "\u266a");
    }
}

static void draw_up_next_list(void) {
    float y = COVER_Y + COVER_SIZE + 56;
    int position = order_position(), shown = 0;
    for (int step = 1; step <= 3; step++) {
        int index = position + step < g.queue_count ? g.order[position + step] : -1;
        if (index < 0) break;
        if (!shown++) text_draw(FONT_BOLD, 22, COVER_X, y, COLOR_ACCENT, "UP NEXT");
        char title[256], episode[64];
        display_name(g.queue[index].title, title, sizeof title, episode, sizeof episode);
        text_draw_fit(FONT_SEMIBOLD, 26, COVER_X, y + 38 + (step - 1) * 46, COVER_SIZE, 0, with_alpha(COLOR_DIM, 1.0f - (step - 1) * 0.25f),
                      title);
    }
}

static void draw_music_button(int button, Icon icon, bool active) {
    float cx, r;
    music_button(button, &cx, &r);
    float lift = CLAMP(g.button_lift[button].value, 0, 1), zoom = 1 + 0.08f * lift;
    gfx_scale(cx, CONTROLS_Y, zoom);
    if (lift > 0.01f) gfx_shadow(cx - r, CONTROLS_Y - r + 10 * lift, 2 * r, 2 * r, r, 30, with_alpha(HEX(0x00000090), lift));
    Color rest = button == MUSIC_PLAY ? COLOR_ACCENT : HEX(0xFFFFFF1C);
    gfx_rrect(cx - r, CONTROLS_Y - r, 2 * r, 2 * r, r, mix_color(rest, COLOR_FOCUS, lift));
    Color ink = mix_color(button == MUSIC_PLAY ? COLOR_ON_ACCENT : active || button == MUSIC_PREVIOUS || button == MUSIC_NEXT ? COLOR_TEXT : COLOR_DIM,
                          COLOR_ON_FOCUS, lift);
    if (active && lift < 0.5f && button != MUSIC_PLAY) ink = COLOR_ACCENT;
    icon_draw(icon, cx, CONTROLS_Y, r * (button == MUSIC_PLAY ? 0.78f : 0.82f), ink);
    if (active) gfx_rrect(cx - 4, CONTROLS_Y + r + 10, 8, 8, 4, COLOR_ACCENT); /* on */
    gfx_scale(0, 0, 1);
}

static void draw_now_playing(int64_t position) {
    const PlayerStatus *s = &g.status;
    draw_music_backdrop();
    /* the cover, glowing in its own colour */
    Color tint = poster_tint(g.art, g.title);
    tint.a = 120;
    gfx_shadow(COVER_X - 20, COVER_Y + 10, COVER_SIZE + 40, COVER_SIZE + 40, 60, 90, tint);
    gfx_shadow(COVER_X, COVER_Y + 26, COVER_SIZE, COVER_SIZE, 30, 50, HEX(0x000000A0));
    poster_draw(g.art, g.title, ICON_MUSIC, COVER_X, COVER_Y, COVER_SIZE, COVER_SIZE, 30);
    draw_up_next_list();

    char title[256], episode[256];
    display_name(g.title, title, sizeof title, episode, sizeof episode);
    const char *song = s->meta_title[0] ? s->meta_title : title;
    char where[64];
    snprintf(where, sizeof where, "%s  \u00b7  %d of %d", s->paused ? "PAUSED" : "NOW PLAYING", order_position() + 1, g.queue_count);
    text_draw(FONT_BOLD, 24, RIGHT_X, COVER_Y + 4, COLOR_ACCENT, where);
    float title_h = text_draw_wrapped(FONT_DISPLAY, 66, RIGHT_X, COVER_Y + 44, RIGHT_W, 2, 4, 0, COLOR_TEXT, song);
    char byline[400] = "";
    const char *parts[3] = {s->meta_artist, s->meta_album, s->meta_year};
    for (int i = 0; i < 3; i++) {
        if (!parts[i][0]) continue;
        size_t used = strlen(byline);
        snprintf(byline + used, sizeof byline - used, "%s%s", used ? "  \u00b7  " : "", parts[i]);
    }
    float line_y = COVER_Y + 44 + title_h + 14;
    if (byline[0]) text_draw_fit(FONT_SEMIBOLD, 32, RIGHT_X, line_y, RIGHT_W, 0, COLOR_DIM, byline), line_y += 50;
    char format[96];
    if (s->sample_rate > 0) snprintf(format, sizeof format, "%s  \u00b7  %.1f kHz", s->audio_format, s->sample_rate / 1000.0);
    else snprintf(format, sizeof format, "%s", s->audio_format);
    text_draw_fit(FONT_SEMIBOLD, 24, RIGHT_X, line_y, RIGHT_W, 0, COLOR_FAINT, format);

    /* lyrics when the song has them, over a quieter visualizer; the visualizer alone otherwise */
    if (g.lyrics.count) {
        draw_visualizer(RIGHT_X, SEEK_Y - 190, RIGHT_W, 150, 0.16f);
        draw_lyrics(RIGHT_X, SEEK_Y - 200, RIGHT_W);
    } else {
        draw_visualizer(RIGHT_X, SEEK_Y - 200, RIGHT_W, 160, 1);
    }

    /* the seek bar: thicker, with a knob, when it has focus */
    int64_t start = s->start_pts_ns, duration = s->duration_ns;
    int64_t elapsed = position >= 0 ? MAX(0, position - start) : 0;
    bool seek_focus = g.music_focus == MUSIC_SEEK;
    float bar_h = seek_focus ? 14 : 8, fraction = duration > 0 ? CLAMP((float)elapsed / duration, 0, 1) : 0;
    gfx_rrect(RIGHT_X, SEEK_Y - bar_h / 2, RIGHT_W, bar_h, bar_h / 2, HEX(0xFFFFFF2E));
    gfx_rrect_hgradient(RIGHT_X, SEEK_Y - bar_h / 2, MAX(bar_h, RIGHT_W * fraction), bar_h, bar_h / 2, g_theme->spectrum_low, g_theme->spectrum_high);
    if (seek_focus) {
        float knob_x = RIGHT_X + RIGHT_W * fraction;
        gfx_shadow(knob_x - 14, SEEK_Y - 10, 28, 28, 14, 16, HEX(0x00000090));
        gfx_rrect(knob_x - 14, SEEK_Y - 14, 28, 28, 14, COLOR_FOCUS);
    }
    char now[32], total[32];
    format_clock(elapsed, now, sizeof now);
    format_clock(duration, total, sizeof total);
    text_draw(FONT_MONO, 24, RIGHT_X, SEEK_Y + 22, COLOR_DIM, now);
    if (duration > 0) text_draw_fit(FONT_MONO, 24, RIGHT_X, SEEK_Y + 22, RIGHT_W, 2, COLOR_DIM, total);

    draw_music_button(MUSIC_SHUFFLE, ICON_SHUFFLE, g_shuffle);
    draw_music_button(MUSIC_PREVIOUS, ICON_PREVIOUS, false);
    draw_music_button(MUSIC_PLAY, s->paused || s->state == PLAYER_ENDED ? ICON_PLAY : ICON_PAUSE, false);
    draw_music_button(MUSIC_NEXT, ICON_NEXT, false);
    draw_music_button(MUSIC_REPEAT, g_repeat == REPEAT_ONE ? ICON_REPEAT_ONE : ICON_REPEAT, g_repeat != REPEAT_OFF);
    text_draw_fit(FONT_SEMIBOLD, 22, RIGHT_X, UI_H - 84, RIGHT_W, 0, COLOR_FAINT,
                  seek_focus ? "Left / Right: 10 s    \u00b7    Down: controls    \u00b7    CH+ / CH\u2212: next / previous song"
                             : "Up: seek    \u00b7    Down: quick settings    \u00b7    CH+ / CH\u2212: next / previous song    \u00b7    Back: stop");
}

void player_screen_draw(void) {
    g.dirty = false;
    const PlayerStatus *s = &g.status;
    bool picture = s->first_frame_ms > 0;
    gfx_clear(picture && s->state != PLAYER_FAILED ? RGBA(0, 0, 0, 0) : RGBA(0, 0, 0, 255));
    int64_t position = player_position_pts_ns(g.player);
    bool music = g.music && s->state != PLAYER_FAILED;
    if (s->state == PLAYER_FAILED) {
        draw_failure(s->error);
    } else if (music) {
        draw_now_playing(position);
    } else if (!picture) {
        draw_opening();
    } else {
        if (s->software_video) draw_software_video();
        float osd = g.osd_alpha.value;
        draw_subtitles(osd * OSD_SUBTITLE_LIFT);
        if (osd > 0.01f) {
            gfx_alpha(osd);
            draw_top_bar();
            draw_bottom_bar(position);
            gfx_alpha(1);
        }
        draw_pulse();
        draw_buffering();
    }
    draw_menu();
    draw_up_next();
    draw_toast();
    if (g.show_stats) draw_stats();
}
