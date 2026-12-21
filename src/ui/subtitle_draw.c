#include "subtitle_draw.h"

#include "../core/util.h"
#include "font.h"
#include "gfx.h"
#include "settings.h"

#define SUBTITLE_BASE_SIZE 52.0f
#define SUBTITLE_LINE_GAP 6.0f
#define SUBTITLE_MAX_LINES 4

void subtitle_text_draw(const char *text, float left, float width, float bottom) {
    subtitle_text_draw_scaled(text, left, width, bottom, 1.0f);
}

void subtitle_text_draw_scaled(const char *text, float left, float width, float bottom, float screen_scale) {
    const Settings *s = settings();
    const float size = SUBTITLE_BASE_SIZE * s->subtitle_scale * screen_scale;
    float widest = 0;
    int lines = MAX(1, text_wrap_measure(FONT_SUBTITLE, size, width, SUBTITLE_MAX_LINES, text, &widest));
    float line_h = text_line_height(FONT_SUBTITLE, size) + SUBTITLE_LINE_GAP;
    float y = bottom - lines * line_h;
    Color colour = settings_colour(s->subtitle_colour);
    switch (s->subtitle_background) {
    case SUBTITLE_BOX: {
        float pad = size * 0.35f, box_w = widest + 2 * pad;
        gfx_rrect(left + (width - box_w) / 2, y - pad * 0.6f, box_w, lines * line_h + pad * 0.8f, size * 0.25f, HEX(0x000000B8));
        break;
    }
    case SUBTITLE_SHADOW: {
        float drop = MAX(1.0f, size * 0.06f);
        text_draw_wrapped(FONT_SUBTITLE, size, left + drop, y + drop, width, SUBTITLE_MAX_LINES, SUBTITLE_LINE_GAP, 1,
                          HEX(0x000000D0), text);
        break;
    }
    default: {
        /* an outline drawn as offset copies keeps the text readable on bright pictures */
        static const float OFFSETS[8][2] = {{-3, 0}, {3, 0}, {0, -3}, {0, 3}, {-2, -2}, {2, -2}, {-2, 2}, {2, 2}};
        float reach = s->subtitle_scale * screen_scale; /* thicker with the text */
        for (int i = 0; i < 8; i++)
            text_draw_wrapped(FONT_SUBTITLE, size, left + OFFSETS[i][0] * reach, y + OFFSETS[i][1] * reach, width,
                              SUBTITLE_MAX_LINES, SUBTITLE_LINE_GAP, 1, HEX(0x000000E6), text);
        break;
    }
    }
    text_draw_wrapped(FONT_SUBTITLE, size, left, y, width, SUBTITLE_MAX_LINES, SUBTITLE_LINE_GAP, 1, colour, text);
}
