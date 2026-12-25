#pragma once
/* Settings in the browser's Settings section: a menu of its sections (Appearance, Subtitles,
 * Playback, Photos and folders, About), each opening as a page of rows; Appearance opens the theme cards. On a page ↑/↓
 * move and ←/→ change a value; Back returns to the menu. The Magic Remote pointer focuses what it
 * is over; a click opens a section, changes a value (‹ lowers, › raises) or, on "Settings" in the
 * title, returns to the menu. Every change is saved at once. */
#include <stdbool.h>

#include "keys.h"

typedef enum {
    SETTINGS_OUTSIDE,     /* (pointer) not over the menu, the page or the title */
    SETTINGS_HANDLED,
    SETTINGS_LEAVE,       /* to the rail: ← or Back on the menu */
    SETTINGS_OPEN_THEMES, /* Appearance: the browser's theme cards */
    SETTINGS_CHOOSE_MUSIC, /* the browser lets a folder be chosen for slideshow music */
} SettingsAction;

/* The menu, its first section focused. */
void settings_pages_reset(void);
/* The menu with Appearance focused, after the theme cards close. */
void settings_pages_focus_appearance(void);
SettingsAction settings_pages_key(const KeyPress *kp);
/* The pointer, in UI coordinates (the pages as last drawn). */
SettingsAction settings_pages_pointer(float x, float y, bool click);
/* The section title at the top ("Settings", or "Settings › Subtitles"); themes: the theme chooser
   is open over the Appearance page. */
void settings_pages_draw_title(float x, float y, bool themes);
/* Whether (x, y) is on "Settings" in a page's title (a click there returns to the menu). */
bool settings_pages_title_root_at(float x, float y);
/* In [x, x + width] from top; focused: the pages (not the rail) have the focus. */
void settings_pages_draw(float x, float top, float width, bool focused);
/* The keys' hint for the bottom of the screen. */
const char *settings_pages_hint(void);
