#pragma once
/* Outplay's screens: the browser, and the player over it. */
#include <stdbool.h>

#include "ui/keys.h"

/* target: a path or URL to play straight away (launch parameter), or NULL for the browser. */
void app_init(const char *data_dir, const char *target, const char *app_id, void (*wake)(void));
void app_key(const KeyPress *kp);
void app_pointer(float x, float y, bool click);
void app_wheel(int steps);
void app_text(const char *text);
/* Whether the pointer spoke last. Lists then stay where they are: pointing moves the focus, and scrolling
   to follow it would slide the list from under the pointer. */
bool app_pointing(void);
/* Returns how long the main loop may sleep (ms) before the next app_tick. */
int app_tick(void);
bool app_needs_redraw(void);
void app_draw(int framebuffer_w, int framebuffer_h);
void app_mark_dirty(void);
bool app_wants_quit(void);
/* Quits whatever is on screen (the app went to the background). */
void app_quit(void);
void app_shutdown(void);
