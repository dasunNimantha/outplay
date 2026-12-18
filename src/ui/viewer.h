#pragma once
/* Full-screen viewers over the browser: photos (with a slideshow) and PDFs. */
#include <stdbool.h>

#include "browser.h"
#include "keys.h"

/* items: the folder's photos; start: the one chosen. Copies what it needs. */
void viewer_open_photos(const PlayItem *items, int count, int start, void (*wake)(void));
void viewer_open_document(const char *path, const char *title, void (*wake)(void));
bool viewer_is_open(void);
/* False when the viewer closed (Back). */
bool viewer_key(const KeyPress *kp);
void viewer_pointer(float x, float y, bool click);
int viewer_tick(void);
bool viewer_needs_redraw(void);
void viewer_mark_dirty(void);
void viewer_draw(void);
void viewer_close(void);
