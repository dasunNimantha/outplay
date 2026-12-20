#pragma once
/* Settings: four sections, each a panel of rows over the browser. ↑/↓ move between rows, ←/→ (or
 * OK) change a value, Back closes. Every change is saved at once. */
#include <stdbool.h>
#include <stddef.h>

#include "icons.h"
#include "keys.h"

typedef enum { SETTINGS_APPEARANCE, SETTINGS_SUBTITLES, SETTINGS_PLAYBACK, SETTINGS_ABOUT, SETTINGS_SECTION_COUNT } SettingsSection;

const char *settings_section_title(SettingsSection section);
Icon settings_section_icon(SettingsSection section);
/* What the section holds now, for its card ("Yellow · 110% · Outline"). */
void settings_section_summary(SettingsSection section, char *out, size_t size);

void settings_screen_open(SettingsSection section);
void settings_screen_close(void);
bool settings_screen_is_open(void);
void settings_screen_key(const KeyPress *kp);
/* The pointer, in UI coordinates: pointing moves focus, a click acts as OK. */
void settings_screen_pointer(float x, float y, bool click);
/* True while animating. */
bool settings_screen_animate(float dt);
void settings_screen_draw(void);
