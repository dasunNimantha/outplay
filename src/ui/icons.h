#pragma once
/* Vector icons drawn with gfx primitives, centred on (cx, cy) in a size x size box. */
#include "gfx.h"

typedef enum {
    ICON_PLAY, ICON_PAUSE, ICON_FOLDER, ICON_FILM, ICON_MUSIC, ICON_DRIVE, ICON_SERVER, ICON_STORAGE,
    ICON_CHECK, ICON_WARNING, ICON_SUBTITLES, ICON_AUDIO, ICON_BACK, ICON_GRID, ICON_CLOCK,
    ICON_PICTURE, ICON_SPEAKER, ICON_MOON, ICON_TEXT_SIZE, ICON_TIMING, ICON_FORWARD, ICON_UP, ICON_DOWN,
    ICON_PLUS, ICON_SHARE, ICON_BACKSPACE, ICON_SHIFT, ICON_LIST, ICON_COMPACT, ICON_DOCUMENT,
    ICON_PREVIOUS, ICON_NEXT, ICON_SHUFFLE, ICON_REPEAT, ICON_REPEAT_ONE, ICON_SETTINGS
} Icon;

void icon_draw(Icon icon, float cx, float cy, float size, Color color);
/* A loading ring: an arc that spins and grows and shrinks over a faint track; phase in [0, 1). */
void spinner_draw(float cx, float cy, float radius, float phase, Color color);
