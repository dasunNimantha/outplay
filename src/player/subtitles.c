#include "subtitles.h"

#include <stdlib.h>
#include <string.h>

void subtitle_queue_init(SubtitleQueue *q) {
    memset(q, 0, sizeof *q);
    pthread_mutex_init(&q->lock, NULL);
}

void subtitle_queue_push(SubtitleQueue *q, SubtitleItem *item) {
    item->next = NULL;
    pthread_mutex_lock(&q->lock);
    if (q->tail) q->tail->next = item;
    else q->head = item;
    q->tail = item;
    pthread_mutex_unlock(&q->lock);
}

void subtitle_queue_reset(SubtitleQueue *q) {
    pthread_mutex_lock(&q->lock);
    SubtitleItem *dropped = q->head;
    q->head = q->tail = NULL;
    q->generation++;
    pthread_mutex_unlock(&q->lock);
    subtitle_list_free(dropped);
}

unsigned subtitle_queue_drain(SubtitleQueue *q, SubtitleItem **out) {
    pthread_mutex_lock(&q->lock);
    SubtitleItem *taken = q->head;
    q->head = q->tail = NULL;
    unsigned generation = q->generation;
    pthread_mutex_unlock(&q->lock);
    SubtitleItem **end = out;
    while (*end) end = &(*end)->next;
    *end = taken;
    return generation;
}

void subtitle_queue_destroy(SubtitleQueue *q) {
    subtitle_list_free(q->head);
    pthread_mutex_destroy(&q->lock);
}

void subtitle_item_free(SubtitleItem *item) {
    if (!item) return;
    for (int i = 0; i < item->image_count; i++) free(item->images[i].rgba);
    free(item->text);
    free(item);
}

void subtitle_list_free(SubtitleItem *list) {
    while (list) {
        SubtitleItem *next = list->next;
        subtitle_item_free(list);
        list = next;
    }
}

void subtitle_palette_to_rgba(const uint8_t *indices, int stride, int w, int h, const uint32_t *palette,
                              uint8_t *rgba) {
    for (int y = 0; y < h; y++) {
        const uint8_t *row = indices + (size_t)y * stride;
        uint8_t *out = rgba + (size_t)y * w * 4;
        for (int x = 0; x < w; x++, out += 4) {
            uint32_t argb = palette[row[x]];
            out[0] = argb >> 16 & 255;
            out[1] = argb >> 8 & 255;
            out[2] = argb & 255;
            out[3] = argb >> 24 & 255;
        }
    }
}

char *subtitle_ass_to_plain(const char *ass_line) {
    const char *text = ass_line;
    for (int commas = 0; commas < 8 && text; commas++) {
        text = strchr(text, ',');
        if (text) text++;
    }
    if (!text) text = ass_line;
    char *plain = malloc(strlen(text) + 1), *o = plain;
    for (const char *s = text; *s; s++) {
        if (*s == '{') {
            const char *close = strchr(s, '}');
            if (close) {
                s = close;
                continue;
            }
        }
        if (s[0] == '\\' && (s[1] == 'N' || s[1] == 'n')) {
            *o++ = '\n';
            s++;
            continue;
        }
        if (s[0] == '\\' && s[1] == 'h') {
            *o++ = ' ';
            s++;
            continue;
        }
        *o++ = *s;
    }
    *o = 0;
    return plain;
}
