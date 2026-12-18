#include "artwork.h"

#include <string.h>

#include "../core/util.h"
#include "images.h"

typedef struct {
    Color top, bottom;
} Palette;

/* Deep, saturated pairs that keep white text readable. */
static const Palette PALETTES[] = {
    {HEX(0x4B3BD6FF), HEX(0x1E1460FF)}, /* indigo */
    {HEX(0x0F8F9BFF), HEX(0x0A3159FF)}, /* teal */
    {HEX(0xE2516EFF), HEX(0x5B1243FF)}, /* coral */
    {HEX(0xE58A2EFF), HEX(0x7A1F3DFF)}, /* amber */
    {HEX(0x23A16BFF), HEX(0x0B3B47FF)}, /* emerald */
    {HEX(0x3B7BE8FF), HEX(0x12235EFF)}, /* blue */
    {HEX(0x9B45C9FF), HEX(0x2E1352FF)}, /* plum */
    {HEX(0xD4423BFF), HEX(0x4E1020FF)}, /* crimson */
};

static const Palette *palette_for(const char *seed) {
    return &PALETTES[fnv1a64(seed ? seed : "") % ARRAY_LEN(PALETTES)];
}

Color artwork_tint(const char *seed) { return palette_for(seed)->top; }

void artwork_draw(const char *seed, Icon glyph, float x, float y, float w, float h, float radius) {
    const Palette *palette = palette_for(seed);
    gfx_frost_rrect(x, y, w, h, radius, palette->top, palette->bottom);
    gfx_rrect_stroke(x, y, w, h, radius, MAX(1.0f, w / 300), HEX(0xFFFFFF1F)); /* a lit rim, like glass */
    float glyph_size = MIN(w, h) * 0.42f;
    icon_draw(glyph, x + w / 2, y + h / 2, glyph_size, HEX(0xFFFFFF59));
}

void poster_draw(const char *art, const char *seed, Icon glyph, float x, float y, float w, float h, float radius) {
    const Tex *picture = NULL;
    if (!art || image_get(art, &picture) != IMAGE_READY || !picture) {
        artwork_draw(seed, glyph, x, y, w, h, radius);
        return;
    }
    /* crop the picture's centre to the box's shape */
    float box_aspect = w / h, picture_aspect = (float)picture->w / picture->h;
    float sx = 0, sy = 0, sw = (float)picture->w, sh = (float)picture->h;
    if (picture_aspect > box_aspect) {
        sw = sh * box_aspect;
        sx = (picture->w - sw) / 2;
    } else {
        sh = sw / box_aspect;
        sy = (picture->h - sh) / 2;
    }
    gfx_image(picture, sx, sy, sw, sh, x, y, w, h, HEX(0xFFFFFFFF), radius);
    gfx_rrect_stroke(x, y, w, h, radius, MAX(1.0f, w / 300), HEX(0xFFFFFF1A));
}

bool art_is_wide(const char *art) {
    const Tex *picture = NULL;
    if (art && image_get(art, &picture) == IMAGE_READY && picture) return picture->w > picture->h;
    return art && strncmp(art, "frame:", 6) == 0; /* a still from the file: wide, before it has loaded */
}

Color poster_tint(const char *art, const char *seed) {
    const Tex *picture = NULL;
    if (art && image_get(art, &picture) == IMAGE_READY && picture)
        return RGBA(picture->tint[0], picture->tint[1], picture->tint[2], 255);
    return artwork_tint(seed);
}
