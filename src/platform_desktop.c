/* Desktop simulator: a 1280x720 resizable window; the keyboard stands in for the remote. */
#include <stdio.h>
#include <stdlib.h>

#include "core/util.h"
#include "platform.h"

void platform_pre_init(void) {}

SDL_Window *platform_create_window(void) {
    int w = 1280, h = 720;
    const char *s = getenv("OUTPLAY_WINDOW"); /* e.g. "1920x1080" */
    if (s) sscanf(s, "%dx%d", &w, &h);
    return SDL_CreateWindow("Outplay (webOS simulator)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
                            SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
}

void platform_foreground(SDL_Window *win) { (void)win; }
void platform_background(void) {}
void platform_pump(void) {}

void platform_data_dirs(const char *exe_dir, char **out, int max) {
    if (max > 0) out[0] = str_printf("%s/simdata", exe_dir);
}

/* BACK on the root screen: the TV shows its Home launcher; the simulator just logs it. */
void platform_go_home(void) { LOGI("platform", "BACK at root -> TV would show Home"); }

const char *platform_name(void) { return "desktop simulator"; }

void platform_create_video_window(char *out, int size) {
    if (size > 0) out[0] = 0;
}
void platform_place_video_window(const char *window_id, int src_w, int src_h, int dst_x, int dst_y, int dst_w, int dst_h) {}
void platform_park_video_window(const char *window_id) {}
void platform_destroy_video_window(const char *window_id) { (void)window_id; }
