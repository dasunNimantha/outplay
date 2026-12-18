#define _GNU_SOURCE
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static FILE *g_log;
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;

void log_open(const char *path) {
    pthread_mutex_lock(&g_log_mu);
    if (g_log) fclose(g_log);
    char prev[1024]; /* keep the previous session's log (and any crash report in it) */
    snprintf(prev, sizeof prev, "%s.1", path);
    rename(path, prev);
    g_log = fopen(path, "w");
    pthread_mutex_unlock(&g_log_mu);
}

void log_msg(const char *tag, const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    int64_t t = mono_ms();
    pthread_mutex_lock(&g_log_mu);
    fprintf(stderr, "%7lld.%03lld %s: %s\n", (long long)(t / 1000), (long long)(t % 1000), tag, line);
    if (g_log) {
        fprintf(g_log, "%7lld.%03lld %s: %s\n", (long long)(t / 1000), (long long)(t % 1000), tag, line);
        fflush(g_log);
    }
    pthread_mutex_unlock(&g_log_mu);
}

int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t epoch_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < b->len + extra + 1) nc *= 2;
    b->data = realloc(b->data, nc);
    b->cap = nc;
}

void buf_append(Buf *b, const void *p, size_t n) {
    buf_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_puts(Buf *b, const char *s) { buf_append(b, s, strlen(s)); }

void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    buf_reserve(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

char *buf_cstr(Buf *b) {
    buf_reserve(b, 0);
    b->data[b->len] = 0;
    return b->data;
}

void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

void *aligned_malloc(size_t size) {
    void *memory = NULL;
    return posix_memalign(&memory, 64, size ? size : 1) == 0 ? memory : NULL;
}

char *xstrdup(const char *s) { return s ? strdup(s) : NULL; }
char *xstrndup(const char *s, size_t n) { return s ? strndup(s, n) : NULL; }

char *str_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

bool str_starts(const char *s, const char *p) { return s && strncmp(s, p, strlen(p)) == 0; }
bool str_istarts(const char *s, const char *p) { return s && strncasecmp(s, p, strlen(p)) == 0; }
bool str_ends(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}
bool str_eq(const char *a, const char *b) { return a == b || (a && b && strcmp(a, b) == 0); }

char *str_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *out = NULL;
    if (vasprintf(&out, fmt, ap) < 0) out = NULL;
    va_end(ap);
    return out;
}

void str_set(char **dst, const char *src) {
    if (*dst == src) return;
    char *n = xstrdup(src);
    free(*dst);
    *dst = n;
}

char *file_read(const char *path, size_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_append(&b, tmp, n);
    fclose(f);
    if (len_out) *len_out = b.len;
    return buf_cstr(&b);
}

bool file_write_atomic(const char *path, const void *data, size_t len) {
    /* Per-thread temp name: two workers saving the same file (a logo, the EPG titles) must not
       interleave their bytes in one temp file. */
    char *tmp = str_printf("%s.%lx.tmp", path, (unsigned long)pthread_self());
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        free(tmp);
        return false;
    }
    bool ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    if (ok) ok = rename(tmp, path) == 0;
    else unlink(tmp);
    free(tmp);
    return ok;
}

bool mkdirs(const char *path) {
    char *p = strdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0755);
            *s = '/';
        }
    }
    bool ok = mkdir(p, 0755) == 0 || errno == EEXIST;
    free(p);
    return ok;
}

int64_t file_mtime_ms(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (int64_t)st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000;
}

uint64_t fnv1a64(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return h;
}

/* ---- StrMap: open addressing, linear probing, no deletion ---- */

static size_t strmap_slot(const StrMap *m, const char *key) {
    size_t i = (size_t)fnv1a64(key) & (m->cap - 1);
    while (m->keys[i] && strcmp(m->keys[i], key) != 0) i = (i + 1) & (m->cap - 1);
    return i;
}

void *strmap_get(const StrMap *m, const char *key) {
    if (!m->cap || !key) return NULL;
    size_t i = strmap_slot(m, key);
    return m->keys[i] ? m->vals[i] : NULL;
}

bool strmap_has(const StrMap *m, const char *key) {
    if (!m->cap || !key) return false;
    return m->keys[strmap_slot(m, key)] != NULL;
}

static void strmap_grow(StrMap *m) {
    StrMap n = {0};
    n.cap = m->cap ? m->cap * 2 : 64;
    n.keys = calloc(n.cap, sizeof(char *));
    n.vals = calloc(n.cap, sizeof(void *));
    for (size_t i = 0; i < m->cap; i++) {
        if (!m->keys[i]) continue;
        size_t j = strmap_slot(&n, m->keys[i]);
        n.keys[j] = m->keys[i];
        n.vals[j] = m->vals[i];
        n.count++;
    }
    free(m->keys);
    free(m->vals);
    *m = n;
}

void strmap_put(StrMap *m, const char *key, void *val) {
    if ((m->count + 1) * 4 >= m->cap * 3) strmap_grow(m);
    size_t i = strmap_slot(m, key);
    if (!m->keys[i]) {
        m->keys[i] = strdup(key);
        m->count++;
    }
    m->vals[i] = val;
}

void strmap_free(StrMap *m, void (*free_val)(void *)) {
    for (size_t i = 0; i < m->cap; i++) {
        if (!m->keys[i]) continue;
        free(m->keys[i]);
        if (free_val) free_val(m->vals[i]);
    }
    free(m->keys);
    free(m->vals);
    memset(m, 0, sizeof *m);
}
