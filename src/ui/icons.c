#include "icons.h"

#include <math.h>

static Color with_alpha(Color c, float alpha) {
    c.a = (uint8_t)(c.a * alpha);
    return c;
}

/* A straight stroke of the given width, with round ends. */
static void thick_line(float x0, float y0, float x1, float y1, float width, Color c) { gfx_line(x0, y0, x1, y1, width, c); }

void icon_draw(Icon icon, float cx, float cy, float size, Color c) {
    const float u = size / 24.0f; /* drawn on a 24-unit grid */
    switch (icon) {
    case ICON_PLAY: gfx_tri(cx - 6 * u, cy - 8 * u, cx - 6 * u, cy + 8 * u, cx + 8 * u, cy, c); break;
    case ICON_PAUSE:
        gfx_rrect(cx - 7 * u, cy - 8 * u, 5 * u, 16 * u, 1.5f * u, c);
        gfx_rrect(cx + 2 * u, cy - 8 * u, 5 * u, 16 * u, 1.5f * u, c);
        break;
    case ICON_FOLDER:
        gfx_rrect(cx - 10 * u, cy - 7 * u, 8 * u, 4 * u, 1.5f * u, c);
        gfx_rrect(cx - 10 * u, cy - 5 * u, 20 * u, 13 * u, 2.5f * u, c);
        break;
    case ICON_FILM:
        gfx_rrect_stroke(cx - 10 * u, cy - 7 * u, 20 * u, 14 * u, 3 * u, 2 * u, c);
        gfx_tri(cx - 3 * u, cy - 4 * u, cx - 3 * u, cy + 4 * u, cx + 4 * u, cy, c);
        break;
    case ICON_MUSIC:
        gfx_rrect(cx - 8 * u, cy + 2 * u, 7 * u, 7 * u, 3.5f * u, c);
        gfx_rect(cx - 2.5f * u, cy - 9 * u, 2 * u, 15 * u, c);
        gfx_rrect(cx - 2.5f * u, cy - 9 * u, 9 * u, 4 * u, 1.5f * u, c);
        break;
    case ICON_DRIVE:
        gfx_rrect_stroke(cx - 10 * u, cy - 6 * u, 20 * u, 12 * u, 3 * u, 2 * u, c);
        gfx_rrect(cx + 4 * u, cy - 1 * u, 2.5f * u, 2.5f * u, 1.25f * u, c);
        gfx_rect(cx - 6 * u, cy, 6 * u, 1.5f * u, c);
        break;
    case ICON_STORAGE:
        gfx_rrect_stroke(cx - 9 * u, cy - 9 * u, 18 * u, 18 * u, 3 * u, 2 * u, c);
        gfx_rect(cx - 9 * u, cy + 2 * u, 18 * u, 2 * u, c);
        gfx_rrect(cx + 3 * u, cy + 5 * u, 2.5f * u, 2.5f * u, 1.25f * u, c);
        break;
    case ICON_SERVER:
        gfx_rrect_stroke(cx - 10 * u, cy - 9 * u, 20 * u, 8 * u, 2.5f * u, 2 * u, c);
        gfx_rrect_stroke(cx - 10 * u, cy + 1 * u, 20 * u, 8 * u, 2.5f * u, 2 * u, c);
        gfx_rrect(cx - 6.5f * u, cy - 6 * u, 2.5f * u, 2.5f * u, 1.25f * u, c);
        gfx_rrect(cx - 6.5f * u, cy + 4 * u, 2.5f * u, 2.5f * u, 1.25f * u, c);
        break;
    case ICON_CHECK:
        thick_line(cx - 8 * u, cy, cx - 3 * u, cy + 5 * u, 3 * u, c);
        thick_line(cx - 4 * u, cy + 5 * u, cx + 8 * u, cy - 7 * u, 3 * u, c);
        break;
    case ICON_WARNING:
        gfx_tri(cx, cy - 10 * u, cx - 11 * u, cy + 9 * u, cx + 11 * u, cy + 9 * u, c);
        gfx_rrect(cx - 1.25f * u, cy - 4 * u, 2.5f * u, 8 * u, 1.25f * u, HEX(0x000000C0));
        gfx_rrect(cx - 1.25f * u, cy + 5 * u, 2.5f * u, 2.5f * u, 1.25f * u, HEX(0x000000C0));
        break;
    case ICON_SUBTITLES:
        gfx_rrect_stroke(cx - 10 * u, cy - 7 * u, 20 * u, 14 * u, 3 * u, 2 * u, c);
        gfx_rrect(cx - 6 * u, cy + 1 * u, 7 * u, 2 * u, 1 * u, c);
        gfx_rrect(cx + 2 * u, cy + 1 * u, 4 * u, 2 * u, 1 * u, c);
        break;
    case ICON_AUDIO:
        gfx_rect(cx - 9 * u, cy - 3 * u, 5 * u, 6 * u, c);
        gfx_tri(cx - 4 * u, cy - 3 * u, cx + 2 * u, cy - 9 * u, cx + 2 * u, cy + 9 * u, c);
        gfx_tri(cx - 4 * u, cy - 3 * u, cx + 2 * u, cy + 9 * u, cx - 4 * u, cy + 3 * u, c);
        gfx_rrect(cx + 5 * u, cy - 4 * u, 2 * u, 8 * u, 1 * u, c);
        gfx_rrect(cx + 9 * u, cy - 7 * u, 2 * u, 14 * u, 1 * u, c);
        break;
    case ICON_GRID:
        for (int i = 0; i < 4; i++) gfx_rrect(cx + (i % 2 ? 1 : -9) * u, cy + (i / 2 ? 1 : -9) * u, 8 * u, 8 * u, 2 * u, c);
        break;
    case ICON_SETTINGS: /* a gear: eight teeth around a ring */
        for (int tooth = 0; tooth < 8; tooth++) {
            float angle = tooth * 3.14159265f / 4;
            thick_line(cx + cosf(angle) * 7 * u, cy + sinf(angle) * 7 * u, cx + cosf(angle) * 11 * u, cy + sinf(angle) * 11 * u, 3.4f * u, c);
        }
        gfx_rrect_stroke(cx - 7.5f * u, cy - 7.5f * u, 15 * u, 15 * u, 7.5f * u, 2.6f * u, c);
        gfx_rrect_stroke(cx - 3 * u, cy - 3 * u, 6 * u, 6 * u, 3 * u, 2 * u, c);
        break;
    case ICON_CLOCK:
        gfx_rrect_stroke(cx - 10 * u, cy - 10 * u, 20 * u, 20 * u, 10 * u, 2.2f * u, c);
        thick_line(cx, cy - 6 * u, cx, cy + 1 * u, 2.2f * u, c);
        thick_line(cx, cy + 1 * u, cx + 5 * u, cy + 4 * u, 2.2f * u, c);
        break;
    case ICON_PICTURE:
        gfx_rrect_stroke(cx - 10 * u, cy - 8 * u, 20 * u, 16 * u, 3 * u, 2 * u, c);
        gfx_tri(cx - 7 * u, cy + 5 * u, cx - 2 * u, cy - 2 * u, cx + 3 * u, cy + 5 * u, c);
        gfx_tri(cx, cy + 5 * u, cx + 4 * u, cy, cx + 8 * u, cy + 5 * u, c);
        break;
    case ICON_SPEAKER:
        gfx_rrect(cx - 11 * u, cy - 4 * u, 22 * u, 6 * u, 2 * u, c);
        gfx_rrect(cx - 7 * u, cy + 4 * u, 14 * u, 2 * u, 1 * u, c);
        break;
    case ICON_MOON:
        gfx_rrect(cx - 9 * u, cy - 9 * u, 18 * u, 18 * u, 9 * u, c);
        gfx_rrect(cx - 4 * u, cy - 12 * u, 17 * u, 17 * u, 8.5f * u, HEX(0x141A33FF));
        break;
    case ICON_TEXT_SIZE:
        thick_line(cx - 10 * u, cy + 8 * u, cx - 4 * u, cy - 8 * u, 2.4f * u, c);
        thick_line(cx - 4 * u, cy - 8 * u, cx + 2 * u, cy + 8 * u, 2.4f * u, c);
        gfx_rect(cx - 7 * u, cy + 2 * u, 7 * u, 2.4f * u, c);
        thick_line(cx + 4 * u, cy + 8 * u, cx + 7 * u, cy, 2 * u, c);
        thick_line(cx + 7 * u, cy, cx + 10 * u, cy + 8 * u, 2 * u, c);
        break;
    case ICON_TIMING:
        gfx_rrect_stroke(cx - 9 * u, cy - 7 * u, 18 * u, 18 * u, 9 * u, 2.2f * u, c);
        gfx_rect(cx - 3 * u, cy - 11 * u, 6 * u, 2.2f * u, c);
        thick_line(cx, cy + 2 * u, cx + 4 * u, cy - 2 * u, 2.2f * u, c);
        break;
    case ICON_UP:
        thick_line(cx - 8 * u, cy + 3 * u, cx, cy - 5 * u, 3 * u, c);
        thick_line(cx, cy - 5 * u, cx + 8 * u, cy + 3 * u, 3 * u, c);
        break;
    case ICON_DOWN:
        thick_line(cx - 8 * u, cy - 3 * u, cx, cy + 5 * u, 3 * u, c);
        thick_line(cx, cy + 5 * u, cx + 8 * u, cy - 3 * u, 3 * u, c);
        break;
    case ICON_FORWARD:
        thick_line(cx - 3 * u, cy - 8 * u, cx + 5 * u, cy, 3 * u, c);
        thick_line(cx + 5 * u, cy, cx - 3 * u, cy + 8 * u, 3 * u, c);
        break;
    case ICON_DOCUMENT: /* a page with its corner turned, and lines of text */
        gfx_rrect(cx - 8 * u, cy - 10 * u, 13 * u, 20 * u, 2 * u, c);
        gfx_rrect(cx - 8 * u, cy - 4 * u, 16 * u, 14 * u, 2 * u, c);
        gfx_tri(cx + 5 * u, cy - 10 * u, cx + 8 * u, cy - 4 * u, cx + 5 * u, cy - 4 * u, c);
        for (int i = 0; i < 3; i++) gfx_rect(cx - 5 * u, cy - 2 * u + i * 4 * u, 10 * u, 1.6f * u, HEX(0x00000070));
        break;
    case ICON_PREVIOUS: /* a bar, then a triangle pointing at it */
        gfx_rrect(cx - 9 * u, cy - 8 * u, 3 * u, 16 * u, 1.5f * u, c);
        gfx_tri(cx + 8 * u, cy - 8 * u, cx + 8 * u, cy + 8 * u, cx - 5 * u, cy, c);
        break;
    case ICON_NEXT:
        gfx_rrect(cx + 6 * u, cy - 8 * u, 3 * u, 16 * u, 1.5f * u, c);
        gfx_tri(cx - 8 * u, cy - 8 * u, cx - 8 * u, cy + 8 * u, cx + 5 * u, cy, c);
        break;
    case ICON_SHUFFLE: /* two crossing paths, each ending in an arrow */
        thick_line(cx - 10 * u, cy - 6 * u, cx - 4 * u, cy - 6 * u, 2.2f * u, c);
        thick_line(cx - 4 * u, cy - 6 * u, cx + 4 * u, cy + 6 * u, 2.2f * u, c);
        thick_line(cx + 4 * u, cy + 6 * u, cx + 8 * u, cy + 6 * u, 2.2f * u, c);
        thick_line(cx - 10 * u, cy + 6 * u, cx - 4 * u, cy + 6 * u, 2.2f * u, c);
        thick_line(cx - 4 * u, cy + 6 * u, cx + 4 * u, cy - 6 * u, 2.2f * u, c);
        thick_line(cx + 4 * u, cy - 6 * u, cx + 8 * u, cy - 6 * u, 2.2f * u, c);
        gfx_tri(cx + 7 * u, cy - 9.5f * u, cx + 7 * u, cy - 2.5f * u, cx + 11 * u, cy - 6 * u, c);
        gfx_tri(cx + 7 * u, cy + 2.5f * u, cx + 7 * u, cy + 9.5f * u, cx + 11 * u, cy + 6 * u, c);
        break;
    case ICON_REPEAT:
    case ICON_REPEAT_ONE: /* a loop: a rounded frame open at two corners, with arrowheads */
        thick_line(cx - 6 * u, cy - 6 * u, cx + 6 * u, cy - 6 * u, 2.2f * u, c);
        thick_line(cx + 8 * u, cy - 4 * u, cx + 8 * u, cy + 2 * u, 2.2f * u, c);
        thick_line(cx + 6 * u, cy + 6 * u, cx - 6 * u, cy + 6 * u, 2.2f * u, c);
        thick_line(cx - 8 * u, cy + 4 * u, cx - 8 * u, cy - 2 * u, 2.2f * u, c);
        thick_line(cx - 8 * u, cy - 4 * u, cx - 6 * u, cy - 6 * u, 2.2f * u, c);
        thick_line(cx + 8 * u, cy + 4 * u, cx + 6 * u, cy + 6 * u, 2.2f * u, c);
        gfx_tri(cx + 3 * u, cy - 9.5f * u, cx + 3 * u, cy - 2.5f * u, cx + 7 * u, cy - 6 * u, c);
        gfx_tri(cx - 3 * u, cy + 2.5f * u, cx - 3 * u, cy + 9.5f * u, cx - 7 * u, cy + 6 * u, c);
        if (icon == ICON_REPEAT_ONE) gfx_rrect(cx - 1 * u, cy - 3 * u, 2 * u, 6 * u, 1 * u, c); /* the "1" */
        break;
    case ICON_LIST:
        for (int i = 0; i < 3; i++) {
            gfx_rrect(cx - 10 * u, cy + (i - 1) * 7 * u - 2 * u, 4 * u, 4 * u, 1.2f * u, c);
            gfx_rrect(cx - 4 * u, cy + (i - 1) * 7 * u - 1.5f * u, 14 * u, 3 * u, 1.5f * u, c);
        }
        break;
    case ICON_COMPACT:
        for (int i = 0; i < 9; i++)
            gfx_rrect(cx + (i % 3 - 1) * 7 * u - 2.75f * u, cy + (i / 3 - 1) * 7 * u - 2.75f * u, 5.5f * u, 5.5f * u, 1.5f * u, c);
        break;
    case ICON_PLUS:
        gfx_rrect(cx - 1.5f * u, cy - 9 * u, 3 * u, 18 * u, 1.5f * u, c);
        gfx_rrect(cx - 9 * u, cy - 1.5f * u, 18 * u, 3 * u, 1.5f * u, c);
        break;
    case ICON_SHARE: /* a folder on a network line */
        gfx_rrect(cx - 10 * u, cy - 10 * u, 8 * u, 4 * u, 1.5f * u, c);
        gfx_rrect(cx - 10 * u, cy - 8 * u, 20 * u, 11 * u, 2.5f * u, c);
        gfx_rect(cx - 1 * u, cy + 3 * u, 2 * u, 4 * u, c);
        gfx_rrect(cx - 10 * u, cy + 7 * u, 20 * u, 2 * u, 1 * u, c);
        gfx_rrect(cx - 2.5f * u, cy + 5.5f * u, 5 * u, 5 * u, 1.5f * u, c);
        break;
    case ICON_BACKSPACE: /* a left arrow with a stem */
        thick_line(cx - 8 * u, cy, cx + 9 * u, cy, 3 * u, c);
        thick_line(cx - 9 * u, cy + 0.6f * u, cx - 2 * u, cy - 7 * u, 3 * u, c);
        thick_line(cx - 9 * u, cy - 0.6f * u, cx - 2 * u, cy + 7 * u, 3 * u, c);
        break;
    case ICON_SHIFT:
        gfx_tri(cx, cy - 10 * u, cx - 9 * u, cy, cx + 9 * u, cy, c);
        gfx_rect(cx - 4 * u, cy - 0.5f * u, 8 * u, 9 * u, c);
        break;
    case ICON_BACK:
        thick_line(cx + 3 * u, cy - 8 * u, cx - 5 * u, cy, 3 * u, c);
        thick_line(cx - 5 * u, cy, cx + 3 * u, cy + 8 * u, 3 * u, c);
        break;
    }
}

/* An arc stroked round a circle from angle `from` over `sweep` (radians, 0 = 12 o'clock, clockwise),
   from short straight pieces with round joints and caps. */
static void stroke_arc(float cx, float cy, float radius, float from, float sweep, float width, Color c) {
    int pieces = (int)ceilf(fabsf(sweep) / (6.2831853f / 72)) + 1;
    float px = cx + sinf(from) * radius, py = cy - cosf(from) * radius;
    gfx_rrect(px - width / 2, py - width / 2, width, width, width / 2, c);
    for (int i = 1; i <= pieces; i++) {
        float angle = from + sweep * i / pieces;
        float x = cx + sinf(angle) * radius, y = cy - cosf(angle) * radius;
        thick_line(px, py, x, y, width, c);
        gfx_rrect(x - width / 2, y - width / 2, width, width, width / 2, c);
        px = x, py = y;
    }
}

void spinner_draw(float cx, float cy, float radius, float phase, Color color) {
    const float width = fmaxf(2.5f, radius * 0.26f), turn = 6.2831853f;
    /* the track as one stroked circle: overlapping pieces would show beads where a faint colour doubles */
    gfx_rrect_stroke(cx - radius - width / 2, cy - radius - width / 2, 2 * radius + width, 2 * radius + width,
                     radius + width / 2, width, with_alpha(color, 0.18f));
    /* the arc spins while it grows and shrinks; both are periodic in phase, so the wrap is seamless */
    float sweep = (0.12f + 0.58f * (0.5f - 0.5f * cosf(phase * turn))) * turn;
    float head = phase * turn * 2;
    stroke_arc(cx, cy, radius, head - sweep, sweep, width, color);
}
