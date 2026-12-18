/* LG webOS TV glue. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <SDL2/SDL_webOS.h>
#include <glib.h>
#include <luna-service2/lunaservice.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "core/util.h"
#include "platform.h"

#define TAG "webos"

static LSHandle *g_ls;
static SDL_Window *g_win;

void platform_pre_init(void) {
    /* BACK and EXIT are only delivered to apps that ask for them. */
    SDL_SetHint("SDL_WEBOS_ACCESS_POLICY_KEYS_BACK", "true");
    SDL_SetHint("SDL_WEBOS_ACCESS_POLICY_KEYS_EXIT", "true");
    setenv("SDL_WEBOS_ACCESS_POLICY_KEYS_BACK", "true", 1);
    setenv("SDL_WEBOS_ACCESS_POLICY_KEYS_EXIT", "true", 1);
    SDL_SetHint("SDL_WEBOS_CURSOR_SLEEP_TIME", "5000");
}

SDL_Window *platform_create_window(void) {
    g_win = SDL_CreateWindow("Outplay", 0, 0, 1920, 1080, SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
    return g_win;
}

/* Make the UI surface non-opaque so the video plane shows wherever the UI is transparent. LG's SDL
 * writes more than SDL_SysWMinfo declares, hence the oversized buffer stamped with the RUNTIME
 * version. */
static void clear_opaque_region(SDL_Window *win) {
    unsigned char wm[512] = {0};
    SDL_GetVersion((SDL_version *)wm);
    if (!SDL_GetWindowWMInfo(win, (SDL_SysWMinfo *)wm)) {
        LOGI(TAG, "no WM info: %s", SDL_GetError());
        return;
    }
    int subsystem;
    memcpy(&subsystem, wm + 4, sizeof subsystem);
    if (subsystem != SDL_SYSWM_WAYLAND) {
        LOGI(TAG, "WM subsystem %d (not wayland)", subsystem);
        return;
    }
    struct wl_surface *surface;
    memcpy(&surface, wm + 12, sizeof surface);
    wl_surface_set_opaque_region(surface, NULL); /* committed by the next SDL_GL_SwapWindow */
    LOGI(TAG, "UI surface set non-opaque");
}

void platform_foreground(SDL_Window *win) {
    if (win) clear_opaque_region(win);
}

void platform_background(void) {}

static void ls_init(void) {
    if (g_ls) return;
    LSError err;
    LSErrorInit(&err);
    if (!LSRegister(NULL, &g_ls, &err) || !LSGmainAttach(g_ls, g_main_loop_new(NULL, FALSE), &err)) {
        LOGI(TAG, "luna: %s", err.message ? err.message : "register failed");
        LSErrorFree(&err);
        g_ls = NULL;
    }
}

/* The app's luna handle (attached to the main loop; replies arrive in platform_pump). */
void *platform_luna(void) {
    ls_init();
    return g_ls;
}

void platform_pump(void) {
    while (g_main_context_iteration(NULL, FALSE)) {
    }
}

/* The Home screen to return to: Shelf (this TV's launcher, chosen in Home Chooser) when it is installed,
   otherwise LG Home. An app can't ask for "the default Home" (launchDefaultApp is private). */
static const char *const HOME_APPS[] = {"dev.dasun.shelf", "com.webos.app.home"};
#define HOME_APP_COUNT (int)(sizeof HOME_APPS / sizeof HOME_APPS[0])

static void launch_home(int index);

static bool on_home_reply(LSHandle *sh, LSMessage *msg, void *ctx) {
    (void)sh;
    int index = (int)(intptr_t)ctx;
    const char *payload = LSMessageGetPayload(msg);
    LOGI(TAG, "home launch %s: %s", HOME_APPS[index], payload);
    if (payload && strstr(payload, "\"returnValue\":false") && index + 1 < HOME_APP_COUNT) launch_home(index + 1);
    return true;
}

static void launch_home(int index) {
    char payload[96];
    snprintf(payload, sizeof payload, "{\"id\":\"%s\"}", HOME_APPS[index]);
    LSError err;
    LSErrorInit(&err);
    if (!g_ls || !LSCallOneReply(g_ls, "luna://com.webos.applicationManager/launch", payload, on_home_reply,
                                 (void *)(intptr_t)index, NULL, &err)) {
        if (g_ls) LSErrorFree(&err);
        LOGI(TAG, "home launch failed; minimizing");
        if (g_win) SDL_MinimizeWindow(g_win);
    }
}

/* LG rule: BACK on the entry screen shows Home; the app keeps running in the background. */
void platform_go_home(void) {
    ls_init();
    launch_home(0);
}

void platform_data_dirs(const char *exe_dir, char **out, int max) {
    int n = 0;
    const char *home = getenv("HOME");
    if (home && *home && n < max) out[n++] = str_printf("%s/.outplay", home);
    if (n < max) out[n++] = str_printf("%s/data", exe_dir);
    if (n < max) out[n++] = strdup("/tmp/outplay");
}

const char *platform_name(void) { return "webOS TV"; }

/* LG's SDL extensions for the video window, looked up at run time: a TV whose SDL lacks them still
   starts (video then fills the screen behind the UI). */
static struct {
    bool looked_up;
    const char *(*create)(int type);
    SDL_bool (*place)(const char *window_id, SDL_Rect *src, SDL_Rect *dst);
    void (*destroy)(const char *window_id);
} g_exported;

static void find_exported_window_api(void) {
    if (g_exported.looked_up) return;
    g_exported.looked_up = true;
    *(void **)&g_exported.create = dlsym(RTLD_DEFAULT, "SDL_webOSCreateExportedWindow");
    *(void **)&g_exported.place = dlsym(RTLD_DEFAULT, "SDL_webOSSetExportedWindow");
    *(void **)&g_exported.destroy = dlsym(RTLD_DEFAULT, "SDL_webOSDestroyExportedWindow");
    if (!g_exported.create || !g_exported.place) LOGI(TAG, "this SDL has no exported video windows: video plays full screen");
}

void platform_create_video_window(char *out, int size) {
    find_exported_window_api();
    const char *window_id = g_exported.create ? g_exported.create(SDL_WEBOS_EXPORED_WINDOW_TYPE_VIDEO) : NULL;
    if (!window_id) LOGI(TAG, "no exported video window: %s", SDL_GetError());
    snprintf(out, (size_t)size, "%s", window_id ? window_id : "");
}

void platform_place_video_window(const char *window_id, int src_w, int src_h, int dst_x, int dst_y, int dst_w, int dst_h) {
    if (!window_id || !*window_id) return;
    SDL_Rect src = {0, 0, src_w, src_h}, dst = {dst_x, dst_y, dst_w, dst_h};
    if (!g_exported.place || !g_exported.place(window_id, &src, &dst)) LOGI(TAG, "placing video window %s was refused", window_id);
}

void platform_destroy_video_window(const char *window_id) {
    if (window_id && *window_id && g_exported.destroy) g_exported.destroy(window_id);
}

void platform_park_video_window(const char *window_id) { platform_place_video_window(window_id, 1920, 1080, 0, 0, 1, 1); }
