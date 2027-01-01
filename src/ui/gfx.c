#define _GNU_SOURCE /* RTLD_DEFAULT */
#include "gfx.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <SDL2/SDL.h>
#include <SDL2/SDL_opengles2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/gpu_memory.h"
#include "../core/util.h"
#include "../player/video_frames.h"

/* GL entry points through SDL so the same code links on desktop (Mesa GLES) and the TV. */
#define GLFN(ret, name, args) static ret(GL_APIENTRY *p_##name) args;
#define GL_FUNCS                                                                                         \
    GLFN(void, glActiveTexture, (GLenum))                                                                \
    GLFN(void, glAttachShader, (GLuint, GLuint))                                                         \
    GLFN(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *))                                   \
    GLFN(void, glBindBuffer, (GLenum, GLuint))                                                           \
    GLFN(void, glBindTexture, (GLenum, GLuint))                                                          \
    GLFN(void, glBindFramebuffer, (GLenum, GLuint))                                                      \
    GLFN(void, glBlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum))                                    \
    GLFN(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum))                                 \
    GLFN(void, glClear, (GLbitfield))                                                                    \
    GLFN(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                       \
    GLFN(void, glCompileShader, (GLuint))                                                                \
    GLFN(GLuint, glCreateProgram, (void))                                                                \
    GLFN(GLuint, glCreateShader, (GLenum))                                                               \
    GLFN(void, glDeleteTextures, (GLsizei, const GLuint *))                                              \
    GLFN(void, glDisable, (GLenum))                                                                      \
    GLFN(void, glDrawArrays, (GLenum, GLint, GLsizei))                                                   \
    GLFN(void, glEnable, (GLenum))                                                                       \
    GLFN(void, glEnableVertexAttribArray, (GLuint))                                                      \
    GLFN(void, glGenBuffers, (GLsizei, GLuint *))                                                        \
    GLFN(void, glGenTextures, (GLsizei, GLuint *))                                                       \
    GLFN(void, glGetProgramiv, (GLuint, GLenum, GLint *))                                                \
    GLFN(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))                               \
    GLFN(void, glGetShaderiv, (GLuint, GLenum, GLint *))                                                 \
    GLFN(GLint, glGetUniformLocation, (GLuint, const GLchar *))                                          \
    GLFN(void, glLinkProgram, (GLuint))                                                                  \
    GLFN(void, glPixelStorei, (GLenum, GLint))                                                           \
    GLFN(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))                                                           \
    GLFN(void, glScissor, (GLint, GLint, GLsizei, GLsizei))                                              \
    GLFN(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *))                  \
    GLFN(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    GLFN(void, glTexParameteri, (GLenum, GLenum, GLint))                                                 \
    GLFN(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    GLFN(void, glUniform1i, (GLint, GLint))                                                              \
    GLFN(void, glUniform1f, (GLint, GLfloat))                                                            \
    GLFN(void, glUniform2f, (GLint, GLfloat, GLfloat))                                                   \
    GLFN(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat))                                 \
    GLFN(void, glUseProgram, (GLuint))                                                                   \
    GLFN(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))         \
    GLFN(void, glViewport, (GLint, GLint, GLsizei, GLsizei))
GL_FUNCS
#undef GLFN

static bool load_gl(void) {
#define GLFN(ret, name, args)                                                                            \
    p_##name = (ret(GL_APIENTRY *) args)SDL_GL_GetProcAddress(#name);                                    \
    if (!p_##name) {                                                                                     \
        LOGI("gfx", "missing GL function %s", #name);                                                    \
        return false;                                                                                    \
    }
    GL_FUNCS
#undef GLFN
    return true;
}

typedef struct {
    float x, y, u, v;
    uint8_t r, g, b, a;
    float lx, ly;         /* position relative to the rect centre */
    float hw, hh, rad;    /* half size, corner radius */
    float mode, stroke;   /* 0 solid, 1 alpha texture, 2 rgba texture; stroke width (0 = fill) */
} Vtx;

#define MAX_VTX 6 * 2048

static Vtx g_vtx[MAX_VTX];
static int g_nvtx;
static GLuint g_vbo, g_white;
/* One shader per kind of quad: the TV's GPU runs a plain fill ~6x faster through a minimal shader than
 * through the full one (measured: 4 full-screen layers 4.9 ms vs 29.8 ms), so the rounded-edge shader
 * is used only where an edge or shadow is drawn. */
enum { P_FULL, P_FLAT, P_TEXA, P_TEXC, P_GRAIN, P_COUNT };
static GLuint g_progs[P_COUNT];
static int g_cur_prog = P_FLAT;
static GLuint g_cur_tex;
static int g_fb_w, g_fb_h;
static float g_sx = 1, g_cx, g_cy; /* current scale transform */
static float g_alpha = 1;          /* fade multiplier */

static const char *VS =
    "attribute vec2 a_pos; attribute vec2 a_uv; attribute vec4 a_col; attribute vec2 a_local;\n"
    "attribute vec3 a_rr; attribute vec2 a_ms;\n"
    "uniform vec2 u_view;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying vec2 v_local; varying vec3 v_rr; varying vec2 v_ms;\n"
    "void main(){ v_uv=a_uv; v_col=a_col; v_local=a_local; v_rr=a_rr; v_ms=a_ms;\n"
    "  gl_Position = vec4(a_pos.x/u_view.x*2.0-1.0, 1.0-a_pos.y/u_view.y*2.0, 0.0, 1.0); }\n";

/* highp where the GPU has it (the TV's Mali does): at mediump, distances squared overflow past ~256 px
 * (length() in sd), so large shadows/glows vanish, and the grain's sin() argument overflows. Desktop
 * GL ignores precision, which is why the simulator never showed it. */
static const char *FS =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec2 v_uv; varying vec4 v_col; varying vec2 v_local; varying vec3 v_rr; varying vec2 v_ms;\n"
    "uniform sampler2D u_tex;\n"
    /* length() rescaled so q*q stays in range even at mediump */
    "float len(vec2 v){ float m = max(abs(v.x), abs(v.y)); if (m <= 0.0) return 0.0; vec2 u = v / m; return m * sqrt(dot(u, u)); }\n"
    "float sd(vec2 p, vec2 h, float r){ vec2 q = abs(p) - h + r; return len(max(q,0.0)) + min(max(q.x,q.y),0.0) - r; }\n"
    "void main(){\n"
    "  vec4 c = v_col;\n"
    /* an arc with round ends: v_local from the centre (px), v_rr = (radius, half width, middle angle),
       v_ms.y = half the sweep; angles run clockwise from the top */
    "  if (v_ms.x > 4.5) {\n"
    "    float da = atan(v_local.x, -v_local.y) - v_rr.z;\n"
    "    da -= 6.2831853 * floor((da + 3.1415927) / 6.2831853);\n"
    "    float d;\n"
    "    if (abs(da) <= v_ms.y) d = abs(len(v_local) - v_rr.x) - v_rr.y;\n"
    "    else { float e = v_rr.z + sign(da) * v_ms.y; d = len(v_local - v_rr.x * vec2(sin(e), -cos(e))) - v_rr.y; }\n"
    "    c.a *= clamp(0.5 - d, 0.0, 1.0); gl_FragColor = c; return;\n"
    "  }\n"
    /* a triangle: v_rr holds the distances (px) to its three edges, positive inside */
    "  if (v_ms.x > 3.5) { c.a *= clamp(min(v_rr.x, min(v_rr.y, v_rr.z)) + 0.5, 0.0, 1.0); gl_FragColor = c; return; }\n"
    "  if (v_ms.x > 2.5) {\n"
    "    vec2 g = mod(gl_FragCoord.xy, 64.0);\n"
    "    float n = fract(sin(dot(g, vec2(12.9898,78.233))) * 437.585453);\n"
    "    c.rgb = clamp(c.rgb + (n - 0.5) * 0.025, 0.0, 1.0);\n"
    "  } else if (v_ms.x > 1.5) c *= texture2D(u_tex, v_uv);\n"
    "  else if (v_ms.x > 0.5) c.a *= texture2D(u_tex, v_uv).a;\n"
    "  if (v_rr.z > 0.0 || v_ms.y != 0.0) {\n"
    "    float d = sd(v_local, v_rr.xy, v_rr.z);\n"
    "    float a = v_ms.y < 0.0 ? clamp(0.5 - d / -v_ms.y, 0.0, 1.0) : clamp(0.5 - d, 0.0, 1.0);\n"
    "    if (v_ms.y > 0.0) a *= clamp(0.5 + d + v_ms.y, 0.0, 1.0);\n"
    "    c.a *= a;\n"
    "  }\n"
    "  gl_FragColor = c;\n"
    "}\n";

#define HP_DEF "#ifdef GL_FRAGMENT_PRECISION_HIGH\n#define HP highp\n#else\n#define HP mediump\n#endif\n"
static const char *VS_SIMPLE =
    "#define HP highp\n"
    "attribute vec2 a_pos; attribute vec2 a_uv; attribute vec4 a_col;\n"
    "uniform vec2 u_view;\n"
    "varying mediump vec4 v_col; varying HP vec2 v_uv;\n"
    "void main(){ v_col=a_col; v_uv=a_uv;\n"
    "  gl_Position = vec4(a_pos.x/u_view.x*2.0-1.0, 1.0-a_pos.y/u_view.y*2.0, 0.0, 1.0); }\n";
static const char *FS_FLAT =
    "precision mediump float;\n"
    "varying vec4 v_col;\n"
    "void main(){ gl_FragColor = v_col; }\n";
static const char *FS_TEXA = HP_DEF
    "precision mediump float;\n"
    "varying vec4 v_col; varying HP vec2 v_uv; uniform sampler2D u_tex;\n"
    "void main(){ gl_FragColor = vec4(v_col.rgb, v_col.a * texture2D(u_tex, v_uv).a); }\n";
static const char *FS_TEXC = HP_DEF
    "precision mediump float;\n"
    "varying vec4 v_col; varying HP vec2 v_uv; uniform sampler2D u_tex;\n"
    "void main(){ gl_FragColor = v_col * texture2D(u_tex, v_uv); }\n";
static const char *FS_GRAIN = HP_DEF
    "precision mediump float;\n"
    "varying vec4 v_col;\n"
    "void main(){\n"
    "  HP vec2 g = mod(gl_FragCoord.xy, 64.0);\n"
    "  HP float n = fract(sin(dot(g, vec2(12.9898,78.233))) * 437.585453);\n"
    "  gl_FragColor = vec4(clamp(v_col.rgb + (float(n) - 0.5) * 0.025, 0.0, 1.0), v_col.a);\n"
    "}\n";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = p_glCreateShader(type);
    p_glShaderSource(s, 1, &src, NULL);
    p_glCompileShader(s);
    GLint ok = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        p_glGetShaderInfoLog(s, sizeof log, NULL, log);
        LOGI("gfx", "shader: %s", log);
    }
    return s;
}

static GLuint link_program(const char *vs, const char *fs) {
    GLuint p = p_glCreateProgram();
    p_glAttachShader(p, compile(GL_VERTEX_SHADER, vs));
    p_glAttachShader(p, compile(GL_FRAGMENT_SHADER, fs));
    const char *attrs[] = {"a_pos", "a_uv", "a_col", "a_local", "a_rr", "a_ms"};
    for (int i = 0; i < 6; i++) p_glBindAttribLocation(p, i, attrs[i]);
    p_glLinkProgram(p);
    GLint ok = 0;
    p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        LOGI("gfx", "program link failed");
        return 0;
    }
    p_glUseProgram(p); /* uniforms never change: set once */
    p_glUniform2f(p_glGetUniformLocation(p, "u_view"), UI_W, UI_H);
    GLint t = p_glGetUniformLocation(p, "u_tex");
    if (t >= 0) p_glUniform1i(t, 0);
    return p;
}

bool gfx_init(void) {
    if (!load_gl()) return false;
    g_progs[P_FULL] = link_program(VS, FS);
    g_progs[P_FLAT] = link_program(VS_SIMPLE, FS_FLAT);
    g_progs[P_TEXA] = link_program(VS_SIMPLE, FS_TEXA);
    g_progs[P_TEXC] = link_program(VS_SIMPLE, FS_TEXC);
    g_progs[P_GRAIN] = link_program(VS_SIMPLE, FS_GRAIN);
    if (!g_progs[P_FULL]) return false;
    for (int i = 1; i < P_COUNT; i++)
        if (!g_progs[i]) g_progs[i] = g_progs[P_FULL]; /* the full shader draws everything */
    p_glGenBuffers(1, &g_vbo);
    uint32_t white = 0xffffffff;
    Tex t = gfx_tex_create(1, 1, false, &white);
    g_white = t.id;
    return true;
}

static void setup_state(void) {
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glViewport(0, 0, g_fb_w, g_fb_h);
    p_glUseProgram(g_progs[g_cur_prog]);
    p_glEnable(GL_BLEND);
    /* Correct destination alpha so the TV compositor blends the UI over the video plane. */
    p_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    p_glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    size_t st = sizeof(Vtx);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, st, (void *)offsetof(Vtx, x));
    p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, st, (void *)offsetof(Vtx, u));
    p_glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, st, (void *)offsetof(Vtx, r));
    p_glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, st, (void *)offsetof(Vtx, lx));
    p_glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, st, (void *)offsetof(Vtx, hw));
    p_glVertexAttribPointer(5, 2, GL_FLOAT, GL_FALSE, st, (void *)offsetof(Vtx, mode));
    for (int i = 0; i < 6; i++) p_glEnableVertexAttribArray(i);
    p_glActiveTexture(GL_TEXTURE0);
    g_cur_tex = g_white;
    p_glBindTexture(GL_TEXTURE_2D, g_white);
}

void gfx_begin(int fb_w, int fb_h) {
    g_fb_w = fb_w, g_fb_h = fb_h;
    g_sx = 1, g_alpha = 1;
    g_nvtx = 0;
    setup_state();
    p_glDisable(GL_SCISSOR_TEST);
}

void gfx_clear(Color c) {
    p_glClearColor(c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f);
    p_glClear(GL_COLOR_BUFFER_BIT);
}

void gfx_flush(void) {
    if (!g_nvtx) return;
    p_glBufferData(GL_ARRAY_BUFFER, sizeof(Vtx) * g_nvtx, g_vtx, GL_STREAM_DRAW);
    p_glDrawArrays(GL_TRIANGLES, 0, g_nvtx);
    g_nvtx = 0;
}

void gfx_end(void) { gfx_flush(); }

void gfx_clip(float x, float y, float w, float h) {
    gfx_flush();
    if (w <= 0) {
        p_glDisable(GL_SCISSOR_TEST);
        return;
    }
    float sx = (float)g_fb_w / UI_W, sy = (float)g_fb_h / UI_H;
    p_glEnable(GL_SCISSOR_TEST);
    p_glScissor((int)(x * sx), (int)(g_fb_h - (y + h) * sy), (int)(w * sx + 0.5f), (int)(h * sy + 0.5f));
}

static void use_tex(GLuint id) {
    if (id == g_cur_tex) return;
    gfx_flush();
    g_cur_tex = id;
    p_glBindTexture(GL_TEXTURE_2D, id);
}

static void use_prog(int p) {
    if (p == g_cur_prog) return;
    gfx_flush();
    g_cur_prog = p;
    p_glUseProgram(g_progs[p]);
}

/* Which shader a quad needs: the full one only for an edge (radius, outline or shadow). */
static int prog_for(const Vtx *v) {
    if (v->rad > 0 || v->stroke != 0 || v->mode > 3.5f) return P_FULL;
    return v->mode > 2.5f ? P_GRAIN : v->mode > 1.5f ? P_TEXC : v->mode > 0.5f ? P_TEXA : P_FLAT;
}

static void emit(const Vtx *tl, const Vtx *tr, const Vtx *br, const Vtx *bl) {
    use_prog(prog_for(tl));
    if (g_nvtx + 6 > MAX_VTX) gfx_flush();
    Vtx *o = &g_vtx[g_nvtx];
    o[0] = *tl, o[1] = *tr, o[2] = *br, o[3] = *tl, o[4] = *br, o[5] = *bl;
    g_nvtx += 6;
}

static Color g_grad[4];                 /* per-corner colours for the next quad (tl, tr, br, bl) */
static bool g_use_grad;

void gfx_alpha(float a) { g_alpha = a < 0 ? 0 : a > 1 ? 1 : a; }

void gfx_scale(float cx, float cy, float s) {
    g_cx = cx, g_cy = cy, g_sx = s;
}

static float lerpf(float p, float q, float t) { return p + (q - p) * t; }
static uint8_t lerpb(uint8_t p, uint8_t q, float t) { return (uint8_t)(p + (q - p) * t + 0.5f); }

static Vtx vlerp(const Vtx *p, const Vtx *q, float t) {
    Vtx r = *p;
    r.x = lerpf(p->x, q->x, t), r.y = lerpf(p->y, q->y, t), r.u = lerpf(p->u, q->u, t), r.v = lerpf(p->v, q->v, t);
    r.r = lerpb(p->r, q->r, t), r.g = lerpb(p->g, q->g, t), r.b = lerpb(p->b, q->b, t), r.a = lerpb(p->a, q->a, t);
    r.lx = lerpf(p->lx, q->lx, t), r.ly = lerpf(p->ly, q->ly, t);
    return r;
}

/* Point (fx, fy) of the quad with corners c4 = tl, tr, br, bl. */
static Vtx vat(const Vtx *c4, float fx, float fy) {
    Vtx top = vlerp(&c4[0], &c4[1], fx), bot = vlerp(&c4[3], &c4[2], fx);
    return vlerp(&top, &bot, fy);
}

/* Emits the part [fx0,fx1] x [fy0,fy1] of a quad. flat: inside the shape, so no edge math. */
static void sub_quad(const Vtx *c4, float fx0, float fy0, float fx1, float fy1, bool flat) {
    if (fx1 <= fx0 || fy1 <= fy0) return;
    Vtx p[4] = {vat(c4, fx0, fy0), vat(c4, fx1, fy0), vat(c4, fx1, fy1), vat(c4, fx0, fy1)};
    if (flat)
        for (int i = 0; i < 4; i++) p[i].rad = 0, p[i].stroke = 0;
    emit(&p[0], &p[1], &p[2], &p[3]);
}

static void quad(float x, float y, float w, float h, float u0, float v0, float u1, float v1, Color c, float rad,
                 float mode, float stroke) {
    if (g_sx != 1.0f) {
        x = g_cx + (x - g_cx) * g_sx, y = g_cy + (y - g_cy) * g_sx;
        w *= g_sx, h *= g_sx, rad *= g_sx;
        if (stroke > 0) stroke *= g_sx;
    }
    if (g_alpha < 1) c.a = (uint8_t)(c.a * g_alpha);
    /* Pad the geometry by 1px so the anti-aliased edge isn't clipped. */
    float pad = stroke < 0 ? -stroke : (rad > 0 || stroke > 0) ? 1.0f : 0.0f;
    float hw = w * 0.5f, hh = h * 0.5f;
    float X0 = x - pad, Y0 = y - pad, X1 = x + w + pad, Y1 = y + h + pad;
    float du = w > 0 ? (u1 - u0) / w * pad : 0, dv = h > 0 ? (v1 - v0) / h * pad : 0;
    Vtx a = {X0, Y0, u0 - du, v0 - dv, c.r, c.g, c.b, c.a, -hw - pad, -hh - pad, hw, hh, rad, mode, stroke};
    Vtx b = a, cc = a, d = a;
    b.x = X1, b.u = u1 + du, b.lx = hw + pad;
    cc.x = X1, cc.y = Y1, cc.u = u1 + du, cc.v = v1 + dv, cc.lx = hw + pad, cc.ly = hh + pad;
    d.y = Y1, d.v = v1 + dv, d.ly = hh + pad;
    if (g_use_grad) {
        Color *gc = g_grad;
        a.r = gc[0].r, a.g = gc[0].g, a.b = gc[0].b, a.a = gc[0].a;
        b.r = gc[1].r, b.g = gc[1].g, b.b = gc[1].b, b.a = gc[1].a;
        cc.r = gc[2].r, cc.g = gc[2].g, cc.b = gc[2].b, cc.a = gc[2].a;
        d.r = gc[3].r, d.g = gc[3].g, d.b = gc[3].b, d.a = gc[3].a;
        g_use_grad = false;
        if (g_alpha < 1) a.a = (uint8_t)(a.a * g_alpha), b.a = (uint8_t)(b.a * g_alpha), cc.a = (uint8_t)(cc.a * g_alpha), d.a = (uint8_t)(d.a * g_alpha);
    }
    /* The rounded-edge distance only matters near the rim. On the TV's GPU running it over a whole
     * banner costs several ms, so a large shape is drawn as a plain centre (or none, for an outline)
     * and four rim strips that keep the edge math. t: the inset past which the shape is flat. */
    float t = stroke > 0 ? MAX(rad, stroke + 1.5f) : stroke < 0 ? MAX(rad, -stroke * 0.5f) : rad + 1;
    if (!(rad > 0 || stroke != 0) || hw - t < 32 || hh - t < 32) {
        emit(&a, &b, &cc, &d);
        return;
    }
    Vtx c4[4] = {a, b, cc, d};
    float W = X1 - X0, H = Y1 - Y0;
    /* a 9-patch, so neighbouring cells share their corners (no T-junction cracks) */
    float fx[4] = {0, (x + t - X0) / W, (x + w - t - X0) / W, 1}, fy[4] = {0, (y + t - Y0) / H, (y + h - t - Y0) / H, 1};
    for (int j = 0; j < 3; j++) /* the rim (edge shader) first, then the centre: two batches, not nine */
        for (int i = 0; i < 3; i++)
            if (i != 1 || j != 1) sub_quad(c4, fx[i], fy[j], fx[i + 1], fy[j + 1], false);
    if (stroke <= 0) sub_quad(c4, fx[1], fy[1], fx[2], fy[2], true); /* an outline has nothing inside */
}

void gfx_gradient(float x, float y, float w, float h, Color from, Color to, bool vertical) {
    if (w <= 0 || h <= 0) return;
    use_tex(g_white);
    g_grad[0] = from;
    g_grad[1] = vertical ? from : to;
    g_grad[2] = to;
    g_grad[3] = vertical ? to : from;
    g_use_grad = true;
    quad(x, y, w, h, 0, 0, 1, 1, from, 0, 0, 0);
}

/* A glow this soft changes slowly everywhere, and covers most of the screen: worked out once into a small
   texture, it draws like an image instead of running the edge shader over every pixel (on the TV's GPU
   three of them per frame halved the frame rate). Their sizes are fixed, so a few slots are enough. */
#define GLOW_MIN_SOFT 150.0f
#define GLOW_SLOTS 12
#define GLOW_TEXELS_PER_SOFT 16.0f
static struct {
    int w, h, radius, soft;
    Tex tex;
    unsigned used;
} g_glows[GLOW_SLOTS];
static unsigned g_glow_clock;

/* The shader's shadow: alpha = clamp(0.5 - d / soft) at distance d from the rounded rect. */
static const Tex *glow_tex(float w, float h, float radius, float soft) {
    int iw = (int)lroundf(w), ih = (int)lroundf(h), ir = (int)lroundf(radius), is = (int)lroundf(soft);
    int slot = 0;
    for (int i = 0; i < GLOW_SLOTS; i++) {
        if (g_glows[i].tex.id && g_glows[i].w == iw && g_glows[i].h == ih && g_glows[i].radius == ir && g_glows[i].soft == is) {
            g_glows[i].used = ++g_glow_clock;
            return &g_glows[i].tex;
        }
        if (!g_glows[i].tex.id || (g_glows[slot].tex.id && g_glows[i].used < g_glows[slot].used)) slot = i;
    }
    float step = soft / GLOW_TEXELS_PER_SOFT, full_w = w + 2 * soft, full_h = h + 2 * soft;
    int tw = MAX(2, (int)ceilf(full_w / step)), th = MAX(2, (int)ceilf(full_h / step));
    uint8_t *pixels = malloc((size_t)tw * (size_t)th);
    if (!pixels) return NULL;
    float hw = w * 0.5f, hh = h * 0.5f, r = MAX(radius, 1);
    for (int j = 0; j < th; j++) {
        float py = -full_h * 0.5f + (j + 0.5f) * full_h / th;
        for (int i = 0; i < tw; i++) {
            float px = -full_w * 0.5f + (i + 0.5f) * full_w / tw;
            float qx = fabsf(px) - hw + r, qy = fabsf(py) - hh + r;
            float d = hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - r;
            float a = fminf(fmaxf(0.5f - d / soft, 0), 1);
            pixels[(size_t)j * (size_t)tw + (size_t)i] = (uint8_t)(a * 255 + 0.5f);
        }
    }
    gfx_tex_destroy(&g_glows[slot].tex);
    g_glows[slot].tex = gfx_tex_create(tw, th, true, pixels);
    free(pixels);
    g_glows[slot].w = iw, g_glows[slot].h = ih, g_glows[slot].radius = ir, g_glows[slot].soft = is;
    g_glows[slot].used = ++g_glow_clock;
    return &g_glows[slot].tex;
}

void gfx_shadow(float x, float y, float w, float h, float radius, float soft, Color c) {
    if (c.a == 0) return;
    const Tex *glow = soft >= GLOW_MIN_SOFT ? glow_tex(w, h, radius, soft) : NULL;
    if (glow && glow->id) {
        use_tex(glow->id);
        quad(x - soft, y - soft, w + 2 * soft, h + 2 * soft, 0, 0, 1, 1, c, 0, 1.0f, 0);
        return;
    }
    use_tex(g_white);
    quad(x, y, w, h, 0, 0, 1, 1, c, MAX(radius, 1), 0, -soft);
}

void gfx_rect(float x, float y, float w, float h, Color c) {
    if (c.a == 0 || w <= 0 || h <= 0) return;
    use_tex(g_white);
    quad(x, y, w, h, 0, 0, 1, 1, c, 0, 0, 0);
}

#define MODE_TRIANGLE 4.0f

/* An anti-aliased triangle: grown by a pixel, each corner carrying its distance to the three edges,
   which the shader turns into coverage. */
void gfx_tri(float x0, float y0, float x1, float y1, float x2, float y2, Color c) {
    if (c.a == 0) return;
    use_tex(g_white);
    if (g_alpha < 1) c.a = (uint8_t)(c.a * g_alpha);
    if (g_sx != 1.0f) {
        x0 = g_cx + (x0 - g_cx) * g_sx, y0 = g_cy + (y0 - g_cy) * g_sx;
        x1 = g_cx + (x1 - g_cx) * g_sx, y1 = g_cy + (y1 - g_cy) * g_sx;
        x2 = g_cx + (x2 - g_cx) * g_sx, y2 = g_cy + (y2 - g_cy) * g_sx;
    }
    float px[3] = {x0, x1, x2}, py[3] = {y0, y1, y2};
    float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (fabsf(area) < 1e-3f) return;
    float side = area > 0 ? 1.0f : -1.0f;
    /* edge i runs from corner i to i+1; (nx, ny, d): inward unit normal, distance = n.p - d */
    float nx[3], ny[3], d[3];
    float px_per_unit = g_fb_h > 0 ? (float)g_fb_h / UI_H : 1;
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        float ex = px[j] - px[i], ey = py[j] - py[i], length = sqrtf(ex * ex + ey * ey);
        if (length <= 0) return;
        nx[i] = -ey / length * side, ny[i] = ex / length * side;
        d[i] = nx[i] * px[i] + ny[i] * py[i];
    }
    /* the grown triangle: where each pair of edges, moved out by a pixel, meet */
    float grow = 1.0f / px_per_unit, gx[3], gy[3];
    for (int k = 0; k < 3; k++) {
        int a = (k + 2) % 3, b = k; /* the edges meeting at corner k */
        float da = d[a] - grow, db = d[b] - grow, det = nx[a] * ny[b] - ny[a] * nx[b];
        if (fabsf(det) < 1e-6f) { gx[k] = px[k], gy[k] = py[k]; continue; }
        gx[k] = (da * ny[b] - db * ny[a]) / det, gy[k] = (nx[a] * db - nx[b] * da) / det;
    }
    if (g_nvtx + 3 > MAX_VTX) gfx_flush();
    Vtx corner = {0, 0, 0.5f, 0.5f, c.r, c.g, c.b, c.a, 0, 0, 0, 0, 0, MODE_TRIANGLE, 0};
    use_prog(P_FULL);
    if (g_nvtx + 3 > MAX_VTX) gfx_flush();
    Vtx *o = &g_vtx[g_nvtx];
    for (int k = 0; k < 3; k++) {
        o[k] = corner;
        o[k].x = gx[k], o[k].y = gy[k];
        o[k].hw = (nx[0] * gx[k] + ny[0] * gy[k] - d[0]) * px_per_unit;
        o[k].hh = (nx[1] * gx[k] + ny[1] * gy[k] - d[1]) * px_per_unit;
        o[k].rad = (nx[2] * gx[k] + ny[2] * gy[k] - d[2]) * px_per_unit;
    }
    g_nvtx += 3;
}

/* A line with round ends: a quad turned along it, whose local coordinates run along and across the
   line, so the rounded-rect edge in the shader draws a smooth capsule. */
void gfx_line(float x0, float y0, float x1, float y1, float width, Color c) {
    if (c.a == 0 || width <= 0) return;
    use_tex(g_white);
    if (g_alpha < 1) c.a = (uint8_t)(c.a * g_alpha);
    if (g_sx != 1.0f) {
        x0 = g_cx + (x0 - g_cx) * g_sx, y0 = g_cy + (y0 - g_cy) * g_sx;
        x1 = g_cx + (x1 - g_cx) * g_sx, y1 = g_cy + (y1 - g_cy) * g_sx;
        width *= g_sx;
    }
    float dx = x1 - x0, dy = y1 - y0, length = sqrtf(dx * dx + dy * dy);
    if (length <= 0) return;
    float ux = dx / length, uy = dy / length; /* along */
    float vx = -uy, vy = ux;                  /* across */
    float half_w = width * 0.5f, half_l = length * 0.5f + half_w, pad = 1.0f;
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    float along[4] = {-1, 1, 1, -1}, across[4] = {-1, -1, 1, 1};
    Vtx v[4];
    for (int i = 0; i < 4; i++) {
        float la = along[i] * (half_l + pad), lc = across[i] * (half_w + pad);
        v[i] = (Vtx){cx + ux * la + vx * lc, cy + uy * la + vy * lc, 0.5f, 0.5f, c.r, c.g, c.b, c.a, la, lc, half_l, half_w,
                     half_w, 0, 0};
    }
    emit(&v[0], &v[1], &v[2], &v[3]);
}

#define MODE_ARC 5.0f

void gfx_arc(float cx, float cy, float radius, float from, float sweep, float width, Color c) {
    if (c.a == 0 || width <= 0 || radius <= 0) return;
    use_tex(g_white);
    if (g_alpha < 1) c.a = (uint8_t)(c.a * g_alpha);
    if (g_sx != 1.0f) {
        cx = g_cx + (cx - g_cx) * g_sx, cy = g_cy + (cy - g_cy) * g_sx;
        radius *= g_sx, width *= g_sx;
    }
    float half_sweep = fminf(fabsf(sweep), 6.2831853f) * 0.5f, middle = from + (sweep < 0 ? -half_sweep : half_sweep);
    float e = radius + width * 0.5f + 1.0f;
    float lx[4] = {-e, e, e, -e}, ly[4] = {-e, -e, e, e};
    Vtx v[4];
    for (int i = 0; i < 4; i++)
        v[i] = (Vtx){cx + lx[i], cy + ly[i], 0.5f, 0.5f, c.r, c.g, c.b, c.a, lx[i], ly[i], radius, width * 0.5f, middle, MODE_ARC,
                     half_sweep};
    emit(&v[0], &v[1], &v[2], &v[3]);
}

void gfx_rrect(float x, float y, float w, float h, float r, Color c) {
    if (c.a == 0 || w <= 0 || h <= 0) return;
    use_tex(g_white);
    quad(x, y, w, h, 0, 0, 1, 1, c, MIN(r, MIN(w, h) * 0.5f), 0, 0);
}

void gfx_frost_rrect(float x, float y, float w, float h, float r, Color top, Color bottom) {
    if (top.a == 0 || w <= 0 || h <= 0) return;
    use_tex(g_white);
    g_grad[0] = top;
    g_grad[1] = top;
    g_grad[2] = bottom;
    g_grad[3] = bottom;
    g_use_grad = true;
    quad(x, y, w, h, 0, 0, 1, 1, top, MIN(r, MIN(w, h) * 0.5f), 3.0f, 0);
}

void gfx_rrect_hgradient(float x, float y, float w, float h, float r, Color left, Color right) {
    if (w <= 0 || h <= 0) return;
    use_tex(g_white);
    g_grad[0] = left, g_grad[1] = right, g_grad[2] = right, g_grad[3] = left;
    g_use_grad = true;
    quad(x, y, w, h, 0, 0, 1, 1, left, MIN(r, MIN(w, h) * 0.5f), 0, 0);
}

void gfx_rrect_stroke(float x, float y, float w, float h, float r, float s, Color c) {
    if (c.a == 0 || w <= 0 || h <= 0) return;
    use_tex(g_white);
    quad(x, y, w, h, 0, 0, 1, 1, c, MIN(r, MIN(w, h) * 0.5f), 0, s);
}

void gfx_image(const Tex *t, float sx, float sy, float sw, float sh, float x, float y, float w, float h, Color c,
               float radius) {
    if (!t || !t->id || w <= 0 || h <= 0) return;
    use_tex(t->id);
    quad(x, y, w, h, sx / t->w, sy / t->h, (sx + sw) / t->w, (sy + sh) / t->h, c, radius,
         t->alpha_only ? 1.0f : 2.0f, 0);
}

Tex gfx_tex_create(int w, int h, bool alpha_only, const void *pixels) {
    Tex t = {0, w, h, alpha_only, false, {0, 0, 0}};
    gfx_flush();
    p_glGenTextures(1, &t.id);
    p_glBindTexture(GL_TEXTURE_2D, t.id);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLenum fmt = alpha_only ? GL_ALPHA : GL_RGBA;
    p_glTexImage2D(GL_TEXTURE_2D, 0, (GLint)fmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, pixels);
    p_glBindTexture(GL_TEXTURE_2D, g_cur_tex);
    return t;
}

void gfx_tex_update(Tex *t, int x, int y, int w, int h, const void *pixels) {
    gfx_flush();
    p_glBindTexture(GL_TEXTURE_2D, t->id);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    GLenum fmt = t->alpha_only ? GL_ALPHA : GL_RGBA;
    p_glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, fmt, GL_UNSIGNED_BYTE, pixels);
    p_glBindTexture(GL_TEXTURE_2D, g_cur_tex);
}

void gfx_tex_destroy(Tex *t) {
    if (!t->id) return;
    gfx_flush();
    if (g_cur_tex == t->id) g_cur_tex = 0;
    p_glDeleteTextures(1, &t->id);
    t->id = 0;
}

bool gfx_screenshot(const char *path, int w, int h) {
    unsigned char *px = malloc((size_t)w * h * 4);
    p_glPixelStorei(GL_PACK_ALIGNMENT, 1);
    p_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(px);
        return false;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    unsigned char *row = malloc((size_t)w * 3);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) memcpy(row + x * 3, px + ((size_t)y * w + x) * 4, 3);
        fwrite(row, 3, (size_t)w, f);
    }
    free(row);
    free(px);
    fclose(f);
    return true;
}

/* ---- video decoded in software: NV12 planes drawn with a limited range YUV shader */

static const char *VS_VIDEO =
    "attribute vec2 a_pos; attribute vec2 a_uv; uniform vec2 u_view; uniform vec2 u_line;\n"
    "varying vec2 v_uv; varying vec2 v_above; varying vec2 v_below;\n"
    "void main() {\n"
    "  v_uv = a_uv; v_above = a_uv - u_line; v_below = a_uv + u_line;\n"
    "  gl_Position = vec4(a_pos.x / u_view.x * 2.0 - 1.0, 1.0 - a_pos.y / u_view.y * 2.0, 0.0, 1.0);\n"
    "}\n";
static const char *FS_VIDEO =
    "precision mediump float; varying vec2 v_uv; uniform sampler2D u_tex; uniform sampler2D u_chroma;\n"
    "uniform vec4 u_colours; /* red from Cr, green from Cb and Cr, blue from Cb */\n"
    "varying vec2 v_above; varying vec2 v_below; uniform float u_blend; /* 1: interlaced */\n"
    "void main() {\n"
    "  float y = texture2D(u_tex, v_uv).r;\n"
    "  if (u_blend > 0.5) y = 0.5 * y + 0.25 * (texture2D(u_tex, v_above).r + texture2D(u_tex, v_below).r);\n"
    "  y = (y - 0.0627) * 1.1644;\n"
    "  vec2 c = texture2D(u_chroma, v_uv).ra - 0.5;\n"
    "  gl_FragColor = vec4(y + u_colours.x * c.y, y - u_colours.y * c.x - u_colours.z * c.y, y + u_colours.w * c.x, 1.0);\n"
    "}\n";
static GLuint g_video_prog, g_video_tex[2];
static bool g_video_prog_failed;
static int g_video_w, g_video_h;

static void upload_plane(GLuint texture, GLenum format, int w, int h, const uint8_t *pixels, bool resized) {
    p_glBindTexture(GL_TEXTURE_2D, texture);
    if (resized) p_glTexImage2D(GL_TEXTURE_2D, 0, (GLint)format, w, h, 0, format, GL_UNSIGNED_BYTE, pixels);
    else p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, format, GL_UNSIGNED_BYTE, pixels);
}

static void draw_video_quad(GLuint program, bool sd_colours, float line_height, float x, float y, float dw, float dh) {
    Vtx quad[6] = {{.x = x, .y = y, .u = 0, .v = 0},           {.x = x + dw, .y = y, .u = 1, .v = 0},
                   {.x = x, .y = y + dh, .u = 0, .v = 1},      {.x = x + dw, .y = y, .u = 1, .v = 0},
                   {.x = x + dw, .y = y + dh, .u = 1, .v = 1}, {.x = x, .y = y + dh, .u = 0, .v = 1}};
    p_glUseProgram(program);
    GLint colours = p_glGetUniformLocation(program, "u_colours");
    if (sd_colours) p_glUniform4f(colours, 1.5960f, 0.3918f, 0.8130f, 2.0172f); /* BT.601 */
    else p_glUniform4f(colours, 1.7927f, 0.2132f, 0.5329f, 2.1124f);            /* BT.709 */
    p_glUniform2f(p_glGetUniformLocation(program, "u_line"), 0, line_height);
    p_glUniform1f(p_glGetUniformLocation(program, "u_blend"), line_height > 0 ? 1 : 0);
    p_glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STREAM_DRAW);
    p_glDrawArrays(GL_TRIANGLES, 0, 6);
    p_glUseProgram(g_progs[g_cur_prog]);
    p_glBindTexture(GL_TEXTURE_2D, g_cur_tex);
}

void gfx_video_nv12(const uint8_t *luma, const uint8_t *chroma, int w, int h, bool sd_colours, bool interlaced, float x,
                    float y, float dw, float dh) {
    gfx_flush();
    if (g_video_prog_failed) return;
    if (!g_video_prog) {
        g_video_prog = link_program(VS_VIDEO, FS_VIDEO);
        if (!g_video_prog) {
            g_video_prog_failed = true; /* logged by link_program(); not retried every frame */
            p_glUseProgram(g_progs[g_cur_prog]);
            return;
        }
        p_glUniform1i(p_glGetUniformLocation(g_video_prog, "u_chroma"), 1);
        p_glGenTextures(2, g_video_tex);
        for (int i = 0; i < 2; i++) {
            p_glBindTexture(GL_TEXTURE_2D, g_video_tex[i]);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    if (luma) { /* NULL: the same picture again, no upload */
        bool resized = w != g_video_w || h != g_video_h;
        p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        p_glActiveTexture(GL_TEXTURE1);
        upload_plane(g_video_tex[1], GL_LUMINANCE_ALPHA, w / 2, h / 2, chroma, resized);
        p_glActiveTexture(GL_TEXTURE0);
        upload_plane(g_video_tex[0], GL_LUMINANCE, w, h, luma, resized);
        g_video_w = w, g_video_h = h;
    } else {
        p_glActiveTexture(GL_TEXTURE1);
        p_glBindTexture(GL_TEXTURE_2D, g_video_tex[1]);
        p_glActiveTexture(GL_TEXTURE0);
        p_glBindTexture(GL_TEXTURE_2D, g_video_tex[0]);
    }
    draw_video_quad(g_video_prog, sd_colours, interlaced ? 1.0f / h : 0, x, y, dw, dh);
}

/* ---- pictures in GPU memory, drawn without a copy

   The decoder writes NV12 into a dma-buf; each frame's two planes are imported as EGL images (luma
   as R8, chroma as GR88: U in red, V in green) and bound as textures, once per frame. EGL is reached
   through the library SDL already loaded, so nothing links against it. */

typedef void *EGLDisplay;
typedef void *EGLImage;
typedef int32_t EGLint;
#define EGL_NONE_ 0x3038
#define EGL_EXTENSIONS_ 0x3055
#define EGL_WIDTH_ 0x3057
#define EGL_HEIGHT_ 0x3056
#define EGL_LINUX_DMA_BUF_EXT_ 0x3270
#define EGL_LINUX_DRM_FOURCC_EXT_ 0x3271
#define EGL_DMA_BUF_PLANE0_FD_EXT_ 0x3272
#define EGL_DMA_BUF_PLANE0_OFFSET_EXT_ 0x3273
#define EGL_DMA_BUF_PLANE0_PITCH_EXT_ 0x3274
#define FOURCC(a, b, c, d) ((EGLint)((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24)))
#define DRM_FORMAT_R8_ FOURCC('R', '8', ' ', ' ')
#define DRM_FORMAT_GR88_ FOURCC('G', 'R', '8', '8')
#define GL_NO_ERROR_ 0

static const char *FS_VIDEO_RG =
    "precision mediump float; varying vec2 v_uv; uniform sampler2D u_tex; uniform sampler2D u_chroma;\n"
    "uniform vec4 u_colours; /* red from Cr, green from Cb and Cr, blue from Cb */\n"
    "varying vec2 v_above; varying vec2 v_below; uniform float u_blend; /* 1: interlaced */\n"
    "void main() {\n"
    "  float y = texture2D(u_tex, v_uv).r;\n"
    "  if (u_blend > 0.5) y = 0.5 * y + 0.25 * (texture2D(u_tex, v_above).r + texture2D(u_tex, v_below).r);\n"
    "  y = (y - 0.0627) * 1.1644;\n"
    "  vec2 c = texture2D(u_chroma, v_uv).rg - 0.5;\n"
    "  gl_FragColor = vec4(y + u_colours.x * c.y, y - u_colours.y * c.x - u_colours.z * c.y, y + u_colours.w * c.x, 1.0);\n"
    "}\n";

static struct {
    int tried; /* 0 not yet, 1 works, -1 doesn't */
    EGLDisplay display;
    EGLDisplay (*get_current_display)(void);
    const char *(*query_string)(EGLDisplay, EGLint);
    EGLImage (*create_image)(EGLDisplay, void *, unsigned, void *, const EGLint *);
    unsigned (*destroy_image)(EGLDisplay, EGLImage);
    void(GL_APIENTRY *image_target_texture)(GLenum, void *);
    GLenum(GL_APIENTRY *get_error)(void);
    GLuint program;
} g_import;

typedef struct {
    int fd;
    size_t offset;
    int w, h;
    EGLImage images[2];
    GLuint textures[2];
} ImportedFrame;

#define MAX_IMPORTED_FRAMES 16
static ImportedFrame g_imported[MAX_IMPORTED_FRAMES];
static int g_imported_count;
static bool g_import_failed; /* for this playback (until gfx_video_forget) */

static EGLImage import_plane(int fd, size_t offset, EGLint fourcc, int w, int h, int pitch) {
    const EGLint attributes[] = {EGL_WIDTH_, w, EGL_HEIGHT_, h, EGL_LINUX_DRM_FOURCC_EXT_, fourcc,
                                 EGL_DMA_BUF_PLANE0_FD_EXT_, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT_, (EGLint)offset,
                                 EGL_DMA_BUF_PLANE0_PITCH_EXT_, pitch, EGL_NONE_};
    return g_import.create_image(g_import.display, NULL, EGL_LINUX_DMA_BUF_EXT_, NULL, attributes);
}

static void forget_frame(ImportedFrame *frame) {
    p_glDeleteTextures(2, frame->textures);
    for (int i = 0; i < 2; i++)
        if (frame->images[i]) g_import.destroy_image(g_import.display, frame->images[i]);
    memset(frame, 0, sizeof *frame);
}

/* A frame's planes as textures; false when the GPU won't take them. */
static bool import_frame(ImportedFrame *frame, int fd, size_t luma_offset, size_t chroma_offset, int w, int h) {
    memset(frame, 0, sizeof *frame);
    frame->fd = fd, frame->offset = luma_offset, frame->w = w, frame->h = h;
    frame->images[0] = import_plane(fd, luma_offset, DRM_FORMAT_R8_, w, h, w);
    frame->images[1] = import_plane(fd, chroma_offset, DRM_FORMAT_GR88_, w / 2, h / 2, w);
    if (!frame->images[0] || !frame->images[1]) {
        forget_frame(frame);
        return false;
    }
    p_glGenTextures(2, frame->textures);
    /* errors left from earlier calls; bounded, as a lost context reports one forever */
    for (int i = 0; i < 16 && g_import.get_error() != GL_NO_ERROR_; i++) {}
    for (int i = 0; i < 2; i++) {
        p_glBindTexture(GL_TEXTURE_2D, frame->textures[i]);
        g_import.image_target_texture(GL_TEXTURE_2D, frame->images[i]);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    bool bound = g_import.get_error() == GL_NO_ERROR_;
    p_glBindTexture(GL_TEXTURE_2D, g_cur_tex);
    if (!bound) forget_frame(frame);
    return bound;
}

static bool load_import(void) {
    g_import.get_current_display = (EGLDisplay(*)(void))dlsym(RTLD_DEFAULT, "eglGetCurrentDisplay");
    g_import.query_string = (const char *(*)(EGLDisplay, EGLint))dlsym(RTLD_DEFAULT, "eglQueryString");
    g_import.create_image = (EGLImage(*)(EGLDisplay, void *, unsigned, void *, const EGLint *))SDL_GL_GetProcAddress("eglCreateImageKHR");
    g_import.destroy_image = (unsigned (*)(EGLDisplay, EGLImage))SDL_GL_GetProcAddress("eglDestroyImageKHR");
    g_import.image_target_texture = (void(GL_APIENTRY *)(GLenum, void *))SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES");
    g_import.get_error = (GLenum(GL_APIENTRY *)(void))SDL_GL_GetProcAddress("glGetError");
    if (!g_import.get_current_display || !g_import.query_string || !g_import.create_image || !g_import.destroy_image ||
        !g_import.image_target_texture || !g_import.get_error)
        return false;
    g_import.display = g_import.get_current_display();
    const char *extensions = g_import.display ? g_import.query_string(g_import.display, EGL_EXTENSIONS_) : NULL;
    return extensions && strstr(extensions, "EGL_EXT_image_dma_buf_import");
}

/* A small dma-buf from the heap the player uses, imported as a real frame would be. */
static bool probe_import(void) {
    VideoFrameLayout layout = video_frame_layout(64, 32, 1);
    int fd = gpu_memory_allocate(layout.total_bytes);
    if (fd < 0) return false;
    ImportedFrame frame;
    bool works = import_frame(&frame, fd, 0, layout.chroma_offset, 64, 32);
    if (works) forget_frame(&frame);
    close(fd);
    return works;
}

bool gfx_video_import_supported(void) {
    if (!g_import.tried) {
        g_import.tried = load_import() && probe_import() ? 1 : -1;
        if (g_import.tried > 0) {
            g_import.program = link_program(VS_VIDEO, FS_VIDEO_RG);
            if (!g_import.program) g_import.tried = -1;
            else p_glUniform1i(p_glGetUniformLocation(g_import.program, "u_chroma"), 1);
            p_glUseProgram(g_progs[g_cur_prog]);
        }
        LOGI("gfx", "pictures in GPU memory: %s", g_import.tried > 0 ? "drawn without a copy" : "not supported, copied");
    }
    return g_import.tried > 0;
}

bool gfx_video_nv12_buffer(int fd, size_t luma_offset, size_t chroma_offset, int w, int h, bool sd_colours, bool interlaced,
                           float x, float y, float dw, float dh) {
    if (g_import_failed || !gfx_video_import_supported()) return false;
    ImportedFrame *frame = NULL;
    for (int i = 0; i < g_imported_count && !frame; i++)
        if (g_imported[i].fd == fd && g_imported[i].offset == luma_offset && g_imported[i].w == w && g_imported[i].h == h)
            frame = &g_imported[i];
    if (!frame) {
        if (g_imported_count == MAX_IMPORTED_FRAMES) {
            for (int i = 0; i < g_imported_count; i++) forget_frame(&g_imported[i]);
            g_imported_count = 0;
        }
        frame = &g_imported[g_imported_count];
        if (!import_frame(frame, fd, luma_offset, chroma_offset, w, h)) {
            /* not retried for this playback: each try costs two driver calls */
            LOGI("gfx", "a %dx%d picture in GPU memory couldn't be imported: copied from here on", w, h);
            g_import_failed = true;
            return false;
        }
        g_imported_count++;
    }
    gfx_flush();
    p_glActiveTexture(GL_TEXTURE1);
    p_glBindTexture(GL_TEXTURE_2D, frame->textures[1]);
    p_glActiveTexture(GL_TEXTURE0);
    p_glBindTexture(GL_TEXTURE_2D, frame->textures[0]);
    draw_video_quad(g_import.program, sd_colours, interlaced ? 1.0f / h : 0, x, y, dw, dh);
    return true;
}

void gfx_video_forget(void) {
    for (int i = 0; i < g_imported_count; i++) forget_frame(&g_imported[i]);
    g_imported_count = 0;
    g_import_failed = false;
}
