#pragma once
/* Settings, as one list from top to bottom in the browser's Settings section: headings and rows.
 * ↑/↓ move between rows, ←/→ change a value in place, OK on Theme opens the theme chooser. Every
 * change is saved at once. */
#include <stdbool.h>

#include "keys.h"

typedef enum {
    SETTINGS_LIST_NOTHING,
    SETTINGS_LIST_LEAVE,       /* ← on a row with nothing to change: back to the rail */
    SETTINGS_LIST_OPEN_THEMES, /* the theme chooser (the browser's theme cards) */
} SettingsListAction;

/* Focus on the first row, scrolled to the top. */
void settings_list_reset(void);
/* Focus back on Theme, after the theme chooser closes. */
void settings_list_focus_theme(void);
SettingsListAction settings_list_key(const KeyPress *kp);
/* The pointer, in UI coordinates (the list as last drawn): pointing moves focus, a click acts. */
SettingsListAction settings_list_pointer(float x, float y, bool click);
/* True while scrolling. */
bool settings_list_animate(float dt);
/* In [x, x + width], from top down to bottom; focused: the list (not the rail) has the focus. */
void settings_list_draw(float x, float top, float width, float bottom, bool focused);
