#pragma once
/* Outplay's colours. A theme is a whole set: the sky behind everything, the translucent cards, the
   solid card for whatever has focus, the greys for text, and one accent. */
#include "gfx.h"

typedef struct {
    const char *id, *name, *description;
    Color background, sky_main, sky_side, sky_fill, rail_shade;
    Color card_top, card_bottom, card_edge;
    Color focus, on_focus, on_focus_dim;
    Color text, dim, faint;
    Color accent, accent_soft, accent_light; /* accent_light: accent icons on unfocused cards */
    Color on_accent;                        /* text and icons on an accent fill */
    Color accent_tile, on_accent_tile;      /* a source icon's tile and glyph on a focused card */
    Color panel_top, panel_bottom, keyboard_top, keyboard_bottom, scrim;
    Color folder_tile_top, folder_tile_bottom, folder_back, folder_front; /* folders on a focused card */
    Color spectrum_low, spectrum_high, music_shade, music_glow;
} Theme;

extern const Theme *g_theme;
int theme_count(void);
const Theme *theme_at(int index);
int theme_index(void);
void theme_use(int index);
/* Picks a theme by id; unknown ids keep the current one. */
void theme_use_id(const char *id);

#define COLOR_BACKGROUND (g_theme->background)
#define COLOR_CARD_TOP (g_theme->card_top)
#define COLOR_CARD_BOTTOM (g_theme->card_bottom)
#define COLOR_CARD_EDGE (g_theme->card_edge)
#define COLOR_FOCUS (g_theme->focus)
#define COLOR_ON_FOCUS (g_theme->on_focus)
#define COLOR_ON_FOCUS_DIM (g_theme->on_focus_dim)
#define COLOR_TEXT (g_theme->text)
#define COLOR_DIM (g_theme->dim)
#define COLOR_FAINT (g_theme->faint)
#define COLOR_ACCENT (g_theme->accent)
#define COLOR_ACCENT_SOFT (g_theme->accent_soft)
#define COLOR_ON_ACCENT (g_theme->on_accent)
#define COLOR_ONLINE HEX(0x3EE58AFF)
#define COLOR_IDLE HEX(0x7B839AFF)
#define COLOR_TRACK HEX(0xFFFFFF47)
