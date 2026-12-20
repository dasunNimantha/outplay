#include "subtitle_draw.h"

#include <stdlib.h>
#include <string.h>

#include "../core/util.h"
#include "font.h"
#include "gfx.h"
#include "settings.h"

#define SUBTITLE_BASE_SIZE 52.0f
#define SUBTITLE_LINE_GAP 6.0f
#define SUBTITLE_MAX_LINES 4

/* The widest of the text's lines, for the box behind them. */
static float widest_line(const char *text, float size) {
    float widest = 0;
    char *copy = strdup(text);
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        widest = MAX(widest, text_width(FONT_SUBTITLE, size, line));
    }
    free(copy);
    return widest;
}

void subtitle_text_draw(const char *text, float left, float width, float bottom) {
    const Settings *s = settings();
    const float size = SUBTITLE_BASE_SIZE * s->subtitle_scale;
    int lines = 1;
    for (const char *c = text; *c; c++) lines += *c == '\n';
    lines = MIN(lines, SUBTITLE_MAX_LINES);
    float line_h = text_line_height(FONT_SUBTITLE, size) + SUBTITLE_LINE_GAP;
    float y = bottom - lines * line_h;
    Color colour = settings_colour(s->subtitle_colour);
    switch (s->subtitle_background) {
    case SUBTITLE_BOX: {
        float pad = size * 0.35f, box_w = MIN(width, widest_line(text, size)) + 2 * pad;
        gfx_rrect(left + (width - box_w) / 2, y - pad * 0.6f, box_w, lines * line_h + pad * 0.8f, size * 0.25f, HEX(0x000000B8));
        break;
    }
    case SUBTITLE_SHADOW: {
        float drop = MAX(2.0f, size * 0.06f);
        text_draw_wrapped(FONT_SUBTITLE, size, left + drop, y + drop, width, SUBTITLE_MAX_LINES, SUBTITLE_LINE_GAP, 1,
                          HEX(0x000000D0), text);
        break;
    }
    default: {
        /* an outline drawn as offset copies keeps the text readable on bright pictures */
        static const float OFFSETS[8][2] = {{-3, 0}, {3, 0}, {0, -3}, {0, 3}, {-2, -2}, {2, -2}, {-2, 2}, {2, 2}};
        float reach = s->subtitle_scale; /* thicker with the text */
        for (int i = 0; i < 8; i++)
            text_draw_wrapped(FONT_SUBTITLE, size, left + OFFSETS[i][0] * reach, y + OFFSETS[i][1] * reach, width,
                              SUBTITLE_MAX_LINES, SUBTITLE_LINE_GAP, 1, HEX(0x000000E6), text);
        break;
    }
    }
    text_draw_wrapped(FONT_SUBTITLE, size, left, y, width, SUBTITLE_MAX_LINES, SUBTITLE_LINE_GAP, 1, colour, text);
}
