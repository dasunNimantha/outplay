#pragma once
/* Per-platform glue: platform_desktop.c (laptop simulator) and platform_webos.c (LG TV). */
#include <SDL2/SDL.h>

void platform_pre_init(void); /* before SDL_Init (hints) */
SDL_Window *platform_create_window(void);
void platform_foreground(SDL_Window *win); /* after the GL context exists / back to foreground */
void platform_background(void);
void platform_pump(void); /* once per loop iteration */
/* Fills up to max malloc'd candidate data dirs, most preferred first. */
void platform_data_dirs(const char *exe_dir, char **out, int max);
void platform_go_home(void);
/* A new exported window for the TV's video plane (one per playback: a reused window stays black).
   Writes "" on the simulator. */
void platform_create_video_window(char *out, int size);
/* Removes a video window once its playback is over. */
void platform_destroy_video_window(const char *window_id);
/* Moves a video window out of sight (1x1), e.g. back in the browser. */
void platform_park_video_window(const char *window_id);
/* Puts the video window's picture (src_w x src_h) at dst on the 1920x1080 screen. */
void platform_place_video_window(const char *window_id, int src_w, int src_h, int dst_x, int dst_y, int dst_w, int dst_h);
const char *platform_name(void);
