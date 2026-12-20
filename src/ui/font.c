#include "font.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "../core/util.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../../third_party/stb_truetype.h"
#pragma GCC diagnostic pop

/* One alpha atlas shared by all faces/sizes; glyphs are rasterized on first use. */
#define ATLAS 2048
#define GLYPH_SLOTS 8192

typedef struct {
    uint32_t cp;
    uint16_t face, px; /* px = pixel size */
    bool used;
    short x0, y0, w, h; /* atlas rect */
    float xoff, yoff, adv;
} Glyph;

static stbtt_fontinfo g_font[FONT_COUNT];
static unsigned char *g_ttf[FONT_COUNT];
static Tex g_atlas;
static Glyph g_glyphs[GLYPH_SLOTS];
static int g_pen_x = 1, g_pen_y = 1, g_row_h;

/* Noto Sans as a fallback for glyphs the UI face lacks. */
static stbtt_fontinfo g_fallback;
static unsigned char *g_fallback_ttf;

static bool load_path(const char *path, stbtt_fontinfo *fi, unsigned char **data) {
    *data = (unsigned char *)file_read(path, NULL);
    bool ok = *data && stbtt_InitFont(fi, *data, stbtt_GetFontOffsetForIndex(*data, 0));
    if (!ok) {
        LOGI("font", "cannot load %s", path);
        free(*data);
        *data = NULL;
    }
    return ok;
}

static bool load_face(const char *assets, const char *file, stbtt_fontinfo *fi, unsigned char **data) {
    char *path = str_printf("%s/fonts/%s", assets, file);
    bool ok = load_path(path, fi, data);
    free(path);
    return ok;
}

/* ---- LG's system font: webOS keeps its UI typeface (LG Smart UI) with the system fonts. It is
   used from the TV, never copied into the app. */

typedef enum { WEIGHT_REGULAR, WEIGHT_SEMIBOLD, WEIGHT_BOLD, WEIGHT_EXTRABOLD, WEIGHT_COUNT } Weight;

static bool contains_nocase(const char *text, const char *word) {
    for (; *text; text++) {
        size_t i = 0;
        while (word[i] && text[i] && tolower((unsigned char)text[i]) == tolower((unsigned char)word[i])) i++;
        if (!word[i]) return true;
    }
    return false;
}

static int weight_of(const char *name) {
    if (contains_nocase(name, "italic") || contains_nocase(name, "light") || contains_nocase(name, "thin")) return -1;
    if (contains_nocase(name, "extrabold") || contains_nocase(name, "black") || contains_nocase(name, "heavy")) return WEIGHT_EXTRABOLD;
    if (contains_nocase(name, "semibold") || contains_nocase(name, "medium") || contains_nocase(name, "demi")) return WEIGHT_SEMIBOLD;
    if (contains_nocase(name, "bold")) return WEIGHT_BOLD;
    return WEIGHT_REGULAR;
}

/* The plain family only: LG_Smart_UI-Regular.ttf, -SemiBold, -Bold. Regional variants
   (LG_Smart_UI_SC, _AR_HE_TH, _Condensed) are large and drawn differently. */
static bool is_lg_ui_font(const char *name) {
    bool font_file = contains_nocase(name, ".ttf") || contains_nocase(name, ".otf");
    return font_file && strncasecmp(name, "LG_Smart_UI-", strlen("LG_Smart_UI-")) == 0;
}

/* Finds LG Smart UI files under dir (and one level of subfolders): one path per weight. */
static void find_lg_font(const char *dir, char *found[WEIGHT_COUNT], int depth) {
    DIR *listing = opendir(dir);
    if (!listing) return;
    struct dirent *item;
    while ((item = readdir(listing))) {
        if (item->d_name[0] == '.') continue;
        char *path = str_printf("%s/%s", dir, item->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode) && depth < 2) {
            find_lg_font(path, found, depth + 1);
        } else if (is_lg_ui_font(item->d_name)) {
            int weight = weight_of(item->d_name);
            if (weight >= 0 && !found[weight]) {
                found[weight] = path;
                path = NULL;
            }
        }
        free(path);
    }
    closedir(listing);
}

static const char *g_ui_family = "Nunito Sans";

const char *font_ui_family(void) { return g_ui_family; }

/* The nearest weight that exists, preferring heavier. */
static const char *nearest(char *found[WEIGHT_COUNT], Weight wanted) {
    for (int step = 0; step < WEIGHT_COUNT; step++) {
        int heavier = wanted + step, lighter = wanted - step;
        if (heavier < WEIGHT_COUNT && found[heavier]) return found[heavier];
        if (lighter >= 0 && found[lighter]) return found[lighter];
    }
    return NULL;
}

bool font_init(const char *assets, const char *system_font_dir) {
    static const Weight UI_WEIGHTS[] = {WEIGHT_REGULAR, WEIGHT_SEMIBOLD, WEIGHT_SEMIBOLD, WEIGHT_BOLD,
                                        WEIGHT_BOLD,    WEIGHT_EXTRABOLD, WEIGHT_EXTRABOLD};
    static const char *const BUNDLED_UI[] = {"NunitoSans-Regular.ttf", "NunitoSans-SemiBold.ttf", "NunitoSans-SemiBold.ttf",
                                             "NunitoSans-Bold.ttf",    "NunitoSans-Bold.ttf",     "NunitoSans-ExtraBold.ttf",
                                             "NunitoSans-ExtraBold.ttf"};
    char *lg[WEIGHT_COUNT] = {0};
    if (system_font_dir) find_lg_font(system_font_dir, lg, 0);
    bool use_lg = lg[WEIGHT_REGULAR] || lg[WEIGHT_BOLD];
    for (int i = 0; i <= FONT_DISPLAY_X; i++) {
        bool ok = use_lg && load_path(nearest(lg, UI_WEIGHTS[i]), &g_font[i], &g_ttf[i]);
        if (!ok && !load_face(assets, BUNDLED_UI[i], &g_font[i], &g_ttf[i])) return false;
        if (ok) g_ui_family = "LG Smart UI";
    }
    for (int i = 0; i < WEIGHT_COUNT; i++) {
        if (lg[i]) LOGI("font", "LG system font, weight %d: %s", i, lg[i]);
        free(lg[i]);
    }
    if (!load_face(assets, "Inter-SemiBold.ttf", &g_font[FONT_SUBTITLE], &g_ttf[FONT_SUBTITLE])) return false;
    if (!load_face(assets, "JetBrainsMono-Medium.ttf", &g_font[FONT_MONO], &g_ttf[FONT_MONO])) return false;
    load_face(assets, "NotoSans-Regular.ttf", &g_fallback, &g_fallback_ttf);
    unsigned char *zero = calloc(ATLAS, ATLAS);
    g_atlas = gfx_tex_create(ATLAS, ATLAS, true, zero);
    free(zero);
    return true;
}

static void atlas_reset(void) {
    memset(g_glyphs, 0, sizeof g_glyphs);
    g_pen_x = g_pen_y = 1;
    g_row_h = 0;
    unsigned char *zero = calloc(ATLAS, ATLAS);
    gfx_tex_update(&g_atlas, 0, 0, ATLAS, ATLAS, zero);
    free(zero);
}

static Glyph *glyph(FontFace f, int px, uint32_t cp) {
    uint32_t h = (cp * 2654435761u) ^ ((uint32_t)px * 40503u) ^ ((uint32_t)f * 97u);
    for (int probe = 0; probe < 64; probe++) {
        Glyph *g = &g_glyphs[(h + probe) & (GLYPH_SLOTS - 1)];
        if (g->used && g->cp == cp && g->px == px && g->face == f) return g;
        if (g->used) continue;
        /* rasterize */
        const stbtt_fontinfo *fi = &g_font[f];
        if (cp > 127 && g_fallback_ttf && stbtt_FindGlyphIndex(fi, (int)cp) == 0 &&
            stbtt_FindGlyphIndex(&g_fallback, (int)cp) != 0)
            fi = &g_fallback;
        float scale = stbtt_ScaleForMappingEmToPixels(fi, (float)px);
        int adv, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(fi, (int)cp, &adv, &lsb);
        stbtt_GetCodepointBitmapBox(fi, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
        int w = x1 - x0, hgt = y1 - y0;
        if (g_pen_x + w + 1 >= ATLAS) {
            g_pen_x = 1;
            g_pen_y += g_row_h + 1;
            g_row_h = 0;
        }
        if (g_pen_y + hgt + 1 >= ATLAS) {
            atlas_reset();
            return glyph(f, px, cp);
        }
        g->used = true;
        g->cp = cp, g->px = (uint16_t)px, g->face = (uint16_t)f;
        g->x0 = (short)g_pen_x, g->y0 = (short)g_pen_y, g->w = (short)w, g->h = (short)hgt;
        g->xoff = (float)x0, g->yoff = (float)y0, g->adv = adv * scale;
        if (w > 0 && hgt > 0) {
            unsigned char *bmp = malloc((size_t)w * hgt);
            stbtt_MakeCodepointBitmap(fi, bmp, w, hgt, w, scale, scale, (int)cp);
            gfx_tex_update(&g_atlas, g_pen_x, g_pen_y, w, hgt, bmp);
            free(bmp);
        }
        g_pen_x += w + 1;
        if (hgt > g_row_h) g_row_h = hgt;
        return g;
    }
    atlas_reset();
    return glyph(f, px, cp);
}

/* Framebuffer pixels per UI unit: glyphs are rasterized at the real output size so text stays sharp
 * when the 1920x1080 canvas is scaled (simulator windows). 1.0 on the TV. */
static float g_px_scale = 1.0f;

void font_set_pixel_scale(float s) { g_px_scale = s > 0.1f ? s : 1.0f; }

static uint32_t utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = *p++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) c &= (0x3F >> extra);
    for (int i = 0; i < extra && (*p & 0xC0) == 0x80; i++) c = (c << 6) | (*p++ & 0x3F);
    *s = (const char *)p;
    return c;
}

static float ascent(FontFace f, int px) {
    int a, d, g;
    stbtt_GetFontVMetrics(&g_font[f], &a, &d, &g);
    return a * stbtt_ScaleForMappingEmToPixels(&g_font[f], (float)px);
}

float text_line_height(FontFace f, float size) {
    int a, d, g;
    stbtt_GetFontVMetrics(&g_font[f], &a, &d, &g);
    return (a - d) * stbtt_ScaleForMappingEmToPixels(&g_font[f], size);
}

static float run(FontFace f, float size, float x, float y, Color c, const char *s, const char *end, bool draw) {
    float k = g_px_scale;
    int px = (int)lroundf(size * k);
    float base = roundf((y + ascent(f, px) / k) * k) / k;
    float pen = x;
    while (*s && (!end || s < end)) {
        uint32_t cp = utf8_next(&s);
        if (cp == '\n') break;
        Glyph *g = glyph(f, px, cp);
        if (draw && g->w > 0) {
            float gx = roundf((pen + g->xoff / k) * k) / k, gy = base + g->yoff / k;
            gfx_image(&g_atlas, g->x0, g->y0, g->w, g->h, gx, gy, g->w / k, g->h / k, c, 0);
        }
        pen += g->adv / k;
    }
    return pen - x;
}

float text_draw(FontFace f, float size, float x, float y, Color c, const char *s) {
    return s ? run(f, size, x, y, c, s, NULL, true) : 0;
}

float text_width(FontFace f, float size, const char *s) { return s ? run(f, size, 0, 0, RGBA(0, 0, 0, 0), s, NULL, false) : 0; }

float text_draw_fit(FontFace f, float size, float x, float y, float max_w, int align, Color c, const char *s) {
    if (!s || !*s) return 0;
    float w = text_width(f, size, s);
    if (w <= max_w) {
        float ox = align == 1 ? (max_w - w) / 2 : align == 2 ? max_w - w : 0;
        return run(f, size, x + ox, y, c, s, NULL, true);
    }
    const char *ell = "\xE2\x80\xA6";
    float ew = text_width(f, size, ell);
    /* longest prefix that fits */
    const char *p = s, *cut = s;
    float acc = 0;
    int px = (int)lroundf(size * g_px_scale);
    while (*p) {
        const char *q = p;
        uint32_t cp = utf8_next(&q);
        float a = glyph(f, px, cp)->adv / g_px_scale;
        if (acc + a + ew > max_w) break;
        acc += a;
        p = q;
        cut = p;
    }
    while (cut > s && cut[-1] == ' ') cut--;
    float ox = align == 1 ? (max_w - acc - ew) / 2 : align == 2 ? max_w - acc - ew : 0;
    float used = run(f, size, x + ox, y, c, s, cut, true);
    return used + run(f, size, x + ox + used, y, c, ell, NULL, true);
}

int text_wrap_measure(FontFace f, float size, float max_w, int max_lines, const char *s, float *widest) {
    /* the same greedy wrapping as text_draw_wrapped, measured without drawing */
    int line = 0;
    float widest_line = 0;
    const char *p = s ? s : "";
    while (*p && line < max_lines) {
        const char *end = p, *last_fit = NULL;
        float fit_w = 0;
        for (;;) {
            const char *q = end;
            while (*q == ' ') q++;
            while (*q && *q != ' ' && *q != '\n') q++;
            float w = run(f, size, 0, 0, (Color){0}, p, q, false);
            if (w > max_w && last_fit) break;
            last_fit = q, fit_w = w;
            end = q;
            if (!*q || *q == '\n' || w > max_w) break;
        }
        widest_line = fmaxf(widest_line, fminf(fit_w, max_w));
        p = last_fit;
        while (*p == ' ' || *p == '\n') p++;
        line++;
    }
    if (widest) *widest = widest_line;
    return line;
}

float text_draw_wrapped(FontFace f, float size, float x, float y, float max_w, int max_lines, float gap, int align,
                        Color c, const char *s) {
    if (!s) return 0;
    float lh = text_line_height(f, size) + gap;
    int line = 0;
    const char *p = s;
    while (*p && line < max_lines) {
        /* greedy: extend word by word */
        const char *end = p, *last_fit = NULL;
        for (;;) {
            const char *q = end;
            while (*q == ' ') q++;
            while (*q && *q != ' ' && *q != '\n') q++;
            float w = run(f, size, 0, 0, c, p, q, false);
            if (w > max_w && last_fit) break;
            last_fit = q;
            end = q;
            if (!*q || *q == '\n' || w > max_w) break;
        }
        bool last = line == max_lines - 1;
        char *chunk = last ? strdup(p) : strndup(p, (size_t)(last_fit - p));
        if (last) {
            char *nl = strchr(chunk, '\n');
            if (nl) *nl = 0;
        }
        text_draw_fit(f, size, x, y + line * lh, max_w, align, c, chunk);
        free(chunk);
        p = last_fit;
        while (*p == ' ' || *p == '\n') p++;
        line++;
    }
    return line * lh;
}
