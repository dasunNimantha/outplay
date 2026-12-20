#include "settings_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "../../third_party/cJSON.h"
#include "../core/util.h"
#include "font.h"
#include "gfx.h"
#include "motion.h"
#include "settings.h"
#include "subtitle_draw.h"
#include "theme.h"

typedef enum {
    ROW_THEME,
    ROW_SUBTITLE_COLOUR,
    ROW_SUBTITLE_SIZE,
    ROW_SUBTITLE_BACKGROUND,
    ROW_SUBTITLE_LANGUAGE,
    ROW_AUDIO_LANGUAGE,
    ROW_SEEK_STEP,
    ROW_UP_NEXT,
    ROW_VERSION,
    ROW_DECODING,
    ROW_LICENCE,
    ROW_SOURCE,
} SettingsRow;

#define MAX_ROWS 6

static const struct {
    const char *title;
    Icon icon;
    SettingsRow rows[MAX_ROWS];
    int row_count;
} SECTIONS[SETTINGS_SECTION_COUNT] = {
    [SETTINGS_APPEARANCE] = {"Appearance", ICON_PICTURE, {ROW_THEME}, 1},
    [SETTINGS_SUBTITLES] = {"Subtitles", ICON_SUBTITLES,
                            {ROW_SUBTITLE_COLOUR, ROW_SUBTITLE_SIZE, ROW_SUBTITLE_BACKGROUND, ROW_SUBTITLE_LANGUAGE}, 4},
    [SETTINGS_PLAYBACK] = {"Playback", ICON_PLAY, {ROW_AUDIO_LANGUAGE, ROW_SEEK_STEP, ROW_UP_NEXT}, 3},
    [SETTINGS_ABOUT] = {"About", ICON_DOCUMENT, {ROW_VERSION, ROW_DECODING, ROW_LICENCE, ROW_SOURCE}, 4},
};

static struct {
    bool open;
    SettingsSection section;
    int focus;
    Motion appear;
    char version[32], decoding[96];
} s;

/* ---- sections */

const char *settings_section_title(SettingsSection section) { return SECTIONS[section].title; }
Icon settings_section_icon(SettingsSection section) { return SECTIONS[section].icon; }

static const char *subtitle_language_label(void) {
    const char *code = settings()->subtitle_language;
    if (strcmp(code, SUBTITLES_OFF) == 0) return "Off unless I turn them on";
    const char *name = settings_language_name(code);
    return name ? name : "The file's choice";
}

static const char *audio_language_label(void) {
    const char *name = settings_language_name(settings()->audio_language);
    return name ? name : "The file's choice";
}

void settings_section_summary(SettingsSection section, char *out, size_t size) {
    const Settings *v = settings();
    switch (section) {
    case SETTINGS_APPEARANCE: snprintf(out, size, "Theme: %s", g_theme->name); break;
    case SETTINGS_SUBTITLES:
        snprintf(out, size, "%s · %d%% · %s", settings_colour_name(v->subtitle_colour), (int)(v->subtitle_scale * 100 + 0.5f),
                 settings_background_name(v->subtitle_background));
        break;
    case SETTINGS_PLAYBACK: snprintf(out, size, "Seek %d s · Up Next %s", v->seek_step_s, v->up_next ? "on" : "off"); break;
    default: snprintf(out, size, "Version, video decoding, licences"); break;
    }
}

/* ---- about */

static char *app_folder(void) {
    char executable[1024];
    ssize_t length = readlink("/proc/self/exe", executable, sizeof executable - 1);
    if (length <= 0) return NULL;
    executable[length] = 0;
    char *slash = strrchr(executable, '/');
    if (slash) *slash = 0;
    return strdup(executable);
}

static void read_about(void) {
    snprintf(s.version, sizeof s.version, "Development build");
    snprintf(s.decoding, sizeof s.decoding, "In Outplay");
    char *folder = app_folder();
    if (!folder) return;
    char *path = str_printf("%s/appinfo.json", folder);
    char *text = file_read(path, NULL);
    cJSON *root = text ? cJSON_Parse(text) : NULL;
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (cJSON_IsString(version)) snprintf(s.version, sizeof s.version, "%s", version->valuestring);
    cJSON_Delete(root);
    free(text), free(path);
    /* the helper's binary is 64-bit: it runs where the kernel is (src/player/video_decoder.c) */
    char *helper = str_printf("%s/outplay-vdec", folder);
    struct utsname system;
    const char *machine = uname(&system) == 0 ? system.machine : "";
    if (access(helper, X_OK) == 0 && strcmp(machine, "aarch64") == 0)
        snprintf(s.decoding, sizeof s.decoding, "64-bit decoder helper: faster 10-bit H.264");
    else if (strncmp(machine, "arm", 3) == 0)
        snprintf(s.decoding, sizeof s.decoding, "In Outplay: this TV's kernel is 32-bit");
    free(helper), free(folder);
}

/* ---- rows */

static int row_count(void) { return SECTIONS[s.section].row_count; }
static SettingsRow row_at(int index) { return SECTIONS[s.section].rows[index]; }

static bool row_adjustable(SettingsRow row) { return row < ROW_VERSION; }

static Icon row_icon(SettingsRow row) {
    switch (row) {
    case ROW_THEME: return ICON_PICTURE;
    case ROW_SUBTITLE_SIZE: return ICON_TEXT_SIZE;
    case ROW_SUBTITLE_COLOUR:
    case ROW_SUBTITLE_BACKGROUND:
    case ROW_SUBTITLE_LANGUAGE: return ICON_SUBTITLES;
    case ROW_AUDIO_LANGUAGE: return ICON_AUDIO;
    case ROW_SEEK_STEP: return ICON_FORWARD;
    case ROW_UP_NEXT: return ICON_NEXT;
    case ROW_DECODING: return ICON_FILM;
    case ROW_SOURCE: return ICON_SHARE;
    default: return ICON_DOCUMENT;
    }
}

static void row_text(SettingsRow row, const char **title, char *value, size_t size) {
    const Settings *v = settings();
    value[0] = 0;
    switch (row) {
    case ROW_THEME: *title = "Theme", snprintf(value, size, "%s · %s", g_theme->name, g_theme->description); break;
    case ROW_SUBTITLE_COLOUR: *title = "Colour", snprintf(value, size, "%s", settings_colour_name(v->subtitle_colour)); break;
    case ROW_SUBTITLE_SIZE:
        *title = "Size", snprintf(value, size, "%d%% (also in Quick settings)", (int)(v->subtitle_scale * 100 + 0.5f));
        break;
    case ROW_SUBTITLE_BACKGROUND:
        *title = "Background", snprintf(value, size, "%s", settings_background_name(v->subtitle_background));
        break;
    case ROW_SUBTITLE_LANGUAGE: *title = "Language", snprintf(value, size, "%s", subtitle_language_label()); break;
    case ROW_AUDIO_LANGUAGE: *title = "Audio language", snprintf(value, size, "%s", audio_language_label()); break;
    case ROW_SEEK_STEP: *title = "Skip with Left / Right", snprintf(value, size, "%d seconds", v->seek_step_s); break;
    case ROW_UP_NEXT:
        *title = "Up Next", snprintf(value, size, "%s", v->up_next ? "Play the next episode after 10 s" : "Stop at the end");
        break;
    case ROW_VERSION: *title = "Version", snprintf(value, size, "Outplay %s", s.version); break;
    case ROW_DECODING: *title = "10-bit H.264 decoding", snprintf(value, size, "%s", s.decoding); break;
    case ROW_LICENCE:
        *title = "Licence", snprintf(value, size, "GPLv3 · carries FFmpeg, libsmb2, libnfs (LGPL)");
        break;
    case ROW_SOURCE: *title = "Source code", snprintf(value, size, "github.com/dasunNimantha/outplay"); break;
    }
}

static int wrap(int value, int step, int count) { return ((value + step) % count + count) % count; }

/* The subtitle language choices: the file's choice, off, then the languages. */
static int subtitle_language_position(void) {
    const char *code = settings()->subtitle_language;
    if (strcmp(code, SUBTITLES_OFF) == 0) return 1;
    int index = settings_language_index(code);
    return index <= 0 ? 0 : index + 1;
}

static void set_subtitle_language_position(int position) {
    Settings *v = settings();
    if (position == 1) snprintf(v->subtitle_language, sizeof v->subtitle_language, "%s", SUBTITLES_OFF);
    else snprintf(v->subtitle_language, sizeof v->subtitle_language, "%s", settings_language_code(position == 0 ? 0 : position - 1));
}

static void adjust(SettingsRow row, int step) {
    Settings *v = settings();
    switch (row) {
    case ROW_THEME:
        theme_use(wrap(theme_index(), step, theme_count()));
        snprintf(v->theme, sizeof v->theme, "%s", g_theme->id);
        break;
    case ROW_SUBTITLE_COLOUR: v->subtitle_colour = wrap(v->subtitle_colour, step, settings_colour_count()); break;
    case ROW_SUBTITLE_SIZE:
        v->subtitle_scale = CLAMP(v->subtitle_scale + step * SUBTITLE_SCALE_STEP, SUBTITLE_SCALE_MIN, SUBTITLE_SCALE_MAX);
        break;
    case ROW_SUBTITLE_BACKGROUND:
        v->subtitle_background = (SubtitleBackground)wrap(v->subtitle_background, step, SUBTITLE_BACKGROUND_COUNT);
        break;
    case ROW_SUBTITLE_LANGUAGE: set_subtitle_language_position(wrap(subtitle_language_position(), step, settings_language_count() + 1)); break;
    case ROW_AUDIO_LANGUAGE: {
        int index = MAX(0, settings_language_index(v->audio_language));
        snprintf(v->audio_language, sizeof v->audio_language, "%s", settings_language_code(wrap(index, step, settings_language_count())));
        break;
    }
    case ROW_SEEK_STEP:
        v->seek_step_s = settings_seek_step(wrap(settings_seek_step_index(v->seek_step_s), step, settings_seek_step_count()));
        break;
    case ROW_UP_NEXT: v->up_next = !v->up_next; break;
    default: return;
    }
    settings_save();
}

/* ---- open, keys */

void settings_screen_open(SettingsSection section) {
    s.open = true;
    s.section = section;
    s.focus = 0;
    if (section == SETTINGS_ABOUT) read_about();
    motion_snap(&s.appear, 0);
    motion_to(&s.appear, 1);
}

void settings_screen_close(void) { s.open = false; }
bool settings_screen_is_open(void) { return s.open; }

void settings_screen_key(const KeyPress *kp) {
    if (!s.open) return;
    switch (kp->key) {
    case K_UP: s.focus = MAX(0, s.focus - 1); break;
    case K_DOWN: s.focus = MIN(row_count() - 1, s.focus + 1); break;
    case K_LEFT: adjust(row_at(s.focus), -1); break;
    case K_RIGHT:
    case K_OK: adjust(row_at(s.focus), 1); break;
    case K_BACK:
    case K_EXIT: settings_screen_close(); break;
    default: break;
    }
}

bool settings_screen_animate(float dt) { return s.open && motion_step(&s.appear, dt, MOTION_SNAPPY); }

/* ---- drawing */

#define PANEL_W 1100.0f
#define PANEL_X ((UI_W - PANEL_W) / 2)
#define HEADER_H 130.0f
#define PREVIEW_H 220.0f
#define ROW_H 112.0f

static float preview_height(void) { return s.section == SETTINGS_SUBTITLES ? PREVIEW_H + 24 : 0; }
static float panel_height(void) { return HEADER_H + preview_height() + row_count() * ROW_H + 40; }
static float panel_top(void) { return (UI_H - panel_height()) / 2 + (1 - CLAMP(s.appear.value, 0, 1)) * 30; }
static float rows_top(void) { return panel_top() + HEADER_H + preview_height(); }

void settings_screen_pointer(float x, float y, bool click) {
    if (!s.open) return;
    if (x < PANEL_X || x > PANEL_X + PANEL_W) {
        if (click) settings_screen_close();
        return;
    }
    int row = (int)((y - rows_top()) / ROW_H);
    if (y < rows_top() || row < 0 || row >= row_count()) return;
    s.focus = row;
    if (click) adjust(row_at(row), 1);
}

/* A frame of film behind a sample line, drawn the way the player draws subtitles. */
static void draw_preview(float x, float y, float w) {
    gfx_rrect_hgradient(x, y, w, PREVIEW_H, 24, HEX(0x3A4F6BFF), HEX(0xC9A27AFF));
    gfx_gradient(x, y + PREVIEW_H * 0.45f, w, PREVIEW_H * 0.55f, HEX(0x00000000), HEX(0x00000066), true);
    gfx_clip(x, y, w, PREVIEW_H);
    subtitle_text_draw("This is how subtitles will look", x + 30, w - 60, y + PREVIEW_H - 26);
    gfx_clip(0, 0, 0, 0);
}

static void draw_row(SettingsRow row, float x, float y, float w, bool focused) {
    const char *title = "";
    char value[160];
    row_text(row, &title, value, sizeof value);
    if (focused) gfx_rrect(x, y, w, ROW_H - 12, 30, COLOR_FOCUS);
    Color text = focused ? COLOR_ON_FOCUS : COLOR_TEXT, sub = focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT;
    float circle = 64, circle_x = x + 16, circle_y = y + (ROW_H - 12 - circle) / 2;
    gfx_rrect(circle_x, circle_y, circle, circle, circle / 2, focused ? COLOR_ACCENT : HEX(0xFFFFFF1A));
    icon_draw(row_icon(row), circle_x + circle / 2, circle_y + circle / 2, 30, focused ? COLOR_ON_ACCENT : COLOR_DIM);
    float text_x = circle_x + circle + 24, arrows_w = row_adjustable(row) ? 80 : 0;
    float text_w = x + w - text_x - 24 - arrows_w;
    text_draw_fit(FONT_DISPLAY_SEMI, 28, text_x, y + 16, text_w, 0, text, title);
    float value_x = text_x;
    if (row == ROW_SUBTITLE_COLOUR) { /* a swatch of the colour */
        gfx_rrect(value_x, y + 58, 26, 26, 13, settings_colour(settings()->subtitle_colour));
        gfx_rrect_stroke(value_x, y + 58, 26, 26, 13, 1.5f, HEX(0x00000055));
        value_x += 38;
    }
    text_draw_fit(FONT_SEMIBOLD, 22, value_x, y + 58, text_w - (value_x - text_x), 0, sub, value);
    if (row_adjustable(row) && focused) { /* ‹ › says ←/→ change it */
        icon_draw(ICON_BACK, x + w - 76, y + (ROW_H - 12) / 2, 24, sub);
        icon_draw(ICON_FORWARD, x + w - 44, y + (ROW_H - 12) / 2, 24, sub);
    }
}

void settings_screen_draw(void) {
    if (!s.open) return;
    float alpha = CLAMP(s.appear.value, 0, 1), top = panel_top(), h = panel_height();
    gfx_alpha(alpha);
    gfx_rect(0, 0, UI_W, UI_H, g_theme->scrim);
    gfx_shadow(PANEL_X, top + 20, PANEL_W, h, 40, 70, HEX(0x00000090));
    gfx_frost_rrect(PANEL_X, top, PANEL_W, h, 40, g_theme->panel_top, g_theme->panel_bottom);
    gfx_rrect_stroke(PANEL_X, top, PANEL_W, h, 40, 1.5f, HEX(0xFFFFFF14));
    icon_draw(ICON_BACK, PANEL_X + 64, top + 70, 30, COLOR_DIM);
    text_draw(FONT_DISPLAY, 40, PANEL_X + 100, top + 46, COLOR_TEXT, SECTIONS[s.section].title);
    const char *hint = s.section == SETTINGS_ABOUT ? "Back: close" : "Left / Right: change    ·    Back: close";
    text_draw(FONT_SEMIBOLD, 22, PANEL_X + PANEL_W - 48 - text_width(FONT_SEMIBOLD, 22, hint), top + 60, COLOR_FAINT, hint);
    if (s.section == SETTINGS_SUBTITLES) draw_preview(PANEL_X + 40, top + HEADER_H, PANEL_W - 80);
    float y = rows_top();
    for (int i = 0; i < row_count(); i++, y += ROW_H) draw_row(row_at(i), PANEL_X + 24, y, PANEL_W - 48, i == s.focus);
    gfx_alpha(1);
}
