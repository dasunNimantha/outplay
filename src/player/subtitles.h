#pragma once
/* Decoded subtitles, handed from the player thread to the UI thread.
 * Bitmap subtitles (VobSub, PGS, DVB) arrive as RGBA images placed on the subtitle canvas (usually the
 * video's size); text subtitles arrive as plain text with the styling tags removed. */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#define SUBTITLE_OPEN_END INT64_MAX /* shown until the next subtitle starts */
#define SUBTITLE_MAX_IMAGES 4

typedef struct {
    int x, y, w, h;
    uint8_t *rgba; /* w*h*4, straight alpha */
} SubtitleImage;

typedef struct SubtitleItem {
    int64_t start_ns, end_ns; /* content time */
    int canvas_w, canvas_h;
    int image_count;
    SubtitleImage images[SUBTITLE_MAX_IMAGES];
    char *text; /* text subtitles; NULL for bitmaps. An item with neither clears the screen. */
    struct SubtitleItem *next;
} SubtitleItem;

typedef struct {
    pthread_mutex_t lock;
    SubtitleItem *head, *tail;
    unsigned generation; /* bumped on seek / track change: the UI drops what it holds */
} SubtitleQueue;

void subtitle_queue_init(SubtitleQueue *q);
void subtitle_queue_push(SubtitleQueue *q, SubtitleItem *item);
void subtitle_queue_reset(SubtitleQueue *q);
/* Moves every pending item into *out (appended in order). Returns the queue's generation. */
unsigned subtitle_queue_drain(SubtitleQueue *q, SubtitleItem **out);
void subtitle_queue_destroy(SubtitleQueue *q);

void subtitle_item_free(SubtitleItem *item);
void subtitle_list_free(SubtitleItem *list);

/* Palettized bitmap (one byte per pixel, palette of 0xAARRGGBB) to RGBA bytes. */
void subtitle_palette_to_rgba(const uint8_t *indices, int stride, int w, int h, const uint32_t *palette,
                              uint8_t *rgba);
/* An ASS event line ("ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text") to plain text:
 * the Text field without {...} override blocks, with \N and \n as line breaks. malloc'd. */
char *subtitle_ass_to_plain(const char *ass_line);
