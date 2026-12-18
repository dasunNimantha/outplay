#pragma once
/* Generated artwork for files without pictures: a gradient chosen by the name (the same file always
 * gets the same colours) with a large glyph. */
#include "gfx.h"
#include "icons.h"

void artwork_draw(const char *seed, Icon glyph, float x, float y, float w, float h, float radius);
/* The artwork's main colour, for glows behind it. */
Color artwork_tint(const char *seed);

/* The real picture (art: URL or path) cropped to fill the box, or the generated artwork while it
   loads and when there is none. */
void poster_draw(const char *art, const char *seed, Icon glyph, float x, float y, float w, float h, float radius);
/* The picture's dominant colour once loaded, otherwise the generated artwork's. */
/* Whether the picture is landscape (a still from the file) rather than a tall poster. */
bool art_is_wide(const char *art);
Color poster_tint(const char *art, const char *seed);
