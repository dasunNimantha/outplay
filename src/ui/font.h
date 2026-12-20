#pragma once
#include <stdbool.h>

#include "gfx.h"

typedef enum {
    /* LG's own typeface from the TV (webOS's system UI font), or Nunito Sans when it isn't found */
    FONT_REGULAR, FONT_MEDIUM, FONT_SEMIBOLD, FONT_BOLD, FONT_DISPLAY_SEMI, FONT_DISPLAY, FONT_DISPLAY_X,
    /* Inter SemiBold: text subtitles, a neutral face over any picture */
    FONT_SUBTITLE,
    /* JetBrains Mono: file names and technical details */
    FONT_MONO,
    FONT_COUNT
} FontFace;

/* system_font_dir: where the TV keeps its fonts (LG's UI font is used from there when present),
   or NULL. */
bool font_init(const char *assets_dir, const char *system_font_dir);
/* The UI face in use, for the log: "LG Smart UI" or "Nunito Sans". */
const char *font_ui_family(void);
void font_set_pixel_scale(float framebuffer_px_per_ui_px);
/* Draws UTF-8 text with its top-left at (x, y). Returns the advance width. */
float text_draw(FontFace f, float size, float x, float y, Color c, const char *s);
float text_width(FontFace f, float size, const char *s);
/* Draws truncated with "…" to fit max_w. align: 0 left, 1 centre, 2 right (within max_w). */
float text_draw_fit(FontFace f, float size, float x, float y, float max_w, int align, Color c, const char *s);
float text_line_height(FontFace f, float size);
/* How text_draw_wrapped would break the text: its line count (at most max_lines), and in *widest the
   widest line's width (NULL: not wanted). */
int text_wrap_measure(FontFace f, float size, float max_w, int max_lines, const char *s, float *widest);
/* Wraps to max_w; draws at most max_lines lines. Returns height used. */
float text_draw_wrapped(FontFace f, float size, float x, float y, float max_w, int max_lines, float line_gap, int align,
                        Color c, const char *s);
