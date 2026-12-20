#include "settings_list.h"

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

/* The list from top to bottom: headings, the subtitle sample, and rows (the only items that take
   focus). */
typedef enum { ITEM_HEADING, ITEM_SAMPLE, ITEM_ROW } ItemKind;

static const struct {
    ItemKind kind;
    const char *heading;
    SettingsRow row;
} ITEMS[] = {
    {ITEM_HEADING, "Appearance"},
    {ITEM_ROW, NULL, ROW_THEME},
    {ITEM_HEADING, "Subtitles"},
    {ITEM_SAMPLE},
    {ITEM_ROW, NULL, ROW_SUBTITLE_COLOUR},
    {ITEM_ROW, NULL, ROW_SUBTITLE_SIZE},
    {ITEM_ROW, NULL, ROW_SUBTITLE_BACKGROUND},
    {ITEM_ROW, NULL, ROW_SUBTITLE_LANGUAGE},
    {ITEM_HEADING, "Playback"},
    {ITEM_ROW, NULL, ROW_AUDIO_LANGUAGE},
    {ITEM_ROW, NULL, ROW_SEEK_STEP},
    {ITEM_ROW, NULL, ROW_UP_NEXT},
    {ITEM_HEADING, "About"},
    {ITEM_ROW, NULL, ROW_VERSION},
    {ITEM_ROW, NULL, ROW_DECODING},
    {ITEM_ROW, NULL, ROW_LICENCE},
    {ITEM_ROW, NULL, ROW_SOURCE},
};
#define ITEM_COUNT ((int)ARRAY_LEN(ITEMS))

#define HEADING_H 76.0f
#define SAMPLE_H 170.0f
#define ROW_H 104.0f

static struct {
    int focus; /* index into ITEMS: always a row */
    Motion scroll;
    bool about_read;
    char version[32], decoding[96];
    /* where the list was last drawn, for the pointer */
    float x, top, width, bottom;
} s;

static float item_height(int index) {
    return ITEMS[index].kind == ITEM_HEADING ? HEADING_H : ITEMS[index].kind == ITEM_SAMPLE ? SAMPLE_H + 16 : ROW_H;
}

static float item_offset(int index) {
    float offset = 0;
    for (int i = 0; i < index; i++) offset += item_height(i);
    return offset;
}

static int first_row(void) {
    for (int i = 0; i < ITEM_COUNT; i++)
        if (ITEMS[i].kind == ITEM_ROW) return i;
    return 0;
}

/* The next row from `from` in `direction`, or `from` at either end. */
static int next_row(int from, int direction) {
    for (int i = from + direction; i >= 0 && i < ITEM_COUNT; i += direction)
        if (ITEMS[i].kind == ITEM_ROW) return i;
    return from;
}

/* ---- values */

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

/* ←/→ change it in place; Theme opens the chooser instead. */
static bool row_adjustable(SettingsRow row) { return row > ROW_THEME && row < ROW_VERSION; }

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

/* ---- keys, pointer */

void settings_list_reset(void) {
    s.focus = first_row();
    motion_snap(&s.scroll, 0);
}

void settings_list_focus_theme(void) {
    for (int i = 0; i < ITEM_COUNT; i++)
        if (ITEMS[i].kind == ITEM_ROW && ITEMS[i].row == ROW_THEME) s.focus = i;
}

static SettingsListAction press(int direction) {
    SettingsRow row = ITEMS[s.focus].row;
    if (row == ROW_THEME) return direction > 0 ? SETTINGS_LIST_OPEN_THEMES : SETTINGS_LIST_LEAVE;
    if (!row_adjustable(row)) return direction < 0 ? SETTINGS_LIST_LEAVE : SETTINGS_LIST_NOTHING;
    adjust(row, direction);
    return SETTINGS_LIST_NOTHING;
}

SettingsListAction settings_list_key(const KeyPress *kp) {
    if (ITEMS[s.focus].kind != ITEM_ROW) s.focus = first_row();
    switch (kp->key) {
    case K_UP: s.focus = next_row(s.focus, -1); break;
    case K_DOWN: s.focus = next_row(s.focus, 1); break;
    case K_LEFT: return press(-1);
    case K_RIGHT: return press(1);
    case K_OK: return kp->repeat ? SETTINGS_LIST_NOTHING : press(1);
    default: break;
    }
    return SETTINGS_LIST_NOTHING;
}

SettingsListAction settings_list_pointer(float x, float y, bool click) {
    if (x < s.x || x > s.x + s.width || y < s.top || y > s.bottom) return SETTINGS_LIST_NOTHING;
    float offset = y - s.top + s.scroll.value;
    for (int i = 0; i < ITEM_COUNT; i++) {
        float item_top = item_offset(i);
        if (offset < item_top || offset >= item_top + item_height(i)) continue;
        if (ITEMS[i].kind != ITEM_ROW) return SETTINGS_LIST_NOTHING;
        s.focus = i;
        return click ? press(1) : SETTINGS_LIST_NOTHING;
    }
    return SETTINGS_LIST_NOTHING;
}

bool settings_list_animate(float dt) {
    float visible = s.bottom - s.top;
    if (visible <= 0) return false;
    float focus_top = item_offset(s.focus), focus_bottom = focus_top + ROW_H;
    /* a heading (and the sample) above the first row of a section stays in view with it */
    for (int i = s.focus - 1; i >= 0 && ITEMS[i].kind != ITEM_ROW; i--) focus_top = item_offset(i);
    float scroll = s.scroll.target;
    if (focus_bottom - scroll > visible) scroll = focus_bottom - visible;
    if (focus_top - scroll < 0) scroll = focus_top;
    motion_to(&s.scroll, MAX(0, scroll));
    return motion_step(&s.scroll, dt, MOTION_SMOOTH);
}

/* ---- drawing */

/* A frame of film behind a sample line, drawn the way the player draws subtitles. */
static void draw_sample(float x, float y, float w) {
    gfx_rrect_hgradient(x, y, w, SAMPLE_H, 24, HEX(0x3A4F6BFF), HEX(0xC9A27AFF));
    gfx_gradient(x, y + SAMPLE_H * 0.45f, w, SAMPLE_H * 0.55f, HEX(0x00000000), HEX(0x00000066), true);
    subtitle_text_draw("Subtitles look like this", x + 30, w - 60, y + SAMPLE_H - 22);
}

static void draw_row(SettingsRow row, float x, float y, float w, bool focused) {
    const char *title = "";
    char value[160];
    row_text(row, &title, value, sizeof value);
    if (focused) gfx_rrect(x, y, w, ROW_H - 12, 30, COLOR_FOCUS);
    Color text = focused ? COLOR_ON_FOCUS : COLOR_TEXT, sub = focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT;
    float circle = 60, circle_x = x + 18, circle_y = y + (ROW_H - 12 - circle) / 2;
    gfx_rrect(circle_x, circle_y, circle, circle, circle / 2, focused ? COLOR_ACCENT : HEX(0xFFFFFF1A));
    icon_draw(row_icon(row), circle_x + circle / 2, circle_y + circle / 2, 28, focused ? COLOR_ON_ACCENT : COLOR_DIM);
    float text_x = circle_x + circle + 24, text_w = x + w - text_x - 110;
    text_draw_fit(FONT_DISPLAY_SEMI, 28, text_x, y + 14, text_w, 0, text, title);
    float value_x = text_x;
    if (row == ROW_SUBTITLE_COLOUR) { /* a swatch of the colour */
        gfx_rrect(value_x, y + 55, 26, 26, 13, settings_colour(settings()->subtitle_colour));
        gfx_rrect_stroke(value_x, y + 55, 26, 26, 13, 1.5f, HEX(0x00000055));
        value_x += 38;
    }
    text_draw_fit(FONT_SEMIBOLD, 22, value_x, y + 55, text_w - (value_x - text_x), 0, sub, value);
    if (!focused) return;
    float middle = y + (ROW_H - 12) / 2;
    if (row_adjustable(row)) { /* ‹ › says ←/→ change it */
        icon_draw(ICON_BACK, x + w - 76, middle, 24, sub);
        icon_draw(ICON_FORWARD, x + w - 44, middle, 24, sub);
    } else if (row == ROW_THEME) { /* › opens the chooser */
        icon_draw(ICON_FORWARD, x + w - 44, middle, 24, sub);
    }
}

void settings_list_draw(float x, float top, float width, float bottom, bool focused) {
    if (!s.about_read) read_about(), s.about_read = true;
    if (ITEMS[s.focus].kind != ITEM_ROW) s.focus = first_row();
    s.x = x, s.top = top, s.width = width, s.bottom = bottom;
    gfx_clip(x - 40, top - 10, width + 80, bottom - top + 10);
    float y = top - s.scroll.value;
    for (int i = 0; i < ITEM_COUNT; i++) {
        float h = item_height(i);
        if (y + h >= top - 20 && y <= bottom) {
            if (ITEMS[i].kind == ITEM_HEADING) {
                if (i > 0) gfx_rect(x, y + 10, width, 1.5f, HEX(0xFFFFFF1A));
                text_draw(FONT_BOLD, 22, x + 4, y + 30, COLOR_ACCENT, ITEMS[i].heading);
            } else if (ITEMS[i].kind == ITEM_SAMPLE) {
                /* large sizes wrap and outgrow the strip: kept inside it (and the list) */
                float clip_top = MAX(y, top - 10), clip_bottom = MIN(y + SAMPLE_H, bottom);
                gfx_clip(x, clip_top, width, MAX(0, clip_bottom - clip_top));
                draw_sample(x, y, width);
                gfx_clip(x - 40, top - 10, width + 80, bottom - top + 10);
            } else {
                draw_row(ITEMS[i].row, x, y, width, focused && i == s.focus);
            }
        }
        y += h;
    }
    gfx_clip(0, 0, 0, 0);
}
