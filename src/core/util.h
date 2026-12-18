#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#undef MIN
#undef MAX
#undef CLAMP
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

/* Logging: stderr, plus a rotating file in the data dir when log_open() was called. */
void log_open(const char *path);
void log_msg(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGI(tag, ...) log_msg(tag, __VA_ARGS__)

/* Monotonic milliseconds since an arbitrary point, and wall-clock epoch milliseconds. */
int64_t mono_ms(void);
int64_t epoch_ms(void);

/* Growable byte buffer. */
typedef struct {
    char *data;
    size_t len, cap;
} Buf;
void buf_reserve(Buf *b, size_t extra);
void buf_append(Buf *b, const void *p, size_t n);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *buf_cstr(Buf *b); /* NUL-terminates (not counted in len) and returns data */
void buf_free(Buf *b);

char *xstrdup(const char *s);          /* NULL-safe */
/* malloc aligned for SIMD (64 bytes), released with free(). Pixel buffers handed to swscale need it:
   its NEON code stores with alignment hints, and on 32-bit ARM a large malloc is only 8-aligned
   (SIGBUS). */
void *aligned_malloc(size_t size);
char *xstrndup(const char *s, size_t n);
char *str_trim(char *s);               /* in place, returns s advanced past leading spaces */
bool str_starts(const char *s, const char *prefix);
bool str_istarts(const char *s, const char *prefix);
bool str_ends(const char *s, const char *suffix);
bool str_eq(const char *a, const char *b); /* NULL-safe */
char *str_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void str_set(char **dst, const char *src); /* free old, dup new */

/* Files. */
char *file_read(const char *path, size_t *len_out); /* NUL-terminated, malloc'd */
bool file_write_atomic(const char *path, const void *data, size_t len);
bool mkdirs(const char *path);
int64_t file_mtime_ms(const char *path);

uint64_t fnv1a64(const char *s);

/* Simple string -> pointer hash map (keys copied). */
typedef struct {
    char **keys;
    void **vals;
    size_t cap, count;
} StrMap;
void *strmap_get(const StrMap *m, const char *key);
void strmap_put(StrMap *m, const char *key, void *val); /* returns nothing; old value overwritten */
bool strmap_has(const StrMap *m, const char *key);
void strmap_free(StrMap *m, void (*free_val)(void *));
#define STRMAP_FOREACH(m, k, v)                                                                   \
    for (size_t _i = 0; _i < (m)->cap; _i++)                                                      \
        if ((m)->keys && (m)->keys[_i] && ((k) = (m)->keys[_i], (void)(k), (v) = (m)->vals[_i], 1))
