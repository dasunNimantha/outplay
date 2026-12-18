#include "source_form.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/util.h"
#include "font.h"
#include "gfx.h"
#include "icons.h"
#include "motion.h"
#include "theme.h"

#define VALUE_MAX 192
#define COLOR_ERROR HEX(0xFFB4A8FF)

typedef enum { FIELD_HOST, FIELD_PATH, FIELD_USER, FIELD_PASSWORD, FIELD_NAME, FIELD_COUNT } Field;

static const Field DLNA_FIELDS[] = {FIELD_HOST, FIELD_NAME};
static const Field SMB_FIELDS[] = {FIELD_HOST, FIELD_PATH, FIELD_USER, FIELD_PASSWORD, FIELD_NAME};
static const Field NFS_FIELDS[] = {FIELD_HOST, FIELD_PATH, FIELD_NAME};

typedef enum { BUTTON_SUBMIT, BUTTON_CANCEL, BUTTON_REMOVE } Button;

/* ---- on-screen keyboard */

typedef enum { OSK_CHAR, OSK_SHIFT, OSK_LAYOUT, OSK_SPACE, OSK_BACKSPACE, OSK_DONE } OskAction;

typedef struct {
    char text[8];
    OskAction action;
    float units; /* width in key widths; each row adds up to 10 */
} OskKey;

#define OSK_ROWS 5
#define OSK_MAX_KEYS 10

typedef struct {
    OskKey keys[OSK_ROWS][OSK_MAX_KEYS];
    int counts[OSK_ROWS];
} OskLayout;

static OskLayout g_letters, g_symbols;

static void layout_add(OskLayout *layout, int row, const char *text, OskAction action, float units) {
    OskKey *key = &layout->keys[row][layout->counts[row]++];
    snprintf(key->text, sizeof key->text, "%s", text);
    key->action = action;
    key->units = units;
}

static void layout_add_chars(OskLayout *layout, int row, const char *chars) {
    for (const char *p = chars; *p; p++) layout_add(layout, row, (char[]){*p, 0}, OSK_CHAR, 1);
}

/* Rows 0 and 4 are shared; rows 1-3 differ. Addresses, paths and user names need ":", ".", "/",
   "-", "_" and "\" (DOMAIN\user) close at hand. */
static void build_layout(OskLayout *layout, bool symbols) {
    *layout = (OskLayout){0};
    layout_add_chars(layout, 0, "1234567890");
    layout_add_chars(layout, 1, symbols ? "!@#$%^&*()" : "qwertyuiop");
    layout_add_chars(layout, 2, symbols ? "~`+={}[]|;" : "asdfghjkl:");
    layout_add(layout, 3, "", OSK_SHIFT, 1);
    layout_add_chars(layout, 3, symbols ? "'\"<>,?@." : "zxcvbnm.");
    layout_add(layout, 3, "", OSK_BACKSPACE, 1);
    layout_add(layout, 4, symbols ? "abc" : "#+=", OSK_LAYOUT, 1.5f);
    layout_add_chars(layout, 4, "-/");
    layout_add(layout, 4, "space", OSK_SPACE, 3);
    layout_add_chars(layout, 4, "\\_");
    layout_add(layout, 4, "Done", OSK_DONE, 1.5f);
}

/* ---- state */

static struct {
    bool open, existing, busy, keyboard;
    bool remove_armed; /* Remove was pressed once: the next OK removes */
    SourceProtocol protocol;
    char values[FIELD_COUNT][VALUE_MAX];
    int row;    /* 0 protocol, 1..n fields, n+1 buttons */
    int button;
    char error[192];
    int error_row; /* the row the error is about, or -1 */
    int key_row, key_col;
    bool shift, symbols;
    int pill; /* the protocol pill with focus: the pointer can rest on one that isn't chosen */
    float spinner_phase;
    Motion appear, keyboard_rise;
    /* focus lift per control, 0..1: what moves when focus or the pointer moves */
    Motion pill_lift[SOURCE_PROTOCOL_COUNT], field_lift[FIELD_COUNT], button_lift[3], key_lift[OSK_ROWS][OSK_MAX_KEYS];
} f;

static const Field *fields_of(SourceProtocol protocol, int *count) {
    switch (protocol) {
    case SOURCE_SMB: *count = (int)ARRAY_LEN(SMB_FIELDS); return SMB_FIELDS;
    case SOURCE_NFS: *count = (int)ARRAY_LEN(NFS_FIELDS); return NFS_FIELDS;
    default: *count = (int)ARRAY_LEN(DLNA_FIELDS); return DLNA_FIELDS;
    }
}

static int field_count(void) {
    int count;
    fields_of(f.protocol, &count);
    return count;
}

static int buttons_row(void) { return field_count() + 1; }
static int button_count(void) { return f.existing ? 3 : 2; }

/* The field on a row, or -1 for the protocol and button rows. */
static int field_at(int row) {
    int count;
    const Field *fields = fields_of(f.protocol, &count);
    return row >= 1 && row <= count ? (int)fields[row - 1] : -1;
}

static const char *field_label(Field field) {
    switch (field) {
    case FIELD_HOST: return f.protocol == SOURCE_DLNA ? "Address" : "Server";
    case FIELD_PATH: return f.protocol == SOURCE_SMB ? "Share" : "Export";
    case FIELD_USER: return "User name";
    case FIELD_PASSWORD: return "Password";
    case FIELD_NAME: return "Name";
    default: return "";
    }
}

static const char *field_placeholder(Field field) {
    switch (field) {
    case FIELD_HOST: return f.protocol == SOURCE_DLNA ? "192.168.1.20, or its description URL" : "192.168.1.20 or nas.local";
    case FIELD_PATH: return f.protocol == SOURCE_SMB ? "Media" : "/srv/media";
    case FIELD_USER: return "Empty for guest";
    case FIELD_PASSWORD: return "";
    case FIELD_NAME: return "Optional: shown on the card";
    default: return "";
    }
}

static const char *protocol_summary(SourceProtocol protocol) {
    switch (protocol) {
    case SOURCE_SMB: return "A shared folder on Windows, a Mac, or a Samba NAS";
    case SOURCE_NFS: return "An NFS export on a NAS or Linux server";
    default: return "A media server like Plex, Jellyfin or MiniDLNA";
    }
}

void source_form_open(const NetSource *existing) {
    if (!g_letters.counts[0]) build_layout(&g_letters, false), build_layout(&g_symbols, true);
    memset(&f, 0, sizeof f);
    f.open = true;
    f.error_row = -1;
    f.key_row = 1;
    if (existing) {
        f.existing = true;
        f.protocol = existing->protocol;
        const char *values[FIELD_COUNT] = {existing->host, existing->path, existing->user, existing->password, existing->name};
        for (int i = 0; i < FIELD_COUNT; i++) snprintf(f.values[i], VALUE_MAX, "%s", values[i] ? values[i] : "");
        f.row = 1;
    }
    f.pill = (int)f.protocol;
    motion_snap(&f.appear, 0);
    motion_to(&f.appear, 1);
}

void source_form_close(void) { f.open = false; }
bool source_form_is_open(void) { return f.open; }

void source_form_set_status(bool busy, const char *error) {
    f.busy = busy;
    snprintf(f.error, sizeof f.error, "%s", error ? error : "");
    f.error_row = -1;
}

static char *trimmed_copy(const char *text) {
    char *copy = strdup(text);
    char *start = str_trim(copy);
    char *result = *start ? strdup(start) : NULL;
    free(copy);
    return result;
}

NetSource source_form_value(void) {
    NetSource source = {.protocol = f.protocol};
    int count;
    const Field *fields = fields_of(f.protocol, &count);
    for (int i = 0; i < count; i++) {
        Field field = fields[i];
        /* passwords keep their spaces */
        char *value = field == FIELD_PASSWORD ? (f.values[field][0] ? strdup(f.values[field]) : NULL) : trimmed_copy(f.values[field]);
        switch (field) {
        case FIELD_HOST: source.host = value; break;
        case FIELD_PATH: source.path = value; break;
        case FIELD_USER: source.user = value; break;
        case FIELD_PASSWORD: source.password = value; break;
        case FIELD_NAME: source.name = value; break;
        default: free(value); break;
        }
    }
    if (f.protocol == SOURCE_NFS && source.path && source.path[0] != '/') {
        char *rooted = str_printf("/%s", source.path);
        free(source.path);
        source.path = rooted;
    }
    if (f.protocol == SOURCE_SMB && source.path) { /* "\\server\Media" or "/Media" typed as the share */
        char *share = source.path;
        while (*share == '/' || *share == '\\') share++;
        char *clean = strdup(share);
        free(source.path);
        source.path = clean;
    }
    return source;
}

/* Says what's missing, on the row it's about; false when something is. */
static bool check_fields(void) {
    char *host = trimmed_copy(f.values[FIELD_HOST]), *path = trimmed_copy(f.values[FIELD_PATH]);
    const char *problem = NULL;
    int row = -1;
    if (!host) problem = f.protocol == SOURCE_DLNA ? "Enter the server's address" : "Enter the server's name or address", row = 1;
    else if (f.protocol != SOURCE_DLNA && !path) problem = f.protocol == SOURCE_SMB ? "Enter the share's name" : "Enter the export's path", row = 2;
    free(host), free(path);
    char bad_name[96];
    if (!problem) {
        NetSource candidate = source_form_value();
        if (!net_source_check(&candidate, bad_name, sizeof bad_name))
            problem = bad_name, row = strstr(bad_name, "user") ? 3 : 1;
        net_source_free(&candidate);
    }
    if (!problem) return true;
    snprintf(f.error, sizeof f.error, "%s", problem);
    f.error_row = row;
    f.row = row;
    return false;
}

/* ---- editing */

static void insert_text(const char *text) {
    int field = field_at(f.row);
    if (field < 0) return;
    char *value = f.values[field];
    size_t length = strlen(value);
    for (const char *p = text; *p;) {
        size_t bytes = 1; /* whole UTF-8 characters only, never cut in half at the limit */
        while (((unsigned char)p[bytes] & 0xC0) == 0x80) bytes++;
        if (length + bytes > VALUE_MAX - 1) break;
        for (size_t i = 0; i < bytes; i++) {
            char c = p[i];
            if (f.shift && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            value[length++] = c;
        }
        p += bytes;
    }
    value[length] = 0;
    f.shift = false;
    if (f.error_row == f.row) f.error[0] = 0, f.error_row = -1;
}

static void delete_last(void) {
    int field = field_at(f.row);
    if (field < 0) return;
    char *value = f.values[field];
    size_t length = strlen(value);
    while (length > 0 && ((unsigned char)value[length - 1] & 0xC0) == 0x80) length--; /* a whole UTF-8 character */
    if (length > 0) length--;
    value[length] = 0;
}

void source_form_text(const char *text) {
    if (!f.open || f.busy) return;
    f.shift = false; /* typed text comes with its own capitals */
    insert_text(text);
}

static const OskLayout *layout(void) { return f.symbols ? &g_symbols : &g_letters; }

/* ---- keyboard geometry */

#define OSK_X 160.0f
#define OSK_W (UI_W - 2 * OSK_X)
#define OSK_GAP 12.0f
#define OSK_KEY_H 60.0f
#define OSK_PANEL_H 560.0f

static float osk_unit(void) { return (OSK_W - 9 * OSK_GAP) / 10; }

static void key_rect(int row, int col, float top, float *x, float *y, float *w) {
    const OskLayout *keys = layout();
    float left = OSK_X;
    for (int i = 0; i < col; i++) {
        float units = keys->keys[row][i].units;
        left += units * osk_unit() + (units - 1) * OSK_GAP + OSK_GAP;
    }
    float units = keys->keys[row][col].units;
    *x = left;
    *w = units * osk_unit() + (units - 1) * OSK_GAP;
    *y = top + row * (OSK_KEY_H + OSK_GAP);
}

/* The key in another row nearest below or above the focused one. */
static int nearest_col(int from_row, int from_col, int to_row) {
    float x, y, w;
    key_rect(from_row, from_col, 0, &x, &y, &w);
    float centre = x + w / 2, best_gap = 1e9f;
    int best = 0;
    for (int i = 0; i < layout()->counts[to_row]; i++) {
        float kx, ky, kw;
        key_rect(to_row, i, 0, &kx, &ky, &kw);
        float gap = fabsf(kx + kw / 2 - centre);
        if (gap < best_gap) best_gap = gap, best = i;
    }
    return best;
}

static void close_keyboard(bool next_row) {
    f.keyboard = false;
    f.shift = false;
    if (next_row && f.row < buttons_row()) f.row++;
    if (f.row == buttons_row()) f.button = BUTTON_SUBMIT;
}

static void press_key(void) {
    const OskKey *key = &layout()->keys[f.key_row][f.key_col];
    switch (key->action) {
    case OSK_CHAR: insert_text(key->text); break;
    case OSK_SPACE: insert_text(" "); break;
    case OSK_BACKSPACE: delete_last(); break;
    case OSK_SHIFT: f.shift = !f.shift && !f.symbols; break;
    case OSK_LAYOUT:
        f.symbols = !f.symbols;
        f.shift = false;
        break;
    case OSK_DONE: close_keyboard(true); break;
    }
}

static FormAction keyboard_key(const KeyPress *kp) {
    const OskLayout *keys = layout();
    switch (kp->key) {
    case K_LEFT: f.key_col = (f.key_col + keys->counts[f.key_row] - 1) % keys->counts[f.key_row]; break;
    case K_RIGHT: f.key_col = (f.key_col + 1) % keys->counts[f.key_row]; break;
    case K_UP:
        if (f.key_row > 0) f.key_col = nearest_col(f.key_row, f.key_col, f.key_row - 1), f.key_row--;
        break;
    case K_DOWN:
        if (f.key_row < OSK_ROWS - 1) f.key_col = nearest_col(f.key_row, f.key_col, f.key_row + 1), f.key_row++;
        break;
    case K_OK: press_key(); break;
    case K_BACKSPACE: delete_last(); break;
    case K_BACK:
        if (!kp->repeat) close_keyboard(false);
        break;
    default:
        if (kp->key >= K_0 && kp->key <= K_9) insert_text((char[]){(char)('0' + (kp->key - K_0)), 0});
        break;
    }
    return FORM_NOTHING;
}

FormAction source_form_key(const KeyPress *kp) {
    if (!f.open) return FORM_NOTHING;
    if (f.busy) return kp->key == K_BACK && !kp->repeat ? FORM_CANCEL : FORM_NOTHING;
    if (f.keyboard) return keyboard_key(kp);
    int last_row = buttons_row();
    if (kp->key != K_OK) f.remove_armed = false;
    switch (kp->key) {
    case K_UP:
        if (f.row > 0) f.row--;
        if (f.row == 0) f.pill = (int)f.protocol;
        break;
    case K_DOWN:
        if (f.row < last_row) f.row++;
        if (f.row == last_row && f.button >= button_count()) f.button = BUTTON_SUBMIT;
        break;
    case K_LEFT:
    case K_RIGHT: {
        int step = kp->key == K_LEFT ? -1 : 1;
        if (f.row == 0 && !f.existing) {
            f.protocol = (SourceProtocol)CLAMP((int)f.protocol + step, 0, SOURCE_PROTOCOL_COUNT - 1);
            f.pill = (int)f.protocol;
            f.error[0] = 0;
        } else if (f.row == last_row) {
            f.button = CLAMP(f.button + step, 0, button_count() - 1);
        }
        break;
    }
    case K_OK:
        if (kp->repeat) break;
        if (field_at(f.row) >= 0) {
            f.keyboard = true;
            motion_snap(&f.keyboard_rise, 0);
            motion_to(&f.keyboard_rise, 1);
        } else if (f.row == 0) {
            if (f.pill != (int)f.protocol && !f.existing) f.protocol = (SourceProtocol)f.pill, f.error[0] = 0;
            else f.row = 1;
        } else if (f.button == BUTTON_SUBMIT) {
            if (check_fields()) return FORM_SUBMIT;
        } else if (f.button == BUTTON_CANCEL) {
            return FORM_CANCEL;
        } else if (f.button == BUTTON_REMOVE) {
            if (f.remove_armed) return FORM_REMOVE;
            f.remove_armed = true;
        }
        break;
    case K_BACKSPACE: delete_last(); break;
    case K_BACK:
        if (!kp->repeat) return FORM_CANCEL;
        break;
    default:
        /* the remote's number keys type straight into a field: addresses are mostly digits */
        if (kp->key >= K_0 && kp->key <= K_9) insert_text((char[]){(char)('0' + (kp->key - K_0)), 0});
        break;
    }
    return FORM_NOTHING;
}

bool source_form_animate(float dt) {
    if (!f.open) return false;
    bool moving = motion_step(&f.appear, dt, MOTION_SNAPPY);
    moving |= motion_step(&f.keyboard_rise, dt, MOTION_SNAPPY);
    bool form_focus = !f.keyboard;
    for (int i = 0; i < SOURCE_PROTOCOL_COUNT; i++) {
        motion_to(&f.pill_lift[i], form_focus && f.row == 0 && f.pill == i ? 1 : 0);
        moving |= motion_step(&f.pill_lift[i], dt, MOTION_SNAPPY);
    }
    for (int i = 0; i < FIELD_COUNT; i++) {
        motion_to(&f.field_lift[i], form_focus && f.row == i + 1 ? 1 : 0);
        moving |= motion_step(&f.field_lift[i], dt, MOTION_SNAPPY);
    }
    for (int i = 0; i < 3; i++) {
        motion_to(&f.button_lift[i], form_focus && f.row == buttons_row() && f.button == i ? 1 : 0);
        moving |= motion_step(&f.button_lift[i], dt, MOTION_SNAPPY);
    }
    for (int row = 0; row < OSK_ROWS; row++)
        for (int col = 0; col < OSK_MAX_KEYS; col++) {
            motion_to(&f.key_lift[row][col], f.keyboard && row == f.key_row && col == f.key_col ? 1 : 0);
            moving |= motion_step(&f.key_lift[row][col], dt, MOTION_SNAPPY);
        }
    if (f.busy) {
        f.spinner_phase = fmodf(f.spinner_phase + dt * 1.1f, 1.0f);
        moving = true;
    }
    return moving;
}

/* ---- drawing */

#define PANEL_W 1200.0f
#define PANEL_X ((UI_W - PANEL_W) / 2)
#define PANEL_PAD 60.0f
#define FIELDS_TOP 290.0f
#define ROW_H 96.0f
#define BOX_X (PANEL_X + 330.0f)
#define BOX_W (PANEL_X + PANEL_W - PANEL_PAD - BOX_X)

static Color fade(Color c, float alpha) {
    c.a = (uint8_t)CLAMP(c.a * alpha, 0, 255);
    return c;
}

/* What a field shows: dots for a password. */
static void shown_value(Field field, char *out, size_t size) {
    const char *value = f.values[field];
    if (field != FIELD_PASSWORD) {
        snprintf(out, size, "%s", value);
        return;
    }
    out[0] = 0;
    for (size_t i = 0, length = strlen(value); i < length && strlen(out) + 4 < size; i++) strcat(out, "•");
}

/* The end of the text when it's too long for the box, so the caret end stays in view. */
static const char *visible_tail(FontFace face, float size, const char *text, float max_w) {
    while (*text && text_width(face, size, text) > max_w) {
        text++;
        while (((unsigned char)*text & 0xC0) == 0x80) text++;
    }
    return text;
}

static void draw_value(Field field, float x, float y, float w, float h, bool focused, bool caret, float alpha) {
    char shown[VALUE_MAX * 3];
    shown_value(field, shown, sizeof shown);
    float text_size = 27, text_y = y + (h - text_line_height(FONT_MONO, text_size)) / 2;
    if (!shown[0] && !caret) {
        text_draw_fit(FONT_SEMIBOLD, 25, x + 24, y + (h - text_line_height(FONT_SEMIBOLD, 25)) / 2, w - 48, 0,
                      fade(focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, alpha), field_placeholder(field));
        return;
    }
    const char *tail = visible_tail(FONT_MONO, text_size, shown, w - 60);
    float advance = text_draw(FONT_MONO, text_size, x + 24, text_y, fade(focused ? COLOR_ON_FOCUS : COLOR_TEXT, alpha), tail);
    if (caret) gfx_rect(x + 26 + advance, y + 14, 3, h - 28, fade(COLOR_ACCENT, alpha));
}

static Color mix(Color from, Color to, float t) {
    t = CLAMP(t, 0, 1);
    return (Color){(uint8_t)(from.r + (to.r - from.r) * t), (uint8_t)(from.g + (to.g - from.g) * t),
                   (uint8_t)(from.b + (to.b - from.b) * t), (uint8_t)(from.a + (to.a - from.a) * t)};
}

/* Focus grows a control a little and fades it to white, like the browser's cards. */
#define LIFT_ZOOM 0.05f

static void lift_begin(float x, float y, float w, float h, float lift, float radius, float alpha) {
    gfx_scale(x + w / 2, y + h / 2, 1 + LIFT_ZOOM * lift);
    if (lift > 0.01f) gfx_shadow(x, y + 10 * lift, w, h, radius, 26, fade(HEX(0x00000070), alpha * lift));
}

static void lift_end(void) { gfx_scale(0, 0, 1); }

/* lift: 0 rest, 1 focused. */
static void draw_pill(float x, float y, float w, float h, const char *label, bool selected, float lift, bool accent, float alpha) {
    Color rest = selected ? (accent ? COLOR_ACCENT : HEX(0xFFFFFF33)) : HEX(0xFFFFFF14);
    Color text = mix(selected ? (accent ? COLOR_ON_ACCENT : COLOR_TEXT) : COLOR_DIM, COLOR_ON_FOCUS, lift);
    lift_begin(x, y, w, h, lift, h / 2, alpha);
    gfx_rrect(x, y, w, h, h / 2, fade(mix(rest, COLOR_FOCUS, lift), alpha));
    text_draw_fit(FONT_BOLD, 26, x + 16, y + (h - text_line_height(FONT_BOLD, 26)) / 2, w - 32, 1, fade(text, alpha), label);
    lift_end();
}

static float panel_height(void) { return FIELDS_TOP + field_count() * ROW_H + 24 + 72 + 110; }
static float panel_top(float alpha) { return (UI_H - panel_height()) / 2 + (1 - alpha) * 30; }

static const char *button_label(int button) {
    switch (button) {
    case BUTTON_SUBMIT: return f.existing ? "Save" : "Add";
    case BUTTON_REMOVE: return f.remove_armed ? "Select again to remove" : "Remove";
    default: return "Cancel";
    }
}

static float button_width(int button) { return MAX(200.0f, text_width(FONT_BOLD, 26, button_label(button)) + 64); }

static bool inside(float x, float y, float left, float top, float w, float h) {
    return x >= left && x <= left + w && y >= top && y <= top + h;
}

static FormAction press_ok(void) { return source_form_key(&(KeyPress){.key = K_OK}); }

/* The Magic Remote pointer: pointing focuses, clicking does what OK would. */
FormAction source_form_pointer(float px, float py, bool click) {
    if (!f.open || f.busy) return FORM_NOTHING;
    if (f.keyboard) {
        float keys_top = UI_H - OSK_PANEL_H + 186;
        const OskLayout *keys = layout();
        for (int row = 0; row < OSK_ROWS; row++)
            for (int col = 0; col < keys->counts[row]; col++) {
                float x, y, w;
                key_rect(row, col, keys_top, &x, &y, &w);
                if (!inside(px, py, x, y, w, OSK_KEY_H)) continue;
                f.key_row = row, f.key_col = col;
                return click ? press_ok() : FORM_NOTHING;
            }
        if (py >= UI_H - OSK_PANEL_H) return FORM_NOTHING;
        if (!click) return FORM_NOTHING;
        close_keyboard(false); /* a click above the keyboard goes to the form */
    }
    float top = panel_top(1), x = PANEL_X + PANEL_PAD;
    for (int i = 0; i < SOURCE_PROTOCOL_COUNT && !f.existing; i++) {
        if (!inside(px, py, x + i * 172, top + 172, 156, 64)) continue;
        f.row = 0, f.pill = i;
        if (click && (int)f.protocol != i) f.protocol = (SourceProtocol)i, f.error[0] = 0;
        return FORM_NOTHING;
    }
    for (int i = 0; i < field_count(); i++) {
        if (!inside(px, py, x, top + FIELDS_TOP + i * ROW_H, BOX_X + BOX_W - x, 72)) continue;
        f.row = i + 1;
        return click ? press_ok() : FORM_NOTHING;
    }
    float button_x = x, buttons_y = top + FIELDS_TOP + field_count() * ROW_H + 24;
    for (int i = 0; i < button_count(); i++) {
        if (inside(px, py, button_x, buttons_y, button_width(i), 72)) {
            if (f.button != i || f.row != buttons_row()) f.remove_armed = false;
            f.row = buttons_row(), f.button = i;
            return click ? press_ok() : FORM_NOTHING;
        }
        button_x += button_width(i) + 18;
    }
    return FORM_NOTHING;
}

static void draw_panel(float alpha) {
    float top = panel_top(alpha);
    gfx_shadow(PANEL_X, top + 30, PANEL_W, panel_height(), 40, 80, fade(HEX(0x000000A0), alpha));
    gfx_frost_rrect(PANEL_X, top, PANEL_W, panel_height(), 40, fade(g_theme->panel_top, alpha), fade(g_theme->panel_bottom, alpha));
    gfx_rrect_stroke(PANEL_X, top, PANEL_W, panel_height(), 40, 1.5f, fade(COLOR_CARD_EDGE, alpha));
    float x = PANEL_X + PANEL_PAD;
    text_draw(FONT_DISPLAY, 42, x, top + 48, fade(COLOR_TEXT, alpha), f.existing ? "Edit network source" : "Add a network source");
    text_draw(FONT_SEMIBOLD, 25, x, top + 112, fade(COLOR_FAINT, alpha), protocol_summary(f.protocol));

    /* the protocol: fixed once added (another protocol is another source) */
    for (int i = 0; i < SOURCE_PROTOCOL_COUNT; i++) {
        bool selected = (int)f.protocol == i;
        if (f.existing && !selected) continue;
        draw_pill(x + (f.existing ? 0 : i * 172), top + 172, 156, 64, source_protocol_name((SourceProtocol)i), selected,
                  f.pill_lift[i].value, true, alpha);
    }

    int count;
    const Field *fields = fields_of(f.protocol, &count);
    for (int i = 0; i < count; i++) {
        Field field = fields[i];
        float row_y = top + FIELDS_TOP + i * ROW_H;
        bool editing = f.row == i + 1 && f.keyboard;
        float lift = f.field_lift[i].value;
        text_draw(FONT_BOLD, 26, x, row_y + 22, fade(f.error_row == i + 1 ? COLOR_ERROR : COLOR_DIM, alpha), field_label(field));
        /* the wide boxes grow less than the small controls */
        gfx_scale(BOX_X + BOX_W / 2, row_y + 36, 1 + 0.012f * lift);
        if (lift > 0.01f) gfx_shadow(BOX_X, row_y + 8 * lift, BOX_W, 72, 22, 24, fade(HEX(0x00000070), alpha * lift));
        gfx_rrect(BOX_X, row_y, BOX_W, 72, 22, fade(mix(editing ? HEX(0xFFFFFF26) : HEX(0xFFFFFF12), COLOR_FOCUS, lift), alpha));
        if (lift < 0.99f)
            gfx_rrect_stroke(BOX_X, row_y, BOX_W, 72, 22, 1.5f,
                             fade(f.error_row == i + 1 ? COLOR_ERROR : editing ? COLOR_ACCENT : COLOR_CARD_EDGE, alpha * (1 - lift)));
        draw_value(field, BOX_X, row_y, BOX_W, 72, lift > 0.5f, false, alpha);
        lift_end();
    }

    float buttons_y = top + FIELDS_TOP + count * ROW_H + 24;
    float button_x = x;
    for (int i = 0; i < button_count(); i++) {
        draw_pill(button_x, buttons_y, button_width(i), 72, button_label(i), i == BUTTON_SUBMIT, f.button_lift[i].value,
                  i == BUTTON_SUBMIT, alpha);
        button_x += button_width(i) + 18;
    }

    float status_y = buttons_y + 72 + 34;
    if (f.busy) {
        spinner_draw(x + 14, status_y + 16, 12, f.spinner_phase, fade(COLOR_DIM, alpha));
        text_draw(FONT_SEMIBOLD, 25, x + 44, status_y, fade(COLOR_DIM, alpha),
                  f.protocol == SOURCE_DLNA ? "Looking for the media server…" : "Connecting to the share…");
    } else if (f.error[0]) {
        icon_draw(ICON_WARNING, x + 14, status_y + 16, 28, fade(COLOR_ERROR, alpha));
        text_draw_fit(FONT_SEMIBOLD, 25, x + 44, status_y, PANEL_W - 2 * PANEL_PAD - 44, 0, fade(COLOR_ERROR, alpha), f.error);
    } else if (field_at(f.row) >= 0) {
        text_draw(FONT_SEMIBOLD, 23, x, status_y, fade(COLOR_FAINT, alpha), "OK to type · the number keys type digits");
    }
}

static void draw_keyboard(float rise) {
    int field = field_at(f.row);
    if (field < 0) return;
    float top = UI_H - OSK_PANEL_H * rise;
    gfx_shadow(0, top - 20, UI_W, OSK_PANEL_H + 40, 0, 60, HEX(0x00000090));
    gfx_frost_rrect(0, top, UI_W, OSK_PANEL_H + 40, 40, g_theme->keyboard_top, g_theme->keyboard_bottom);
    text_draw(FONT_BOLD, 26, OSK_X, top + 34, COLOR_DIM, field_label((Field)field));
    gfx_rrect(OSK_X, top + 78, OSK_W, 80, 24, COLOR_FOCUS);
    draw_value((Field)field, OSK_X, top + 78, OSK_W, 80, true, true, 1);
    float keys_top = top + 186;
    const OskLayout *keys = layout();
    for (int row = 0; row < OSK_ROWS; row++)
        for (int col = 0; col < keys->counts[row]; col++) {
            const OskKey *key = &keys->keys[row][col];
            float x, y, w;
            key_rect(row, col, keys_top, &x, &y, &w);
            float lift = f.key_lift[row][col].value;
            bool lit = key->action == OSK_SHIFT && f.shift;
            Color rest = lit ? COLOR_ACCENT : key->action == OSK_CHAR ? HEX(0xFFFFFF1C) : HEX(0xFFFFFF10);
            Color ink = mix(lit ? COLOR_ON_ACCENT : COLOR_TEXT, COLOR_ON_FOCUS, lift);
            lift_begin(x, y, w, OSK_KEY_H, lift, 16, 1);
            gfx_rrect(x, y, w, OSK_KEY_H, 16, mix(rest, COLOR_FOCUS, lift));
            if (key->action == OSK_SHIFT) {
                icon_draw(ICON_SHIFT, x + w / 2, y + OSK_KEY_H / 2, 26, f.symbols ? fade(ink, 0.3f) : ink);
            } else if (key->action == OSK_BACKSPACE) {
                icon_draw(ICON_BACKSPACE, x + w / 2, y + OSK_KEY_H / 2, 28, ink);
            } else {
                char label[8];
                snprintf(label, sizeof label, "%s", key->text);
                if (key->action == OSK_CHAR && f.shift && label[0] >= 'a' && label[0] <= 'z') label[0] = (char)(label[0] - 'a' + 'A');
                FontFace face = key->action == OSK_CHAR ? FONT_MONO : FONT_BOLD;
                float size = key->action == OSK_CHAR ? 30 : 25;
                text_draw_fit(face, size, x, y + (OSK_KEY_H - text_line_height(face, size)) / 2, w, 1, ink, label);
            }
            lift_end();
        }
}

void source_form_draw(void) {
    if (!f.open) return;
    float alpha = CLAMP(f.appear.value, 0, 1);
    gfx_rect(0, 0, UI_W, UI_H, fade(g_theme->scrim, alpha));
    draw_panel(alpha);
    if (f.keyboard) draw_keyboard(CLAMP(f.keyboard_rise.value, 0, 1));
}
