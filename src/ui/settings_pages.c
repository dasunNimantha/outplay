#include "settings_pages.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "../../third_party/cJSON.h"
#include "../core/util.h"
#include "font.h"
#include "gfx.h"
#include "icons.h"
#include "motion.h"
#include "settings.h"
#include "subtitle_draw.h"
#include "theme.h"

typedef enum {
    ROW_SUBTITLE_COLOUR,
    ROW_SUBTITLE_SIZE,
    ROW_SUBTITLE_BACKGROUND,
    ROW_SUBTITLE_LANGUAGE,
    ROW_AUDIO_LANGUAGE,
    ROW_SEEK_STEP,
    ROW_UP_NEXT,
    ROW_SLIDESHOW_TIME,
    ROW_SLIDESHOW_MUSIC,
    ROW_HIDDEN_FOLDERS,
    ROW_VERSION,
    ROW_DECODING,
    ROW_LICENCE,
    ROW_SOURCE,
} SettingsRow;

typedef enum { PAGE_APPEARANCE, PAGE_SUBTITLES, PAGE_PLAYBACK, PAGE_PHOTOS, PAGE_ABOUT, PAGE_COUNT } Page;

#define MAX_PAGE_ROWS 4

static const struct {
    const char *title;
    bool preview; /* the subtitle preview beside the rows */
    SettingsRow rows[MAX_PAGE_ROWS];
    int row_count;
} PAGES[PAGE_COUNT] = {
    [PAGE_APPEARANCE] = {"Appearance", false, {0}, 0}, /* the theme cards, which the browser shows */
    [PAGE_SUBTITLES] = {"Subtitles", true, {ROW_SUBTITLE_COLOUR, ROW_SUBTITLE_SIZE, ROW_SUBTITLE_BACKGROUND, ROW_SUBTITLE_LANGUAGE}, 4},
    [PAGE_PLAYBACK] = {"Playback", false, {ROW_AUDIO_LANGUAGE, ROW_SEEK_STEP, ROW_UP_NEXT}, 3},
    [PAGE_PHOTOS] = {"Photos and folders", false, {ROW_SLIDESHOW_TIME, ROW_SLIDESHOW_MUSIC, ROW_HIDDEN_FOLDERS}, 3},
    [PAGE_ABOUT] = {"About", false, {ROW_VERSION, ROW_DECODING, ROW_LICENCE, ROW_SOURCE}, 4},
};

#define ROW_H 100.0f
#define ROW_GAP 12.0f
/* the preview: a picture of the screen, at 16:9 */
#define PREVIEW_W 720.0f
#define PREVIEW_H (PREVIEW_W * 9 / 16)
#define PREVIEW_GAP 40.0f
#define ARROW_REACH 36.0f /* a click this close to a row's ‹ lowers its value */
#define TITLE_SIZE 44.0f

static struct {
    bool on_page; /* a section's page, else the menu */
    Page page;    /* the page open, or the menu's focus */
    int focus;    /* the row on the page */
    bool about_read;
    char version[32], decoding[96];
    /* where things were last drawn, for the pointer */
    float x, top, width, rows_w, title_x, title_y, crumb_w;
    float lower_arrow_x[MAX_PAGE_ROWS]; /* each row's ‹, or 0 */
} s;

static const char *subtitle_language_label(void) {
    const char *code = settings()->subtitle_language;
    if (strcmp(code, SUBTITLES_OFF) == 0) return "Off (forced lines still show)";
    const char *name = settings_language_name(code);
    return name ? name : "The file's choice";
}

static const char *audio_language_label(void) {
    const char *name = settings_language_name(settings()->audio_language);
    return name ? name : "The file's choice";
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

/* ←/→ change it in place; About's rows only say. */
static bool row_adjustable(SettingsRow row) {
    if (row == ROW_SLIDESHOW_MUSIC) return settings()->slideshow_music[0]; /* on or off, once a folder is chosen */
    return row < ROW_VERSION;
}

static void row_text(SettingsRow row, const char **title, char *value, size_t size) {
    const Settings *v = settings();
    value[0] = 0;
    switch (row) {
    case ROW_SUBTITLE_COLOUR: *title = "Colour", snprintf(value, size, "%s", settings_colour_name(v->subtitle_colour)); break;
    case ROW_SUBTITLE_SIZE:
        *title = "Size", snprintf(value, size, "%d%%", (int)(v->subtitle_scale * 100 + 0.5f));
        break;
    case ROW_SUBTITLE_BACKGROUND:
        *title = "Background", snprintf(value, size, "%s", settings_background_name(v->subtitle_background));
        break;
    case ROW_SUBTITLE_LANGUAGE: *title = "Language", snprintf(value, size, "%s", subtitle_language_label()); break;
    case ROW_AUDIO_LANGUAGE: *title = "Audio language", snprintf(value, size, "%s", audio_language_label()); break;
    case ROW_SEEK_STEP: *title = "Skip with Left / Right", snprintf(value, size, "%d seconds", v->seek_step_s); break;
    case ROW_UP_NEXT:
        *title = "Up Next", snprintf(value, size, "%s", v->up_next ? "Next episode after 10 s" : "Stop at the end");
        break;
    case ROW_SLIDESHOW_TIME: *title = "Slideshow: time per photo", snprintf(value, size, "%d seconds", v->slideshow_s); break;
    case ROW_SLIDESHOW_MUSIC:
        *title = "Slideshow music";
        if (!v->slideshow_music[0]) snprintf(value, size, "Choose a folder");
        else snprintf(value, size, "%s", v->slideshow_music_on ? v->slideshow_music_name : "Off");
        break;
    case ROW_HIDDEN_FOLDERS: *title = "Hidden folders", snprintf(value, size, "%s", v->show_hidden_folders ? "Shown dimmed" : "Not shown"); break;
    case ROW_VERSION: *title = "Version", snprintf(value, size, "Outplay %s", s.version); break;
    case ROW_DECODING: *title = "10-bit H.264", snprintf(value, size, "%s", s.decoding); break;
    case ROW_LICENCE: *title = "Licence", snprintf(value, size, "GPLv3 · FFmpeg, libsmb2, libnfs (LGPL), dav1d (BSD)"); break;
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
    case ROW_SLIDESHOW_TIME:
        v->slideshow_s = settings_slideshow_time(wrap(settings_slideshow_time_index(v->slideshow_s), step, settings_slideshow_time_count()));
        break;
    case ROW_SLIDESHOW_MUSIC: v->slideshow_music_on = !v->slideshow_music_on; break;
    case ROW_HIDDEN_FOLDERS: v->show_hidden_folders = !v->show_hidden_folders; break;
    default: return;
    }
    settings_save();
}

/* ---- menu and pages */

static int row_count(void) { return PAGES[s.page].row_count; }
static SettingsRow row_at(int index) { return PAGES[s.page].rows[index]; }

/* What a section holds now, for its menu row ("White · 100% · Outline"). */
static void page_summary(Page page, char *out, size_t size) {
    const Settings *v = settings();
    switch (page) {
    case PAGE_APPEARANCE: snprintf(out, size, "%s", g_theme->name); break;
    case PAGE_SUBTITLES:
        snprintf(out, size, "%s · %d%% · %s", settings_colour_name(v->subtitle_colour), (int)(v->subtitle_scale * 100 + 0.5f),
                 settings_background_name(v->subtitle_background));
        break;
    case PAGE_PLAYBACK: snprintf(out, size, "Skip %d s · Up Next %s", v->seek_step_s, v->up_next ? "on" : "off"); break;
    case PAGE_PHOTOS:
        snprintf(out, size, "%d s per photo · Music %s", v->slideshow_s, v->slideshow_music_on ? "on" : "off");
        break;
    default: snprintf(out, size, "Outplay %s", s.version); break;
    }
}

/* Appearance is the theme cards: the browser opens them in its place. */
static SettingsAction open_page(Page page) {
    s.page = page;
    if (page == PAGE_APPEARANCE) return SETTINGS_OPEN_THEMES;
    s.on_page = true, s.focus = 0;
    return SETTINGS_HANDLED;
}

static void back_to_menu(void) { s.on_page = false; } /* s.page stays: the menu focuses the section left */

void settings_pages_reset(void) {
    s.on_page = false, s.page = PAGE_APPEARANCE, s.focus = 0;
}

void settings_pages_focus_appearance(void) {
    s.on_page = false, s.page = PAGE_APPEARANCE;
}

/* ←/→ on the focused row of a page, or OK (or a click) with direction 1. */
static SettingsAction press_row(int direction, bool ok) {
    SettingsRow row = row_at(s.focus);
    if (row == ROW_SLIDESHOW_MUSIC && direction > 0 && (ok || !row_adjustable(row))) return SETTINGS_CHOOSE_MUSIC;
    if (row_adjustable(row)) {
        adjust(row, direction);
    } else if (direction < 0) {
        back_to_menu(); /* ← on a row with nothing to change goes back, as Back does */
    }
    return SETTINGS_HANDLED;
}

SettingsAction settings_pages_key(const KeyPress *kp) {
    if (!s.on_page) {
        switch (kp->key) {
        case K_UP: s.page = (Page)MAX(0, (int)s.page - 1); break;
        case K_DOWN: s.page = (Page)MIN(PAGE_COUNT - 1, (int)s.page + 1); break;
        case K_RIGHT:
        case K_OK: return kp->repeat ? SETTINGS_HANDLED : open_page(s.page);
        case K_LEFT:
        case K_BACK: return SETTINGS_LEAVE;
        default: break;
        }
        return SETTINGS_HANDLED;
    }
    switch (kp->key) {
    case K_UP: s.focus = MAX(0, s.focus - 1); break;
    case K_DOWN: s.focus = MIN(row_count() - 1, s.focus + 1); break;
    case K_LEFT: return press_row(-1, false);
    case K_RIGHT: return press_row(1, false);
    case K_OK: return kp->repeat ? SETTINGS_HANDLED : press_row(1, true);
    case K_BACK:
        if (!kp->repeat) back_to_menu();
        break;
    default: break;
    }
    return SETTINGS_HANDLED;
}

/* ---- layout, shared by drawing and the pointer */

static bool has_preview(void) { return s.on_page && PAGES[s.page].preview; }
static float row_top(int index) { return s.top + index * (ROW_H + ROW_GAP); }
static int visible_rows(void) { return s.on_page ? row_count() : PAGE_COUNT; }

bool settings_pages_title_root_at(float x, float y) {
    return s.crumb_w > 0 && x >= s.title_x && x <= s.title_x + s.crumb_w && y >= s.title_y - 10 &&
           y <= s.title_y + TITLE_SIZE + 20;
}

SettingsAction settings_pages_pointer(float x, float y, bool click) {
    if (settings_pages_title_root_at(x, y)) {
        if (click) back_to_menu();
        return SETTINGS_HANDLED;
    }
    if (x < s.x || x > s.x + s.rows_w) return SETTINGS_OUTSIDE;
    for (int i = 0; i < visible_rows(); i++) {
        float top = row_top(i);
        if (y < top || y > top + ROW_H) continue;
        if (!s.on_page) {
            s.page = (Page)i;
            return click ? open_page((Page)i) : SETTINGS_HANDLED;
        }
        s.focus = i;
        if (!click) return SETTINGS_HANDLED;
        /* on the value's ‹ it goes down; anywhere else on the row up (or open) */
        bool lower = row_adjustable(row_at(i)) && s.lower_arrow_x[i] > 0 && x > s.lower_arrow_x[i] - ARROW_REACH &&
                     x < s.lower_arrow_x[i] + ARROW_REACH;
        return press_row(lower ? -1 : 1, true);
    }
    return SETTINGS_OUTSIDE;
}

/* ---- drawing */

/* A rolling hill in a w x h picture: a wide stadium centred at `centre`, its top at `top` (both
   fractions of the picture), `width` wide, mostly below the picture. */
static void hill(float x, float y, float w, float h, float centre, float top, float width, Color colour) {
    float hill_w = width * w;
    gfx_rrect(x + (centre - width / 2) * w, y + top * h, hill_w, h * 1.2f, hill_w / 2, colour);
}

/* A picture of the screen: a landscape at dusk, the subtitles on it at the size they will be shown
   (the player draws them across the width less 160 on each side, their foot at 92% of the height). */
static void draw_preview(float x, float y) {
    const float w = PREVIEW_W, h = PREVIEW_H, scale = PREVIEW_W / UI_W;
    gfx_shadow(x, y + 14, w, h, 22, 40, HEX(0x00000070));
    gfx_clip(x, y, w, h);
    gfx_gradient(x, y, w, h * 0.62f, HEX(0x1B2350FF), HEX(0xE0866AFF), true);
    gfx_gradient(x, y + h * 0.62f, w, h * 0.38f, HEX(0xE0866AFF), HEX(0x3A2440FF), true);
    gfx_shadow(x + w * 0.66f - 60, y + h * 0.52f - 60, 120, 120, 60, 70, HEX(0xFFC98A90)); /* the sun's glow */
    gfx_rrect(x + w * 0.66f - 26, y + h * 0.52f - 26, 52, 52, 26, HEX(0xFFE2B4FF));
    hill(x, y, w, h, 0.18f, 0.56f, 0.9f, HEX(0x5A3A63FF));
    hill(x, y, w, h, 0.82f, 0.60f, 0.8f, HEX(0x4A3058FF));
    hill(x, y, w, h, 0.45f, 0.70f, 1.1f, HEX(0x2C1E3CFF));
    hill(x, y, w, h, 0.95f, 0.78f, 0.7f, HEX(0x1E1530FF));
    gfx_gradient(x, y + h * 0.55f, w, h * 0.45f, HEX(0x00000000), HEX(0x00000059), true);
    subtitle_text_draw_scaled("Subtitles look like this", x + 160 * scale, w - 320 * scale, y + h * 0.92f, scale);
    gfx_clip(0, 0, 0, 0);
    gfx_rrect_stroke(x, y, w, h, 4, 2, HEX(0xFFFFFF2A));
    text_draw_fit(FONT_SEMIBOLD, 22, x, y + h + 22, w, 1, COLOR_FAINT, "As big as they will be on screen");
}

static void draw_row_box(float x, float y, float w, bool focused) {
    if (focused) {
        gfx_rrect(x, y, w, ROW_H, 30, COLOR_FOCUS);
    } else {
        gfx_frost_rrect(x, y, w, ROW_H, 30, COLOR_CARD_TOP, COLOR_CARD_BOTTOM);
        gfx_rrect_stroke(x, y, w, ROW_H, 30, 1.5f, COLOR_CARD_EDGE);
    }
}

/* title at the left; at the right a value, with ‹ › to change it when focused, or › to open. Returns
   where its ‹ is (drawn when focused), for the pointer; 0 when it has none. */
static float draw_row(float x, float y, float w, const char *title, const char *value, bool focused, bool adjustable,
                      bool opens, const Color *swatch) {
    draw_row_box(x, y, w, focused);
    Color text = focused ? COLOR_ON_FOCUS : COLOR_TEXT, sub = focused ? COLOR_ON_FOCUS_DIM : COLOR_DIM;
    float middle = y + ROW_H / 2;
    text_draw_fit(FONT_DISPLAY_SEMI, 31, x + 36, middle - 21, w * 0.42f, 0, text, title);
    float right = x + w - 40;
    if (opens || adjustable) {
        if (opens || focused) icon_draw(ICON_FORWARD, right - 10, middle, 24, sub);
        right -= 44; /* kept when unfocused, so the value doesn't move as focus comes */
    }
    float value_w = MIN(text_width(FONT_SEMIBOLD, 25, value), w * 0.48f);
    text_draw_fit(FONT_SEMIBOLD, 25, right - value_w, middle - 17, value_w, 2, sub, value);
    float left_end = right - value_w;
    if (swatch) {
        gfx_rrect(left_end - 40, middle - 14, 28, 28, 14, *swatch);
        gfx_rrect_stroke(left_end - 40, middle - 14, 28, 28, 14, 1.5f, HEX(0x00000055));
        left_end -= 48;
    }
    if (!adjustable) return 0;
    if (focused) icon_draw(ICON_BACK, left_end - 24, middle, 24, sub);
    return left_end - 24;
}

void settings_pages_draw_title(float x, float y, bool themes) {
    s.title_x = x, s.title_y = y, s.crumb_w = 0;
    if (!s.on_page && !themes) {
        text_draw(FONT_DISPLAY, TITLE_SIZE, x, y, COLOR_TEXT, "Settings");
        return;
    }
    float root_w = text_draw(FONT_DISPLAY, TITLE_SIZE, x, y, COLOR_FAINT, "Settings");
    s.crumb_w = root_w;
    float after = x + root_w + 18;
    icon_draw(ICON_FORWARD, after + 12, y + TITLE_SIZE * 0.62f, 26, COLOR_FAINT);
    text_draw(FONT_DISPLAY, TITLE_SIZE, after + 42, y, COLOR_TEXT, themes ? PAGES[PAGE_APPEARANCE].title : PAGES[s.page].title);
}

void settings_pages_draw(float x, float top, float width, bool focused) {
    if (!s.about_read) read_about(), s.about_read = true;
    s.x = x, s.top = top, s.width = width;
    s.rows_w = has_preview() ? width - PREVIEW_W - PREVIEW_GAP : width;
    if (!s.on_page) {
        for (int i = 0; i < PAGE_COUNT; i++) {
            char summary[160];
            page_summary((Page)i, summary, sizeof summary);
            draw_row(x, row_top(i), s.rows_w, PAGES[i].title, summary, focused && (int)s.page == i, false, true, NULL);
        }
        return;
    }
    if (has_preview()) draw_preview(x + s.rows_w + PREVIEW_GAP, top);
    for (int i = 0; i < row_count(); i++) {
        SettingsRow row = row_at(i);
        const char *title = "";
        char value[160];
        row_text(row, &title, value, sizeof value);
        Color swatch = settings_colour(settings()->subtitle_colour);
        s.lower_arrow_x[i] = draw_row(x, row_top(i), s.rows_w, title, value, focused && i == s.focus, row_adjustable(row),
                                      row == ROW_SLIDESHOW_MUSIC, row == ROW_SUBTITLE_COLOUR ? &swatch : NULL);
    }
}

const char *settings_pages_hint(void) {
    if (!s.on_page) return "OK: open    ·    Back: the rail";
    if (s.page == PAGE_ABOUT) return "Back: Settings";
    if (row_at(s.focus) == ROW_SLIDESHOW_MUSIC)
        return row_adjustable(ROW_SLIDESHOW_MUSIC) ? "OK: choose a folder    ·    Left / Right: on or off    ·    Back: Settings"
                                                   : "OK: choose a folder    ·    Back: Settings";
    return "Left / Right: change    ·    Back: Settings";
}
