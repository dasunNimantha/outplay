#define _GNU_SOURCE
#include "images.h"

#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../core/http.h"
#include "../library/picture.h"
#include "../library/vfs.h"
#include "../library/thumbnail.h"
#include "../core/util.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#include "../../third_party/stb_image.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ONLY_JPEG
#include "../../third_party/stb_image_write.h"
#pragma GCC diagnostic pop

#define TAG "images"
/* The largest place a picture is drawn is the details panel (~576x324) and posters (~300x450):
   600 px on the long side keeps them sharp; at most 48 textures stay resident (~65 MB worst case). */
#define MAX_W 600
#define MAX_H 600
/* A media server's covers are decoded at full size: 100 MB at most. */
#define MAX_COVER_PIXELS (25 * 1000 * 1000)
#define MAX_TEX 48
#define WORKERS 2
#define REVALIDATE_MS (7LL * 24 * 3600 * 1000)
/* The disk cache: a picture not shown for this long is deleted, and past the size limit the ones
   shown longest ago go first. "Shown" is the file's access time, set on each read (the modification
   time stays the download time, for revalidating). */
#define CACHE_KEEP_MS (30LL * 24 * 3600 * 1000)
#define CACHE_MAX_BYTES (200LL << 20)
#define CACHE_TARGET_BYTES (150LL << 20)
/* A queued picture not asked for again within this long has scrolled off screen: skipped. */
#define STALE_JOB_MS 3000

static void (*images_on_change)(void);

typedef struct Entry {
    char *url;
    ImageState state;
    Tex tex;
    int64_t last_used;
    /* decoded pixels waiting for upload */
    unsigned char *rgba;
    int w, h;
    bool queued;
    uint8_t tint[3];
} Entry;

typedef struct Job {
    char *url;
    bool prefetch;
    struct Job *next;
} Job;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static StrMap g_map; /* url -> Entry* */
static Job *g_hi, *g_lo; /* stacks: newest first (what's on screen now) */
static int g_ntex;
static Entry **g_ready; /* decoded, waiting for a texture upload (main thread drains it) */
static int g_nready, g_cap_ready;
static char *g_dir;

static char *disk_path(const char *url) { return str_printf("%s/%016llx", g_dir, (unsigned long long)fnv1a64(url)); }

/* Box-filter downscale to fit MAX_W x MAX_H. */
static unsigned char *fit(unsigned char *px, int w, int h, int *ow, int *oh) {
    float s = MIN((float)MAX_W / w, (float)MAX_H / h);
    if (s >= 1.0f) {
        *ow = w, *oh = h;
        return px;
    }
    int nw = MAX(1, (int)(w * s)), nh = MAX(1, (int)(h * s));
    unsigned char *out = malloc((size_t)nw * nh * 4);
    for (int y = 0; y < nh; y++) {
        int sy0 = y * h / nh, sy1 = MAX(sy0 + 1, (y + 1) * h / nh);
        for (int x = 0; x < nw; x++) {
            int sx0 = x * w / nw, sx1 = MAX(sx0 + 1, (x + 1) * w / nw);
            unsigned acc[4] = {0}, n = 0;
            for (int yy = sy0; yy < sy1; yy++)
                for (int xx = sx0; xx < sx1; xx++) {
                    const unsigned char *p = px + ((size_t)yy * w + xx) * 4;
                    /* premultiply while averaging so transparent pixels don't bleed colour */
                    acc[0] += p[0] * p[3], acc[1] += p[1] * p[3], acc[2] += p[2] * p[3], acc[3] += p[3];
                    n++;
                }
            unsigned char *o = out + ((size_t)y * nw + x) * 4;
            o[3] = (unsigned char)(acc[3] / n);
            for (int c = 0; c < 3; c++) o[c] = acc[3] ? (unsigned char)(acc[c] / acc[3]) : 0;
        }
    }
    stbi_image_free(px);
    *ow = nw, *oh = nh;
    return out;
}

static bool download(const char *url, const char *path) {
    Buf body = {0};
    HttpRequest request = {.timeout_ms = 15000, .max_bytes = 8 << 20};
    char error[128] = "";
    bool ok = http_fetch(url, &request, &body, error, sizeof error) && body.len > 0;
    if (ok) file_write_atomic(path, body.data, body.len);
    else LOGI(TAG, "%s: %s", url, error);
    buf_free(&body);
    return ok;
}

/* "frame:<path>|<mtime>|<size>": a still taken from the file itself (thumbnail.h), saved in the disk
   cache as a JPEG so each file is decoded once. One at a time, and not while a film plays: decoding
   shares the CPU and memory with playback. */
#define FRAME_PREFIX "frame:"
#define FRAME_W 480
#define FRAME_H 270

static pthread_mutex_t g_frame_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile bool g_frames_paused;

void images_pause_frames(bool paused) { g_frames_paused = paused; }

static bool make_frame(const char *source, const char *cache_path) {
    const char *spec = source + strlen(FRAME_PREFIX);
    /* "<path>|<mtime>|<size>", read from the end: a file name can hold a '|' too */
    const char *size_bar = strrchr(spec, '|');
    const char *mtime_bar = size_bar ? memrchr(spec, '|', (size_t)(size_bar - spec)) : NULL;
    char *file = mtime_bar ? xstrndup(spec, (size_t)(mtime_bar - spec)) : strdup(spec);
    pthread_mutex_lock(&g_frame_mu);
    int w = 0, h = 0;
    char error[96];
    int64_t started = mono_ms();
    /* a photo is scaled down from itself (big enough to fill the frame when cropped); a PDF shows its
       first page whole; anything else is a video's or a song's still */
    unsigned char *rgba = picture_is_pdf(file)     ? (w = FRAME_W, h = FRAME_H, pdf_thumbnail(file, FRAME_W, FRAME_H, error, sizeof error))
                          : picture_is_photo(file) ? picture_load(file, FRAME_W, FRAME_W, &w, &h, NULL, NULL, error, sizeof error)
                                                   : thumbnail_grab(file, FRAME_W, FRAME_H, &w, &h, error, sizeof error);
    /* written beside and renamed: a write cut short (the app killed) must not leave a broken still
       that is never made again */
    char *partial = str_printf("%s.part", cache_path);
    bool ok = rgba && stbi_write_jpg(partial, w, h, 4, rgba, 82) && rename(partial, cache_path) == 0;
    if (!ok) unlink(partial);
    free(partial);
    pthread_mutex_unlock(&g_frame_mu);
    if (!rgba) LOGI(TAG, "no still from %s: %s", file, error);
    else LOGI(TAG, "still from %s in %lld ms", file, (long long)(mono_ms() - started));
    free(rgba);
    free(file);
    return ok;
}

static void mark(const char *url, ImageState state) {
    pthread_mutex_lock(&g_mu);
    Entry *e = strmap_get(&g_map, url);
    if (e) {
        e->state = state;
        if (state == IMAGE_LOADING) e->queued = false; /* asked for again when it's next on screen */
    }
    pthread_mutex_unlock(&g_mu);
}

static bool still_wanted(const Job *j) {
    if (j->prefetch) return true;
    pthread_mutex_lock(&g_mu);
    Entry *e = strmap_get(&g_map, j->url);
    bool wanted = e && mono_ms() - e->last_used < STALE_JOB_MS;
    pthread_mutex_unlock(&g_mu);
    return wanted;
}

static void touch(const char *path) {
    struct timespec times[2] = {{.tv_nsec = UTIME_NOW}, {.tv_nsec = UTIME_OMIT}};
    utimensat(AT_FDCWD, path, times, 0);
}

static void process(Job *j) {
    if (!still_wanted(j)) { /* scrolled past: decoding it now would hold up what's on screen */
        mark(j->url, IMAGE_LOADING);
        return;
    }
    if (strncmp(j->url, FRAME_PREFIX, strlen(FRAME_PREFIX)) == 0) {
        if (g_frames_paused) { /* a film is playing: stills wait, posters don't */
            mark(j->url, IMAGE_LOADING);
            return;
        }
        char *cache = disk_path(j->url);
        if (!file_mtime_ms(cache) && !make_frame(j->url, cache)) {
            free(cache);
            pthread_mutex_lock(&g_mu);
            Entry *e = strmap_get(&g_map, j->url);
            if (e) e->state = IMAGE_FAILED;
            pthread_mutex_unlock(&g_mu);
            if (images_on_change) images_on_change();
            return;
        }
        free(cache);
    }
    /* local pictures (poster.jpg next to the files, on a drive or a share) are read where they are */
    bool remote = vfs_is_remote(j->url), local = j->url[0] == '/' || remote;
    char *path = local ? strdup(j->url) : disk_path(j->url);
    int64_t mt = remote ? 1 : file_mtime_ms(path); /* a share's is found out by reading it */
    if (local && !mt) {
        free(path);
        pthread_mutex_lock(&g_mu);
        Entry *e = strmap_get(&g_map, j->url);
        if (e) e->state = IMAGE_FAILED;
        pthread_mutex_unlock(&g_mu);
        if (images_on_change) images_on_change();
        return;
    }
    bool generated = strncmp(j->url, FRAME_PREFIX, strlen(FRAME_PREFIX)) == 0;
    if (!mt && !generated) {
        if (!download(j->url, path)) {
            free(path);
            if (!j->prefetch) {
                pthread_mutex_lock(&g_mu);
                Entry *e = strmap_get(&g_map, j->url);
                if (e) e->state = IMAGE_FAILED;
                pthread_mutex_unlock(&g_mu);
                if (images_on_change) images_on_change();
            }
            return;
        }
    } else if (!local && !generated && epoch_ms() - mt > REVALIDATE_MS) {
        download(j->url, path); /* stale-while-revalidate: refresh the disk copy */
    }
    if (j->prefetch) {
        free(path);
        return;
    }
    int w = 0, h = 0;
    unsigned char *px;
    if (local) { /* may be straight from a camera, too large to decode at full size */
        char error[128];
        px = picture_load(path, MAX_W, MAX_H, &w, &h, NULL, NULL, error, sizeof error);
    } else {
        size_t length = 0;
        char *bytes = file_read(path, &length);
        int channels;
        bool fits = bytes && stbi_info_from_memory((unsigned char *)bytes, (int)length, &w, &h, &channels) &&
                    (int64_t)w * h <= MAX_COVER_PIXELS;
        px = fits ? stbi_load_from_memory((unsigned char *)bytes, (int)length, &w, &h, &channels, 4) : NULL;
        free(bytes);
    }
    if (!local) {
        if (px) touch(path);
        else unlink(path); /* a broken cached copy is fetched or made again next time */
    }
    free(path);
    int ow = 0, oh = 0;
    unsigned char *scaled = px ? fit(px, w, h, &ow, &oh) : NULL;
    /* Dominant colour: average weighted by saturation, so colourful parts win over white/black. Outside
       the lock, which every frame's image_get takes. */
    uint8_t tint[3] = {0};
    bool tinted = false;
    if (scaled) {
        double wr = 0, wg = 0, wb = 0, wsum = 0;
        for (long i = 0; i < (long)ow * oh; i++) {
            const unsigned char *p = scaled + i * 4;
            if (p[3] < 128) continue;
            int mx = MAX(p[0], MAX(p[1], p[2])), mn = MIN(p[0], MIN(p[1], p[2]));
            double wgt = (mx - mn) / 255.0 + 0.02;
            wr += p[0] * wgt, wg += p[1] * wgt, wb += p[2] * wgt, wsum += wgt;
        }
        if (wsum > 0) tint[0] = (uint8_t)(wr / wsum), tint[1] = (uint8_t)(wg / wsum), tint[2] = (uint8_t)(wb / wsum), tinted = true;
    }
    pthread_mutex_lock(&g_mu);
    Entry *e = strmap_get(&g_map, j->url);
    if (e) {
        if (scaled) {
            if (tinted) memcpy(e->tint, tint, sizeof tint);
            e->rgba = scaled, e->w = ow, e->h = oh;
            if (g_nready == g_cap_ready) {
                g_cap_ready = g_cap_ready ? g_cap_ready * 2 : 64;
                g_ready = realloc(g_ready, sizeof *g_ready * (size_t)g_cap_ready);
            }
            g_ready[g_nready++] = e;
            scaled = NULL;
        } else {
            e->state = IMAGE_FAILED; /* e.g. SVG: the generated artwork stays */
        }
    }
    pthread_mutex_unlock(&g_mu);
    if (scaled) free(scaled);
    if (images_on_change) images_on_change();
}

static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!g_hi && !g_lo) pthread_cond_wait(&g_cv, &g_mu);
        Job *j = g_hi ? g_hi : g_lo;
        if (j == g_hi) g_hi = j->next;
        else g_lo = j->next;
        pthread_mutex_unlock(&g_mu);
        process(j);
        free(j->url);
        free(j);
    }
    return NULL;
}

static void push(const char *url, bool prefetch) {
    Job *j = calloc(1, sizeof *j);
    j->url = strdup(url);
    j->prefetch = prefetch;
    Job **stack = prefetch ? &g_lo : &g_hi;
    j->next = *stack;
    *stack = j;
    pthread_cond_signal(&g_cv);
}

typedef struct {
    char *path;
    int64_t used_ms, bytes;
} CachedFile;

static int by_oldest_use(const void *a, const void *b) {
    int64_t x = ((const CachedFile *)a)->used_ms, y = ((const CachedFile *)b)->used_ms;
    return x < y ? -1 : x > y;
}

static void *prune_cache(void *arg) {
    (void)arg;
    DIR *dir = opendir(g_dir);
    if (!dir) return NULL;
    CachedFile *files = NULL;
    int count = 0, capacity = 0;
    int64_t total = 0, now = epoch_ms();
    for (struct dirent *item; (item = readdir(dir));) {
        if (item->d_name[0] == '.') continue;
        char *path = str_printf("%s/%s", g_dir, item->d_name);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            free(path);
            continue;
        }
        int64_t used = MAX((int64_t)st.st_atime, (int64_t)st.st_mtime) * 1000;
        /* .part and .tmp: left by a write the app was stopped in (a fresh one may be under way now) */
        bool partial = (str_ends(path, ".part") || str_ends(path, ".tmp")) && now - (int64_t)st.st_mtime * 1000 > 60 * 1000;
        if (now - used > CACHE_KEEP_MS || partial) {
            unlink(path);
            free(path);
            continue;
        }
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 256;
            files = realloc(files, sizeof *files * (size_t)capacity);
        }
        files[count++] = (CachedFile){path, used, (int64_t)st.st_size};
        total += st.st_size;
    }
    closedir(dir);
    if (total > CACHE_MAX_BYTES) {
        qsort(files, (size_t)count, sizeof *files, by_oldest_use);
        for (int i = 0; i < count && total > CACHE_TARGET_BYTES; i++) {
            unlink(files[i].path);
            total -= files[i].bytes;
        }
    }
    for (int i = 0; i < count; i++) free(files[i].path);
    free(files);
    return NULL;
}

void images_init(const char *data_dir, void (*on_change)(void)) {
    images_on_change = on_change;
    g_dir = str_printf("%s/images", data_dir);
    mkdirs(g_dir);
    pthread_t pruner;
    if (pthread_create(&pruner, NULL, prune_cache, NULL) == 0) pthread_detach(pruner);
    for (int i = 0; i < WORKERS; i++) {
        pthread_t t;
        pthread_create(&t, NULL, worker, NULL);
        pthread_detach(t);
    }
}

ImageState image_get(const char *url, const Tex **out) {
    *out = NULL;
    if (!url || !*url) return IMAGE_FAILED;
    pthread_mutex_lock(&g_mu);
    Entry *e = strmap_get(&g_map, url);
    if (!e) {
        e = calloc(1, sizeof *e);
        e->url = strdup(url);
        e->state = IMAGE_LOADING;
        strmap_put(&g_map, url, e);
    }
    e->last_used = mono_ms();
    if (e->state == IMAGE_LOADING && !e->queued) {
        e->queued = true;
        push(url, false);
    }
    ImageState st = e->state;
    if (st == IMAGE_READY) *out = &e->tex;
    pthread_mutex_unlock(&g_mu);
    return st;
}

static void evict_one(void) {
    Entry *victim = NULL;
    const char *k;
    void *v;
    STRMAP_FOREACH(&g_map, k, v) {
        Entry *e = v;
        if (e && e->state == IMAGE_READY && (!victim || e->last_used < victim->last_used)) victim = e;
    }
    if (!victim) return;
    gfx_tex_destroy(&victim->tex);
    victim->state = IMAGE_LOADING; /* reloads from disk when seen again */
    victim->queued = false;
    g_ntex--;
}

void images_retry_under(const char *folder) {
    size_t length = strlen(folder);
    while (length && folder[length - 1] == '/') length--; /* a share's root is "smb://id/" */
    const char *k;
    void *v;
    pthread_mutex_lock(&g_mu);
    STRMAP_FOREACH(&g_map, k, v) {
        Entry *e = v;
        const char *path = str_starts(k, FRAME_PREFIX) ? k + strlen(FRAME_PREFIX) : k;
        if (e && e->state == IMAGE_FAILED && strncmp(path, folder, length) == 0 && (path[length] == '/' || !path[length])) {
            e->state = IMAGE_LOADING;
            e->queued = false;
        }
    }
    pthread_mutex_unlock(&g_mu);
}

bool images_pump(void) {
    int budget = 8; /* uploads per frame */
    bool any = false;
    pthread_mutex_lock(&g_mu);
    while (g_nready > 0 && budget-- > 0) {
        Entry *e = g_ready[0];
        memmove(g_ready, g_ready + 1, sizeof *g_ready * (size_t)(--g_nready));
        if (!e->rgba) continue;
        if (g_ntex >= MAX_TEX) evict_one();
        e->tex = gfx_tex_create(e->w, e->h, false, e->rgba);
        memcpy(e->tex.tint, e->tint, 3);
        free(e->rgba);
        e->rgba = NULL;
        e->state = IMAGE_READY;
        g_ntex++;
        any = true;
    }
    pthread_mutex_unlock(&g_mu);
    return any;
}
