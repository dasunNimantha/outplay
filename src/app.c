#include "app.h"

#include <stdlib.h>
#include <string.h>

#include "core/resume.h"
#include "core/util.h"
#include "library/entries.h"
#include "capabilities.h"
#include "net_share.h"
#include "usb_access.h"
#include "ui/browser.h"
#include "ui/font.h"
#include "ui/gfx.h"
#include "ui/images.h"
#include "ui/player_screen.h"
#include "ui/viewer.h"

#define TAG "app"

static struct {
    char *app_id;
    void (*wake)(void);
    bool pointing;
    bool quit;
    /* launched with a target: Back from the player or the viewer quits instead of showing the browser */
    bool launched_to_play, launched_to_view;
} g;

static char *title_from_location(const char *location) {
    const char *slash = strrchr(location, '/');
    char *title = strdup(slash && slash[1] ? slash + 1 : location);
    char *query = strchr(title, '?');
    if (query) *query = 0;
    return title;
}

static void play(const PlayItem *queue, int count, int start) {
    LOGI(TAG, "play %s (%d in the queue)", queue[start].location, count);
    player_screen_open(queue, count, start, g.app_id, g.wake);
}

void app_init(const char *data_dir, const char *target, const char *app_id, void (*wake)(void)) {
    g.app_id = strdup(app_id);
    g.wake = wake;
    char *resume_path = str_printf("%s/resume.json", data_dir);
    resume_open(resume_path);
    images_init(data_dir, wake);
    browser_init(data_dir, wake);
    capabilities_probe(browser_capabilities_known);
    free(resume_path);
    if (target) {
        char *title = title_from_location(target);
        PlayItem item = {(char *)target, title, NULL};
        MediaType type = media_type_of(target);
        if (type == MEDIA_PHOTO || type == MEDIA_DOCUMENT) {
            if (type == MEDIA_PHOTO) viewer_open_photos(&item, 1, 0, wake);
            else viewer_open_document(target, title, wake);
            g.launched_to_view = true;
        } else {
            play(&item, 1, 0);
            g.launched_to_play = true;
        }
        free(title);
    }
}

static void handle_browser_action(BrowserAction action, BrowserChoice *choice) {
    if (action == BROWSER_PLAY) play(choice->items, choice->count, choice->start);
    else if (action == BROWSER_PHOTOS) viewer_open_photos(choice->items, choice->count, choice->start, g.wake);
    else if (action == BROWSER_DOCUMENT) viewer_open_document(choice->items[0].location, choice->items[0].title, g.wake);
    else if (action == BROWSER_QUIT) g.quit = true;
    browser_choice_free(choice);
}

static void close_viewer(void) {
    if (g.launched_to_view) g.quit = true;
    browser_mark_dirty();
}

static void close_player(void) {
    player_screen_close();
    if (g.launched_to_play) g.quit = true;
    browser_refresh();
    browser_mark_dirty();
}

bool app_pointing(void) { return g.pointing; }

void app_key(const KeyPress *kp) {
    g.pointing = false;
    LOGI(TAG, "key %d%s (wcode %u sym %u)", kp->key, kp->repeat ? " repeat" : "", kp->raw_wcode, kp->raw_sym);
    if (player_screen_is_open()) {
        if (!player_screen_key(kp)) close_player();
        return;
    }
    if (viewer_is_open()) {
        if (!viewer_key(kp)) close_viewer();
        return;
    }
    BrowserChoice choice = {0};
    handle_browser_action(browser_key(kp, &choice), &choice);
}

void app_pointer(float x, float y, bool click) {
    g.pointing = !click; /* what was clicked may be scrolled into view */
    if (player_screen_is_open()) {
        if (!player_screen_pointer(x, y, click)) close_player();
        return;
    }
    if (viewer_is_open()) {
        viewer_pointer(x, y, click);
        if (!viewer_is_open()) close_viewer();
        return;
    }
    BrowserChoice choice = {0};
    handle_browser_action(browser_pointer(x, y, click, &choice), &choice);
}

void app_wheel(int steps) {
    g.pointing = false;
    if (!player_screen_is_open() && !viewer_is_open()) browser_wheel(steps);
}

void app_text(const char *text) {
    g.pointing = false;
    if (!player_screen_is_open() && !viewer_is_open()) browser_text(text);
}

int app_tick(void) {
    if (images_pump()) app_mark_dirty();
    if (player_screen_is_open()) {
        int wait_ms = player_screen_tick();
        if (!player_screen_finished()) return wait_ms;
        close_player();
        return 0;
    }
    if (viewer_is_open()) return viewer_tick();
    int wait_ms = browser_tick();
    BrowserChoice waiting = {0};
    if (browser_take_pending_play(&waiting)) {
        handle_browser_action(BROWSER_PLAY, &waiting);
        return 0;
    }
    return wait_ms;
}

bool app_needs_redraw(void) {
    if (player_screen_is_open()) return player_screen_needs_redraw();
    if (viewer_is_open()) return viewer_needs_redraw();
    return browser_needs_redraw();
}

void app_mark_dirty(void) {
    if (player_screen_is_open()) player_screen_mark_dirty();
    else if (viewer_is_open()) viewer_mark_dirty();
    else browser_mark_dirty();
}

void app_draw(int framebuffer_w, int framebuffer_h) {
    gfx_begin(framebuffer_w, framebuffer_h);
    font_set_pixel_scale((float)framebuffer_h / UI_H);
    if (player_screen_is_open()) player_screen_draw();
    else if (viewer_is_open()) viewer_draw();
    else browser_draw();
    gfx_end();
}

bool app_wants_quit(void) { return g.quit; }

void app_quit(void) { g.quit = true; } /* app_shutdown saves the resume point and closes the player */

void app_shutdown(void) {
    player_screen_close();
    viewer_close();
    usb_access_release(); /* unplugging a drive later must not find Outplay holding it */
    net_share_release();
    browser_shutdown();
    resume_close();
    free(g.app_id);
}
