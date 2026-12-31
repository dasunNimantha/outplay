#pragma once
/* Minimal batched GLES2 2D renderer: one shader, one VBO. Solid and textured quads with optional
 * anti-aliased rounded corners and outlines done in the fragment shader (no tessellation).
 * Coordinates are virtual 1920x1080 pixels, origin top-left. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UI_W 1920
#define UI_H 1080

typedef struct {
    uint8_t r, g, b, a;
} Color;

#define RGBA(r, g, b, a) ((Color){(r), (g), (b), (a)})
#define HEX(h) ((Color){((h) >> 24) & 255, ((h) >> 16) & 255, ((h) >> 8) & 255, (h) & 255})

typedef struct {
    unsigned id;
    int w, h;
    bool alpha_only;
    bool light; /* logos: mostly light pixels (needs a dark backdrop) */
    uint8_t tint[3]; /* logos: dominant colour (saturation-weighted), for ambient tinting */
} Tex;

bool gfx_init(void);                 /* after the GL context is current */
void gfx_begin(int fb_w, int fb_h);  /* sets viewport/projection for this frame */
void gfx_end(void);                  /* flushes */
void gfx_flush(void);
void gfx_clear(Color c);

void gfx_rect(float x, float y, float w, float h, Color c);
void gfx_rrect(float x, float y, float w, float h, float radius, Color c);
/* Rounded pseudo-frost: a tinted gradient with subtle procedural grain. It deliberately does not
 * sample the video plane, which is composited separately by webOS. */
void gfx_frost_rrect(float x, float y, float w, float h, float radius, Color top, Color bottom);
/* Rounded horizontal gradient (left -> right), e.g. progress fills. */
void gfx_rrect_hgradient(float x, float y, float w, float h, float radius, Color left, Color right);
/* Anti-aliased. */
void gfx_tri(float x0, float y0, float x1, float y1, float x2, float y2, Color c);
/* A line of the given width with round ends, anti-aliased. */
void gfx_line(float x0, float y0, float x1, float y1, float width, Color c);
void gfx_rrect_stroke(float x, float y, float w, float h, float radius, float stroke, Color c);
/* Textured quad: src rect in texels, tinted by c (white = as is). radius > 0 rounds the corners. */
void gfx_image(const Tex *t, float sx, float sy, float sw, float sh, float x, float y, float w, float h, Color c,
               float radius);
/* Two-colour linear gradient (vertical: from = top; else from = left). */
void gfx_gradient(float x, float y, float w, float h, Color from, Color to, bool vertical);
/* Soft drop shadow: a rounded rect blurred over `soft` px. */
void gfx_shadow(float x, float y, float w, float h, float radius, float soft, Color c);
/* Uniform scale about (cx, cy) for everything drawn until reset with s = 1 (focus zoom). */
void gfx_scale(float cx, float cy, float s);
/* Global opacity multiplier for fades (0..1). */
void gfx_alpha(float a);
/* Scissor in virtual coordinates; w <= 0 disables. */
void gfx_clip(float x, float y, float w, float h);

/* Reads the framebuffer and writes a binary PPM (debug/automation). */
bool gfx_screenshot(const char *path, int fb_w, int fb_h);

Tex gfx_tex_create(int w, int h, bool alpha_only, const void *pixels);
void gfx_tex_update(Tex *t, int x, int y, int w, int h, const void *pixels);
void gfx_tex_destroy(Tex *t);

/* An arc of a circle with round ends, in one piece; angles in radians, clockwise from the top. */
void gfx_arc(float cx, float cy, float radius, float from, float sweep, float width, Color c);

/* An 8-bit NV12 picture (tightly packed planes) drawn into the rect; luma NULL redraws the last one.
   sd_colours: BT.601, else BT.709. interlaced: neighbouring lines are blended, so moving edges don't comb. */
void gfx_video_nv12(const uint8_t *luma, const uint8_t *chroma, int w, int h, bool sd_colours, bool interlaced, float x,
                    float y, float dw, float dh);
/* Whether pictures in GPU memory (dma-bufs) can be drawn without a copy; tried once. */
bool gfx_video_import_supported(void);
/* Draws the NV12 picture whose planes are at these offsets in the dma-buf `fd` (rows of w bytes)
   without copying it; false when it can't (draw it with gfx_video_nv12). Each frame's import is kept
   until gfx_video_forget. */
bool gfx_video_nv12_buffer(int fd, size_t luma_offset, size_t chroma_offset, int w, int h, bool sd_colours, bool interlaced,
                           float x, float y, float dw, float dh);
/* Lets go of the imported pictures: before the memory they are in is freed. */
void gfx_video_forget(void);
