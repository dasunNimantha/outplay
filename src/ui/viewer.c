#include "viewer.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/util.h"
#include "../library/entries.h"
#include "../library/picture.h"
#include "../tv_settings.h"
#include "font.h"
#include "gfx.h"
#include "icons.h"
#include "motion.h"
#include "settings.h"
#include "slideshow_music.h"
#include "theme.h"

#define TAG "viewer"
#define INFO_VISIBLE_MS 3500
#define FADE_SPEED 9.0f
/* How often a slideshow checks for the next photo and the song's title. */
#define SLIDESHOW_TICK_MS 100
/* fit-width pages are drawn this tall at most (the GPU's texture limit is at least 4096) */
#define MAX_PAGE_H 4096
#define SCROLL_STEP 240.0f
/* the key hints along the bottom */
#define HINTS_Y (UI_H - 96.0f)
#define CAP_H 44.0f
#define ICON_CAP_W 44.0f

/* ---- the loader: one thread per viewer, decoding photos or drawing pages off the UI thread */

typedef struct {
    int key; /* photo index, or page * 2 + fit_width */
    unsigned char *rgba;
    int w, h, full_w, full_h;
    char error[128];
} Picture;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    bool stop;
    /* photos */
    char **paths;
    int path_count;
    /* a PDF: opened by the thread (slow over a share) */
    char *pdf_path;
    PdfDocument *pdf;
    int page_count;    /* 0 until opened, -1 when it couldn't be */
    char open_error[128];
    /* what to make next, most wanted first */
    int wanted[4];
    int wanted_count;
    /* made, waiting for the UI thread */
    Picture done[4];
    int done_count;
    void (*notify)(void);
} Loader;

static void loader_free(Loader *loader) {
    for (int i = 0; i < loader->path_count; i++) free(loader->paths[i]);
    free(loader->paths);
    for (int i = 0; i < loader->done_count; i++) free(loader->done[i].rgba);
    pdf_close(loader->pdf);
    free(loader->pdf_path);
    pthread_mutex_destroy(&loader->lock);
    pthread_cond_destroy(&loader->wake);
    free(loader);
}

/* A page's pixel size for the screen: whole on screen, or the screen's width (fit_width). */
static void page_pixels(PdfDocument *pdf, int page, bool fit_width, int *w, int *h) {
    double page_w = 595, page_h = 842; /* A4 when the page doesn't say */
    pdf_page_size(pdf, page, &page_w, &page_h);
    double scale = fit_width ? UI_W * 0.9 / page_w : MIN(UI_W * 0.96 / page_w, UI_H * 0.96 / page_h);
    if (page_h * scale > MAX_PAGE_H) scale = MAX_PAGE_H / page_h;
    *w = MAX(1, (int)(page_w * scale)), *h = MAX(1, (int)(page_h * scale));
}

static void *loader_thread(void *arg) {
    Loader *loader = arg;
    if (loader->pdf_path) {
        char error[128] = "";
        PdfDocument *pdf = pdf_open(loader->pdf_path, error, sizeof error);
        int pages = pdf ? pdf_page_count(pdf) : 0;
        pthread_mutex_lock(&loader->lock);
        loader->pdf = pdf;
        loader->page_count = pdf && pages > 0 ? pages : -1;
        snprintf(loader->open_error, sizeof loader->open_error, "%s", pdf ? (pages > 0 ? "" : "This PDF has no pages") : error);
        pthread_mutex_unlock(&loader->lock);
        if (loader->notify) loader->notify();
    }
    pthread_mutex_lock(&loader->lock);
    while (!loader->stop) {
        if (!loader->wanted_count || loader->done_count == (int)ARRAY_LEN(loader->done)) {
            pthread_cond_wait(&loader->wake, &loader->lock);
            continue;
        }
        int key = loader->wanted[0];
        memmove(loader->wanted, loader->wanted + 1, sizeof loader->wanted[0] * (size_t)--loader->wanted_count);
        pthread_mutex_unlock(&loader->lock);
        Picture made = {.key = key};
        int64_t started = mono_ms();
        if (loader->pdf) {
            int page = key / 2;
            page_pixels(loader->pdf, page, key % 2, &made.w, &made.h);
            made.rgba = pdf_render(loader->pdf, page, made.w, made.h);
            if (!made.rgba) snprintf(made.error, sizeof made.error, "Couldn't draw this page");
        } else if (key >= 0 && key < loader->path_count) {
            made.rgba = picture_load(loader->paths[key], UI_W, UI_H, &made.w, &made.h, &made.full_w, &made.full_h, made.error,
                                     sizeof made.error);
        }
        LOGI(TAG, "%s %d in %lld ms%s%s", loader->pdf ? "page" : "photo", loader->pdf ? key / 2 + 1 : key + 1,
             (long long)(mono_ms() - started), made.rgba ? "" : ": ", made.rgba ? "" : made.error);
        pthread_mutex_lock(&loader->lock);
        if (loader->stop) {
            free(made.rgba);
            break;
        }
        loader->done[loader->done_count++] = made;
        pthread_mutex_unlock(&loader->lock);
        if (loader->notify) loader->notify();
        pthread_mutex_lock(&loader->lock);
    }
    pthread_mutex_unlock(&loader->lock);
    loader_free(loader); /* the viewer let go of it when it set stop */
    return NULL;
}

/* ---- the viewer */

typedef struct {
    int key; /* -1 empty */
    Tex tex;
    bool ready, failed;
    int w, h, full_w, full_h;
    char error[128];
    bool requested;
} Slot;

#define SLOTS 5

static struct {
    bool open, document, dirty;
    void (*wake)(void);
    Loader *loader;
    /* photos */
    char **titles;
    int count, index;
    bool slideshow;
    char song_drawn[256]; /* the song's title as last drawn */
    int64_t shown_since_ms; /* when the current photo appeared (the slideshow counts from it) */
    /* the Slideshow hint as last drawn, a button for the pointer (width 0: not on screen) */
    float slideshow_hint_x, slideshow_hint_w;
    bool slideshow_hint_hovered;
    /* PDF */
    char *title;
    int page_count; /* mirrors the loader's */
    char open_error[128];
    bool fit_width;
    Motion scroll; /* fit-width pages */
    /* both */
    Slot slots[SLOTS];
    int previous_key; /* faded out while the current one fades in */
    Motion fade;
    int64_t info_until_ms;
    int64_t last_tick_ms;
    float spinner_phase;
} v;

static int current_key(void) { return v.document ? v.index * 2 + (v.fit_width ? 1 : 0) : v.index; }

static Slot *slot_for(int key) {
    for (int i = 0; i < SLOTS; i++)
        if (v.slots[i].key == key) return &v.slots[i];
    return NULL;
}

static void slot_clear(Slot *slot) {
    if (slot->ready) gfx_tex_destroy(&slot->tex);
    *slot = (Slot){.key = -1};
}

/* Asks for a picture unless it's there or coming; drops the slot furthest from what's shown. */
static void request(int key) {
    if (key < 0 || slot_for(key)) return;
    Slot *free_slot = NULL;
    int current = current_key();
    for (int i = 0; i < SLOTS && !free_slot; i++)
        if (v.slots[i].key < 0) free_slot = &v.slots[i];
    if (!free_slot) {
        int far = -1;
        for (int i = 0; i < SLOTS; i++) {
            if (v.slots[i].key == current || v.slots[i].key == v.previous_key) continue;
            if (far < 0 || abs(v.slots[i].key - current) > abs(v.slots[far].key - current)) far = i;
        }
        if (far < 0) return;
        slot_clear(&v.slots[far]);
        free_slot = &v.slots[far];
    }
    *free_slot = (Slot){.key = key, .requested = true};
    pthread_mutex_lock(&v.loader->lock);
    if (v.loader->wanted_count < (int)ARRAY_LEN(v.loader->wanted)) v.loader->wanted[v.loader->wanted_count++] = key;
    pthread_cond_signal(&v.loader->wake);
    pthread_mutex_unlock(&v.loader->lock);
}

/* The one on screen first, then its neighbours, so flipping is instant. Wishes for pictures that
   are no longer near (skipped past) are dropped; their slots are freed. */
static void request_around(void) {
    int total = v.document ? v.page_count : v.count;
    if (total <= 0) return;
    int step = v.document ? 2 : 1, around[3], around_count = 0;
    around[around_count++] = current_key();
    if (v.index + 1 < total) around[around_count++] = current_key() + step;
    if (v.index > 0) around[around_count++] = current_key() - step;
    pthread_mutex_lock(&v.loader->lock);
    int kept = 0;
    for (int i = 0; i < v.loader->wanted_count; i++) {
        bool near = false;
        for (int j = 0; j < around_count; j++) near |= v.loader->wanted[i] == around[j];
        if (near) v.loader->wanted[kept++] = v.loader->wanted[i];
    }
    v.loader->wanted_count = kept;
    pthread_mutex_unlock(&v.loader->lock);
    for (int i = 0; i < SLOTS; i++) {
        bool near = false;
        for (int j = 0; j < around_count; j++) near |= v.slots[i].key == around[j];
        if (!near && v.slots[i].key >= 0 && !v.slots[i].ready && !v.slots[i].failed) v.slots[i] = (Slot){.key = -1};
    }
    for (int j = 0; j < around_count; j++) request(around[j]);
}

static void start_loader(void) {
    Loader *loader = calloc(1, sizeof *loader);
    pthread_mutex_init(&loader->lock, NULL);
    pthread_cond_init(&loader->wake, NULL);
    loader->notify = v.wake;
    v.loader = loader;
}

static void launch_loader(void) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, loader_thread, v.loader) == 0) pthread_detach(thread);
}

static void reset_state(void (*wake)(void)) {
    viewer_close();
    memset(&v, 0, sizeof v);
    v.wake = wake;
    for (int i = 0; i < SLOTS; i++) v.slots[i].key = -1;
    v.previous_key = -1;
    motion_snap(&v.fade, 1);
    v.last_tick_ms = mono_ms();
    v.info_until_ms = mono_ms() + INFO_VISIBLE_MS;
    v.open = v.dirty = true;
}

void viewer_open_photos(const PlayItem *items, int count, int start, void (*wake)(void)) {
    reset_state(wake);
    start_loader();
    v.count = count;
    v.index = CLAMP(start, 0, count - 1);
    v.titles = calloc((size_t)count, sizeof *v.titles);
    v.loader->paths = calloc((size_t)count, sizeof *v.loader->paths);
    v.loader->path_count = count;
    for (int i = 0; i < count; i++) {
        v.titles[i] = strdup(items[i].title);
        v.loader->paths[i] = strdup(items[i].location);
    }
    launch_loader();
    request_around();
    v.shown_since_ms = mono_ms();
}

void viewer_open_document(const char *path, const char *title, void (*wake)(void)) {
    reset_state(wake);
    start_loader();
    v.document = true;
    v.title = strdup(title);
    v.loader->pdf_path = strdup(path);
    launch_loader();
}

bool viewer_is_open(void) { return v.open; }

void viewer_close(void) {
    if (!v.open) return;
    slideshow_music_stop();
    tv_keep_screen_on(false);
    for (int i = 0; i < SLOTS; i++) slot_clear(&v.slots[i]);
    if (v.loader) {
        pthread_mutex_lock(&v.loader->lock);
        v.loader->stop = true; /* the thread frees it when it sees this */
        pthread_cond_signal(&v.loader->wake);
        pthread_mutex_unlock(&v.loader->lock);
    }
    for (int i = 0; i < v.count; i++) free(v.titles[i]);
    free(v.titles);
    free(v.title);
    v.loader = NULL;
    v.open = false;
}

static void show(int index) {
    int total = v.document ? v.page_count : v.count;
    if (total <= 0) return;
    if (!v.document) index = (index % total + total) % total; /* photos wrap round */
    index = CLAMP(index, 0, total - 1);
    if (index == v.index) return;
    v.previous_key = current_key();
    v.index = index;
    motion_snap(&v.fade, 0);
    motion_to(&v.fade, 1);
    motion_snap(&v.scroll, 0);
    v.shown_since_ms = mono_ms();
    request_around();
    v.dirty = true;
}

static void show_info(void) { v.info_until_ms = mono_ms() + INFO_VISIBLE_MS; }

static int64_t slideshow_ms(void) { return settings()->slideshow_s * 1000LL; }

static void set_slideshow(bool on) {
    v.slideshow = on;
    v.shown_since_ms = mono_ms();
    tv_keep_screen_on(on);
    if (on) slideshow_music_play(v.wake);
    else slideshow_music_pause(), show_info();
    v.dirty = true;
}

static float page_scroll_limit(void) {
    Slot *slot = slot_for(current_key());
    return slot && slot->ready ? MAX(0.0f, slot->h - UI_H + 80.0f) : 0;
}

bool viewer_key(const KeyPress *kp) {
    if (!v.open) return false;
    v.dirty = true;
    if (kp->key == K_BACK || kp->key == K_EXIT) {
        if (kp->repeat) return true;
        viewer_close();
        return false;
    }
    /* Up and Down too: many remotes have neither Play nor coloured buttons */
    bool slideshow_toggle = kp->key == K_PLAY || kp->key == K_PLAYPAUSE || kp->key == K_YELLOW || kp->key == K_UP || kp->key == K_DOWN;
    if (!v.document && slideshow_toggle) {
        if (!kp->repeat) set_slideshow(!v.slideshow || kp->key == K_PLAY);
        return true;
    }
    if (!v.document && (kp->key == K_PAUSE || kp->key == K_STOP)) {
        set_slideshow(false);
        return true;
    }
    switch (kp->key) {
    case K_LEFT: show(v.index - 1); break;
    case K_RIGHT: show(v.index + 1); break;
    case K_CH_UP: show(v.index - (v.document ? 10 : 1)); break;
    case K_CH_DOWN: show(v.index + (v.document ? 10 : 1)); break;
    case K_UP:
        if (v.document && v.fit_width) {
            if (v.scroll.target <= 0 && v.index > 0) show(v.index - 1);
            else motion_to(&v.scroll, MAX(0.0f, v.scroll.target - SCROLL_STEP));
        }
        break;
    case K_DOWN:
        if (v.document && v.fit_width) {
            if (v.scroll.target >= page_scroll_limit()) show(v.index + 1);
            else motion_to(&v.scroll, MIN(page_scroll_limit(), v.scroll.target + SCROLL_STEP));
        }
        break;
    case K_OK:
        if (kp->repeat) break;
        if (v.document && v.page_count > 0) { /* whole page / page width */
            v.fit_width = !v.fit_width;
            v.previous_key = -1;
            motion_snap(&v.scroll, 0);
            request_around();
        } else if (mono_ms() < v.info_until_ms) {
            v.info_until_ms = 0;
        } else {
            show_info();
        }
        return true;
    default: break;
    }
    if (!v.slideshow) show_info();
    v.shown_since_ms = mono_ms();
    return true;
}

void viewer_pointer(float x, float y, bool click) {
    if (!v.open) return;
    if (!v.document) {
        bool info = mono_ms() < v.info_until_ms;
        v.slideshow_hint_hovered = info && v.slideshow_hint_w > 0 && x >= v.slideshow_hint_x &&
                                   x <= v.slideshow_hint_x + v.slideshow_hint_w && y >= HINTS_Y - 18 && y <= HINTS_Y + CAP_H + 18;
        if (v.slideshow_hint_hovered && click) {
            set_slideshow(!v.slideshow);
            return;
        }
        if (!click) { /* moving the pointer brings the hints up, as in the player */
            show_info();
            v.dirty = true;
        }
    }
    if (!click) return;
    /* the left and right thirds turn back and forward; the middle shows the details */
    KeyPress kp = {.key = x < UI_W / 3.0f ? K_LEFT : x > UI_W * 2 / 3.0f ? K_RIGHT : K_OK};
    viewer_key(&kp);
}

static void take_pictures(void) {
    if (!v.loader) return;
    Picture done[4];
    int count;
    pthread_mutex_lock(&v.loader->lock);
    count = v.loader->done_count;
    memcpy(done, v.loader->done, sizeof done[0] * (size_t)count);
    v.loader->done_count = 0;
    pthread_cond_signal(&v.loader->wake);
    bool opened = v.document && v.page_count == 0 && v.loader->page_count != 0;
    if (opened) {
        v.page_count = v.loader->page_count;
        snprintf(v.open_error, sizeof v.open_error, "%s", v.loader->open_error);
    }
    pthread_mutex_unlock(&v.loader->lock);
    if (opened && v.page_count > 0) request_around();
    for (int i = 0; i < count; i++) {
        Slot *slot = slot_for(done[i].key);
        if (slot && !slot->ready) {
            if (done[i].rgba) {
                slot->tex = gfx_tex_create(done[i].w, done[i].h, false, done[i].rgba);
                slot->ready = true;
            } else {
                slot->failed = true;
            }
            slot->w = done[i].w, slot->h = done[i].h, slot->full_w = done[i].full_w, slot->full_h = done[i].full_h;
            snprintf(slot->error, sizeof slot->error, "%s", done[i].error);
            if (slot->key == current_key()) v.shown_since_ms = mono_ms();
        }
        free(done[i].rgba);
    }
    if (count || opened) v.dirty = true;
}

/* What plays behind the slideshow, or why nothing does; "" without music. */
static void song_line(char *out, size_t size) {
    const char *song = slideshow_music_title();
    if (slideshow_music_failed()) snprintf(out, size, "No songs found in %s", settings()->slideshow_music_name);
    else snprintf(out, size, "%s", song ? song : "");
}

int viewer_tick(void) {
    if (!v.open) return 500;
    take_pictures();
    int64_t now = mono_ms();
    float dt = MIN(0.05f, (now - v.last_tick_ms) / 1000.0f);
    v.last_tick_ms = now;
    bool moving = motion_step(&v.fade, dt, FADE_SPEED);
    moving |= motion_step(&v.scroll, dt, MOTION_SMOOTH);
    Slot *shown = slot_for(current_key());
    bool loading = !shown || (!shown->ready && !shown->failed) || (v.document && v.page_count == 0);
    if (loading) {
        v.spinner_phase = fmodf(v.spinner_phase + dt * 1.1f, 1.0f);
        moving = true;
    }
    if (v.slideshow && shown && (shown->ready || shown->failed)) {
        if (now - v.shown_since_ms >= slideshow_ms()) show(v.index + 1);
    }
    bool music_had_failed = slideshow_music_failed();
    slideshow_music_tick();
    if (v.slideshow && slideshow_music_failed() && !music_had_failed) v.info_until_ms = now + INFO_VISIBLE_MS;
    if (v.slideshow && v.info_until_ms) {
        char song[sizeof v.song_drawn];
        song_line(song, sizeof song);
        if (strcmp(song, v.song_drawn) != 0) v.dirty = true;
    }
    if (v.info_until_ms && now > v.info_until_ms) v.info_until_ms = 0, v.dirty = true;
    if (moving) v.dirty = true;
    return moving ? 0 : v.slideshow ? SLIDESHOW_TICK_MS : v.info_until_ms ? 100 : 500;
}

bool viewer_needs_redraw(void) { return v.dirty; }
void viewer_mark_dirty(void) {
    v.dirty = true;
    v.last_tick_ms = mono_ms();
}

/* ---- drawing */

static Color fade(Color c, float alpha) {
    c.a = (uint8_t)CLAMP(c.a * alpha, 0, 255);
    return c;
}

static void draw_picture(const Slot *slot, float alpha, float scroll) {
    if (!slot || !slot->ready || alpha <= 0.01f) return;
    float w = slot->w, h = slot->h, x = (UI_W - w) / 2, y = (UI_H - h) / 2;
    if (v.document && v.fit_width) y = 40 - scroll;
    if (v.document) gfx_shadow(x, y + 10, w, h, 6, 40, fade(HEX(0x00000090), alpha));
    gfx_image(&slot->tex, 0, 0, slot->tex.w, slot->tex.h, x, y, w, h, fade(HEX(0xFFFFFFFF), alpha), v.document ? 4 : 0);
}

static void draw_pill(float x, float y, const char *text) {
    float w = text_width(FONT_BOLD, 26, text) + 48;
    gfx_rrect(x, y, w, 56, 28, HEX(0x0A0E1ECC));
    text_draw(FONT_BOLD, 26, x + 24, y + 13, COLOR_TEXT, text);
}

/* A remote key drawn as a cap (an icon, or a word like OK) and what it does, as in the player. */
typedef struct {
    Icon icons[2];
    int icon_count; /* 0: the word */
    const char *word;
    const char *label;
    bool slideshow_button; /* the pointer can click it */
} Hint;


static float hint_caps_w(const Hint *hint) {
    return hint->icon_count ? hint->icon_count * (ICON_CAP_W + 6) - 6 : text_width(FONT_BOLD, 22, hint->word) + 28;
}

static void draw_hints(const Hint *hints, int count) {
    float total = 0;
    for (int i = 0; i < count; i++) total += hint_caps_w(&hints[i]) + 12 + text_width(FONT_SEMIBOLD, 24, hints[i].label) + (i ? 36 : 0);
    float x = (UI_W - total) / 2, y = HINTS_Y;
    /* on a dark panel: the hints must read over a white page or a bright photo */
    gfx_shadow(x - 28, y - 18, total + 56, CAP_H + 36, 26, 30, HEX(0x00000060));
    gfx_rrect(x - 28, y - 18, total + 56, CAP_H + 36, 26, HEX(0x0B1024E8));
    for (int i = 0; i < count; i++) {
        const Hint *hint = &hints[i];
        if (hint->slideshow_button) {
            v.slideshow_hint_x = x - 10;
            v.slideshow_hint_w = hint_caps_w(hint) + 12 + text_width(FONT_SEMIBOLD, 24, hint->label) + 24;
            if (v.slideshow_hint_hovered) gfx_rrect(v.slideshow_hint_x, y - 8, v.slideshow_hint_w, CAP_H + 16, 18, COLOR_ACCENT);
        }
        if (hint->icon_count) {
            for (int j = 0; j < hint->icon_count; j++) {
                gfx_rrect(x, y, ICON_CAP_W, CAP_H, 12, HEX(0xFFFFFF26));
                icon_draw(hint->icons[j], x + ICON_CAP_W / 2, y + CAP_H / 2, 20, COLOR_TEXT);
                x += ICON_CAP_W + 6;
            }
            x -= 6;
        } else {
            float cap = hint_caps_w(hint);
            gfx_rrect(x, y, cap, CAP_H, 12, HEX(0xFFFFFF26));
            text_draw(FONT_BOLD, 22, x + 14, y + 10, COLOR_TEXT, hint->word);
            x += cap;
        }
        Color ink = hint->slideshow_button && v.slideshow_hint_hovered ? COLOR_ON_ACCENT : COLOR_DIM;
        text_draw(FONT_SEMIBOLD, 24, x + 12, y + 8, ink, hint->label);
        x += 12 + text_width(FONT_SEMIBOLD, 24, hint->label) + 36;
    }
}

static void draw_status(const char *message, bool spinning) {
    if (spinning) spinner_draw(UI_W / 2.0f, UI_H / 2.0f - 30, 22, v.spinner_phase, COLOR_DIM);
    else icon_draw(ICON_WARNING, UI_W / 2.0f, UI_H / 2.0f - 30, 56, COLOR_FAINT);
    text_draw_fit(FONT_SEMIBOLD, 30, 200, UI_H / 2.0f + 20, UI_W - 400, 1, COLOR_DIM, message);
}

void viewer_draw(void) {
    v.dirty = false;
    gfx_clear(HEX(0x05070FFF));
    if (v.document && v.page_count < 0) {
        draw_status(v.open_error, false);
        return;
    }
    Slot *shown = slot_for(current_key());
    float alpha = CLAMP(v.fade.value, 0, 1);
    if (alpha < 0.99f) draw_picture(slot_for(v.previous_key), 1 - alpha, 0);
    draw_picture(shown, alpha, v.scroll.value);
    bool loading = !shown || (!shown->ready && !shown->failed) || (v.document && v.page_count == 0);
    if (loading && !(alpha < 0.99f && slot_for(v.previous_key))) draw_status(v.document ? "Opening…" : "Loading…", true);
    if (shown && shown->failed) draw_status(shown->error[0] ? shown->error : "Couldn't show this", false);

    bool info = mono_ms() < v.info_until_ms;
    if (v.document) {
        if (v.page_count > 0) {
            char page[48];
            snprintf(page, sizeof page, "Page %d of %d", v.index + 1, v.page_count);
            draw_pill((UI_W - text_width(FONT_BOLD, 26, page) - 48) / 2, UI_H - 190 + (info ? 0 : 96), page);
        }
        if (info) {
            float title_w = MIN(UI_W - 160.0f, text_width(FONT_DISPLAY_SEMI, 34, v.title) + 56);
            gfx_rrect(80, 44, title_w, 68, 34, HEX(0x0B1024E8));
            text_draw_fit(FONT_DISPLAY_SEMI, 34, 108, 58, title_w - 56, 0, COLOR_TEXT, v.title);
            const Hint hints[] = {{{ICON_BACK, ICON_FORWARD}, 2, NULL, "Page"},
                                  {{ICON_PLAY}, 0, "OK", v.fit_width ? "Whole page" : "Page width"},
                                  {{ICON_PLAY}, 0, "CH", "10 pages"},
                                  {{ICON_UP, ICON_DOWN}, 2, NULL, "Scroll"}};
            draw_hints(hints, v.fit_width ? 4 : 3);
        }
        return;
    }
    if (info) {
        gfx_gradient(0, 0, UI_W, 220, HEX(0x05070FE0), HEX(0x05070F00), true);
        gfx_gradient(0, UI_H - 200, UI_W, 200, HEX(0x05070F00), HEX(0x05070FE0), true);
        text_draw_fit(FONT_DISPLAY_SEMI, 38, 80, 52, UI_W - 520, 0, COLOR_TEXT, v.titles[v.index]);
        char detail[96];
        if (shown && shown->ready && shown->full_w > 0)
            snprintf(detail, sizeof detail, "%d of %d  \u00b7  %d \u00d7 %d", v.index + 1, v.count, shown->full_w, shown->full_h);
        else snprintf(detail, sizeof detail, "%d of %d", v.index + 1, v.count);
        text_draw(FONT_SEMIBOLD, 26, 80, 108, COLOR_DIM, detail);
        const Hint hints[] = {{{ICON_BACK, ICON_FORWARD}, 2, NULL, "Previous / next"},
                              {{ICON_PLAY}, 0, "OK", "Hide details"},
                              {{ICON_UP, ICON_DOWN}, 2, NULL, v.slideshow ? "Stop slideshow" : "Slideshow", .slideshow_button = true},
                              {{ICON_PLAY}, 0, "Back", "Close"}};
        draw_hints(hints, 4);
    }
    if (v.slideshow && info) {
        draw_pill(UI_W - 80 - text_width(FONT_BOLD, 26, "Slideshow") - 48, 52, "Slideshow");
        song_line(v.song_drawn, sizeof v.song_drawn);
        const char *song = v.song_drawn;
        if (*song) {
            float song_w = MIN(700.0f, text_width(FONT_SEMIBOLD, 24, song) + 4);
            text_draw_fit(FONT_SEMIBOLD, 24, UI_W - 80 - song_w, 122, song_w, 2, COLOR_DIM, song);
            icon_draw(ICON_MUSIC, UI_W - 80 - song_w - 26, 138, 24, COLOR_DIM);
        }
    }
}
