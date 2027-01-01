#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <fcntl.h>
#include <libgen.h>
#include <malloc.h>
#include <pthread.h>
#include <sys/stat.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

#include "../third_party/cJSON.h"
#include "app.h"
#include "core/util.h"
#include "platform.h"
#include "ui/font.h"
#include "ui/gfx.h"
#include "ui/keys.h"

#define TAG "main"
#define APP_ID "com.dasun.outplay"
#ifdef OUTPLAY_WEBOS
#define SYSTEM_FONT_DIR "/usr/share/fonts"
#else
#define SYSTEM_FONT_DIR NULL
#endif

static Uint32 g_wake_event, g_control_event;

/* Test control pipe: lines written to <data dir>/ctl ("key ok", "key right") act as remote keys,
   so a test run can drive the app over SSH. */
static void *control_thread(void *arg) {
    const char *path = arg;
    unlink(path);
    if (mkfifo(path, 0600) != 0) return NULL;
    for (;;) {
        FILE *pipe_in = fopen(path, "r");
        if (!pipe_in) return NULL;
        char line[128];
        while (fgets(line, sizeof line, pipe_in)) {
            line[strcspn(line, "\r\n")] = 0;
            SDL_Event e = {0};
            e.type = g_control_event;
            e.user.data1 = strdup(line);
            SDL_PushEvent(&e);
        }
        fclose(pipe_in);
    }
    return NULL;
}

static bool g_left_for_another_app;
static char *g_screenshot_path; /* "shot <path>": saved after the next frame */

static void control_command(const char *command) {
    char path[256];
    if (sscanf(command, "shot %255s", path) == 1) {
        if (!str_starts(path, "/tmp/") || strstr(path, "..")) { /* the test pipe must not write anywhere else */
            LOGI(TAG, "shot: only under /tmp");
            return;
        }
        str_set(&g_screenshot_path, path);
        app_mark_dirty();
        return;
    }
    float x, y;
    if (sscanf(command, "click %f %f", &x, &y) == 2) { /* a pointer click in UI coordinates */
        app_pointer(x, y, false);
        app_pointer(x, y, true);
        return;
    }
    if (sscanf(command, "move %f %f", &x, &y) == 2) { /* the pointer moving, no click */
        app_pointer(x, y, false);
        return;
    }
    if (strncmp(command, "text ", 5) == 0) { /* typing into a form field */
        app_text(command + 5);
        return;
    }
    static const struct {
        const char *name;
        Key key;
    } KEY_NAMES[] = {{"up", K_UP}, {"down", K_DOWN}, {"left", K_LEFT}, {"right", K_RIGHT}, {"ok", K_OK},
                     {"back", K_BACK}, {"backspace", K_BACKSPACE}, {"info", K_INFO}, {"play", K_PLAY}, {"pause", K_PAUSE}, {"red", K_RED}, {"green", K_GREEN}, {"yellow", K_YELLOW}, {"blue", K_BLUE},
                     {"chup", K_CH_UP}, {"chdown", K_CH_DOWN}, {"1", K_1}, {"2", K_2}, {"0", K_0}};
    char name[32] = "";
    if (sscanf(command, "key %31s", name) != 1) return;
    for (size_t i = 0; i < ARRAY_LEN(KEY_NAMES); i++)
        if (strcmp(name, KEY_NAMES[i].name) == 0) app_key(&(KeyPress){.key = KEY_NAMES[i].key});
}

static void wake(void) {
    SDL_Event e = {0};
    e.type = g_wake_event;
    SDL_PushEvent(&e);
}

static char *exe_dir(void) {
    char buf[1024];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return strdup(".");
    buf[n] = 0;
    return strdup(dirname(buf));
}

static bool writable_dir(const char *d) {
    if (!d || !*d || !mkdirs(d)) return false;
    char *probe = str_printf("%s/.w", d);
    bool ok = file_write_atomic(probe, "1", 1);
    unlink(probe);
    free(probe);
    return ok;
}

static char *pick_data_dir(const char *exe) {
    char *candidates[4] = {0};
    platform_data_dirs(exe, candidates, 4);
    char *chosen = NULL;
    for (int i = 0; i < 4; i++) {
        if (!chosen && writable_dir(candidates[i])) chosen = candidates[i];
        else free(candidates[i]);
    }
    return chosen ? chosen : strdup("/tmp/outplay");
}

/* webOS passes launch parameters as JSON in argv[1]: {"target":"<path or URL>"} plays it straight
   away; without one the browser opens. OUTPLAY_TARGET overrides both (simulator, tests). A test run
   can also pass "audio":"software"|"none". */
static char *launch_target(int argc, char **argv) {
    const char *env = getenv("OUTPLAY_TARGET");
    if (env && *env) return strdup(env);
    if (argc > 1) {
        cJSON *params = cJSON_Parse(argv[1]);
        const cJSON *audio_mode = cJSON_GetObjectItemCaseSensitive(params, "audio");
        if (cJSON_IsString(audio_mode)) setenv("OUTPLAY_AUDIO", audio_mode->valuestring, 1);
        const cJSON *target = cJSON_GetObjectItemCaseSensitive(params, "target");
        char *chosen = cJSON_IsString(target) && *target->valuestring ? strdup(target->valuestring) : NULL;
        cJSON_Delete(params);
        if (chosen) return chosen;
        if (argv[1][0] && argv[1][0] != '{') return strdup(argv[1]);
    }
    return NULL;
}

/* Crash report: signal, faulting and calling address, and the executable mappings, appended to the
   log so an address can be mapped back to a source line (build-tv/outplay keeps symbols). */
static int g_crash_fd = -1;

static void on_crash(int sig, siginfo_t *si, void *ctx) {
    unsigned long pc = 0, lr = 0;
#if defined(__arm__)
    const ucontext_t *uc = ctx;
    pc = uc->uc_mcontext.arm_pc, lr = uc->uc_mcontext.arm_lr;
#else
    (void)ctx;
#endif
    char line[256];
    int n = snprintf(line, sizeof line, "CRASH: signal %d, address %p, pc %#lx, lr %#lx\n", sig, si->si_addr, pc, lr);
    if (g_crash_fd >= 0 && n > 0) {
        if (write(g_crash_fd, line, (size_t)n) < 0) {}
        int maps = open("/proc/self/maps", O_RDONLY);
        char chunk[4096];
        ssize_t r;
        while (maps >= 0 && (r = read(maps, chunk, sizeof chunk)) > 0)
            if (write(g_crash_fd, chunk, (size_t)r) < 0) break;
        if (maps >= 0) close(maps);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_crash_handler(const char *log_path) {
    signal(SIGPIPE, SIG_IGN); /* a dropped connection must not kill the app */
    g_crash_fd = open(log_path, O_WRONLY | O_APPEND);
    struct sigaction sa = {0};
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    for (size_t i = 0; i < ARRAY_LEN(signals); i++) sigaction(signals[i], &sa, NULL);
}

static void handle(const SDL_Event *ev, SDL_Window *win) {
    KeyPress kp;
    if (ev->type == g_control_event) {
        LOGI(TAG, "control: %s", (char *)ev->user.data1);
        control_command(ev->user.data1);
        free(ev->user.data1);
    } else if (ev->type == SDL_QUIT) {
        app_key(&(KeyPress){.key = K_EXIT});
    } else if (key_from_event(ev, &kp)) {
        app_key(&kp);
    } else if (ev->type == SDL_MOUSEMOTION || ev->type == SDL_MOUSEBUTTONDOWN) {
        int window_w, window_h;
        SDL_GetWindowSize(win, &window_w, &window_h);
        int mouse_x = ev->type == SDL_MOUSEMOTION ? ev->motion.x : ev->button.x;
        int mouse_y = ev->type == SDL_MOUSEMOTION ? ev->motion.y : ev->button.y;
        bool click = ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_LEFT;
        if (ev->type == SDL_MOUSEMOTION || click)
            app_pointer((float)mouse_x * UI_W / window_w, (float)mouse_y * UI_H / window_h, click);
    } else if (ev->type == SDL_MOUSEWHEEL) {
        app_wheel(ev->wheel.y);
    } else if (ev->type == SDL_WINDOWEVENT) {
        app_mark_dirty();
    } else if (ev->type == SDL_APP_DIDENTERFOREGROUND) {
        platform_foreground(win);
        app_mark_dirty();
    } else if (ev->type == SDL_APP_WILLENTERBACKGROUND || ev->type == SDL_APP_DIDENTERBACKGROUND) {
        /* In the background Outplay would only hold the TV's decoder and memory: quit (the resume
           point is saved on the way out). */
        g_left_for_another_app = true;
        app_quit();
    }
}

int main(int argc, char **argv) {
    /* Each thread would get its own malloc arena; two keep RSS flat. */
    mallopt(M_ARENA_MAX, 2);
    char *exe = exe_dir();
    char *data = pick_data_dir(exe);
    char *log_path = str_printf("%s/outplay.log", data);
    log_open(log_path);
    install_crash_handler(log_path);
    char *target = launch_target(argc, argv);
    LOGI(TAG, "Outplay on %s, data dir %s, target %s", platform_name(), data, target ? target : "(browser)");

    platform_pre_init();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        LOGI(TAG, "SDL_Init: %s", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    SDL_Window *win = platform_create_window();
    if (!win) {
        LOGI(TAG, "window: %s", SDL_GetError());
        return 1;
    }
    SDL_GLContext gl = SDL_GL_CreateContext(win);
    if (!gl) {
        LOGI(TAG, "GL context: %s", SDL_GetError());
        return 1;
    }
    SDL_GL_MakeCurrent(win, gl);
    SDL_GL_SetSwapInterval(1);
    platform_foreground(win);

    char *assets = str_printf("%s/assets", exe);
    if (!gfx_init() || !font_init(assets, SYSTEM_FONT_DIR)) {
        LOGI(TAG, "graphics init failed (assets %s)", assets);
        return 1;
    }
    LOGI(TAG, "UI font: %s", font_ui_family());
    g_wake_event = SDL_RegisterEvents(2);
    g_control_event = g_wake_event + 1;
    char *control_path = str_printf("%s/ctl", data);
    pthread_t control;
    if (pthread_create(&control, NULL, control_thread, control_path) == 0) pthread_detach(control);

    const char *app_id = getenv("APPID");
    app_init(data, target, app_id && *app_id ? app_id : APP_ID, wake);

    int frames = 0;
    /* the frame rate while something moves, logged every 5 s */
    int64_t frames_since_ms = mono_ms(), last_swap_ms = 0, draw_total_ms = 0, swap_total_ms = 0, draw_worst_ms = 0;
    int64_t tick_total_ms = 0;
    while (!app_wants_quit()) {
        int64_t tick_start = mono_ms();
        int wait = app_tick();
        int64_t ticked = mono_ms() - tick_start;
        bool drew = app_needs_redraw();
        if (drew) {
            int fw, fh;
            SDL_GL_GetDrawableSize(win, &fw, &fh);
            if (!last_swap_ms) LOGI(TAG, "drawing at %dx%d", fw, fh);
            int64_t draw_start = mono_ms();
            app_draw(fw, fh);
            if (g_screenshot_path) {
                LOGI(TAG, "screenshot %s: %s", g_screenshot_path, gfx_screenshot(g_screenshot_path, fw, fh) ? "saved" : "failed");
                free(g_screenshot_path);
                g_screenshot_path = NULL;
            }
            int64_t drawn = mono_ms();
            SDL_GL_SwapWindow(win);
            int64_t swapped = mono_ms();
            if (draw_start - last_swap_ms > 200) /* it was idle: a new run of frames */
                frames = 0, frames_since_ms = draw_start, draw_total_ms = swap_total_ms = draw_worst_ms = tick_total_ms = 0;
            last_swap_ms = swapped;
            draw_total_ms += drawn - draw_start, swap_total_ms += swapped - drawn, tick_total_ms += ticked;
            draw_worst_ms = MAX(draw_worst_ms, swapped - draw_start), frames++;
            if (swapped - frames_since_ms >= 5000) {
                if (frames >= 50)
                    LOGI(TAG, "frames: %d in %lld ms; ticking %lld ms, drawing %lld ms and swapping %lld ms on average, %lld ms at worst",
                         frames, (long long)(swapped - frames_since_ms), (long long)(tick_total_ms / frames),
                         (long long)(draw_total_ms / frames), (long long)(swap_total_ms / frames), (long long)draw_worst_ms);
                frames = 0, frames_since_ms = swapped, draw_total_ms = swap_total_ms = draw_worst_ms = tick_total_ms = 0;
            }
        }
        platform_pump();
        SDL_Event ev;
        /* a frame due at once: the swap already waited for the screen, and SDL's wait sleeps in steps */
        bool got = wait <= 0 && drew ? SDL_PollEvent(&ev) : SDL_WaitEventTimeout(&ev, wait > 0 ? wait : 1);
        if (got) {
            handle(&ev, win);
            while (SDL_PollEvent(&ev)) handle(&ev, win);
        }
    }
    LOGI(TAG, "quitting");
    app_shutdown();
    if (!g_left_for_another_app) platform_go_home(); /* it would cover the app switched to */
    platform_pump();
    SDL_GL_DeleteContext(gl);
    SDL_DestroyWindow(win);
    SDL_Quit();
    free(assets), free(log_path), free(data), free(exe), free(target);
    fflush(NULL);
    _exit(0);
}
