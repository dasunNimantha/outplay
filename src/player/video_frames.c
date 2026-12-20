#include "video_frames.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define HAVE_NEON 1
#endif

static size_t round_up(size_t value, size_t multiple) {
    return (value + multiple - 1) / multiple * multiple;
}

/* The GPU may read rows past a plane's last one (its textures are laid out in tiles) and a little past
   the buffer: each plane starts on a page, its height is padded to whole tiles, and a guard follows
   the last frame. */
#define LAYOUT_PAGE 4096
#define LAYOUT_LUMA_ROWS 32
#define LAYOUT_CHROMA_ROWS 16
#define LAYOUT_GUARD (64 * 1024)

VideoFrameLayout video_frame_layout(int width, int height, int slot_count) {
    size_t row = (size_t)(width & ~1), rows = (size_t)(height & ~1);
    VideoFrameLayout layout;
    layout.chroma_offset = round_up(row * round_up(rows, LAYOUT_LUMA_ROWS), LAYOUT_PAGE);
    layout.slot_bytes = round_up(layout.chroma_offset + row * round_up(rows / 2, LAYOUT_CHROMA_ROWS), LAYOUT_PAGE);
    layout.total_bytes = layout.slot_bytes * (size_t)slot_count + LAYOUT_GUARD;
    return layout;
}

bool video_frames_init(VideoFrameQueue *q, int width, int height, uint8_t *memory) {
    memset(q, 0, sizeof *q);
    q->width = width & ~1, q->height = height & ~1;
    VideoFrameLayout layout = video_frame_layout(width, height, VIDEO_FRAME_COUNT);
    q->owns_memory = !memory;
    q->gpu_buffer_fd = -1;
    q->memory = memory ? memory : malloc(layout.total_bytes);
    if (!q->memory) return false;
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->changed, NULL);
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++) {
        q->frames[i].luma = q->memory + layout.slot_bytes * i;
        q->frames[i].chroma = q->frames[i].luma + layout.chroma_offset;
    }
    return true;
}

void video_frames_destroy(VideoFrameQueue *q) {
    if (q->owns_memory) free(q->memory);
    q->memory = NULL;
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++) q->frames[i].luma = q->frames[i].chroma = NULL;
    pthread_cond_destroy(&q->changed);
    pthread_mutex_destroy(&q->lock);
}

VideoFrame *video_frames_acquire(VideoFrameQueue *q, const volatile int *stop) {
    pthread_mutex_lock(&q->lock);
    VideoFrame *found = NULL;
    while (!found && !*stop) {
        for (int i = 0; i < VIDEO_FRAME_COUNT && !found; i++)
            if (q->frames[i].state == VIDEO_FRAME_FREE) found = &q->frames[i];
        if (found) break;
        /* bounded, so a stop set without a signal is seen */
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 20 * 1000000L;
        if (until.tv_nsec >= 1000000000L) until.tv_sec++, until.tv_nsec -= 1000000000L;
        pthread_cond_timedwait(&q->changed, &q->lock, &until);
    }
    pthread_mutex_unlock(&q->lock);
    return found;
}

void video_frames_publish(VideoFrameQueue *q, VideoFrame *frame, int64_t pts_ns) {
    pthread_mutex_lock(&q->lock);
    frame->pts_ns = pts_ns;
    frame->state = VIDEO_FRAME_READY;
    pthread_mutex_unlock(&q->lock);
}

void video_frames_release(VideoFrameQueue *q, VideoFrame *frame) {
    pthread_mutex_lock(&q->lock);
    frame->state = VIDEO_FRAME_FREE;
    pthread_cond_broadcast(&q->changed);
    pthread_mutex_unlock(&q->lock);
}

void video_frames_drop_waiting(VideoFrameQueue *q) {
    pthread_mutex_lock(&q->lock);
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++)
        if (q->frames[i].state == VIDEO_FRAME_READY) q->frames[i].state = VIDEO_FRAME_FREE;
    pthread_cond_broadcast(&q->changed);
    pthread_mutex_unlock(&q->lock);
}

/* The newest waiting picture due at clock_ns, or -1. Called with the lock held. */
static int newest_due(const VideoFrameQueue *q, int64_t clock_ns) {
    int chosen = -1;
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++)
        if (q->frames[i].state == VIDEO_FRAME_READY && q->frames[i].pts_ns <= clock_ns &&
            (chosen < 0 || q->frames[i].pts_ns > q->frames[chosen].pts_ns))
            chosen = i;
    return chosen;
}

bool video_frames_due(VideoFrameQueue *q, int64_t clock_ns) {
    pthread_mutex_lock(&q->lock);
    bool due = newest_due(q, clock_ns) >= 0;
    pthread_mutex_unlock(&q->lock);
    return due;
}

const VideoFrame *video_frames_pick(VideoFrameQueue *q, int64_t clock_ns, bool *is_new) {
    pthread_mutex_lock(&q->lock);
    int chosen = newest_due(q, clock_ns);
    *is_new = chosen >= 0;
    if (chosen >= 0) {
        for (int i = 0; i < VIDEO_FRAME_COUNT; i++) {
            VideoFrame *frame = &q->frames[i];
            if (i == chosen) continue;
            if (frame->state == VIDEO_FRAME_RETIRED) {
                if (++frame->retired_pictures >= VIDEO_FRAME_RETIRED_PICTURES) frame->state = VIDEO_FRAME_FREE;
            } else if (frame->state == VIDEO_FRAME_SHOWN) {
                /* copied pictures are done with once uploaded */
                frame->state = q->gpu_buffer_fd >= 0 ? VIDEO_FRAME_RETIRED : VIDEO_FRAME_FREE;
                frame->retired_pictures = 0;
            } else if (frame->state == VIDEO_FRAME_READY && frame->pts_ns < q->frames[chosen].pts_ns) {
                frame->state = VIDEO_FRAME_FREE; /* its time passed while an older one was on screen */
                q->dropped++;
            }
        }
        q->frames[chosen].state = VIDEO_FRAME_SHOWN;
        q->shown++;
        pthread_cond_broadcast(&q->changed);
    }
    const VideoFrame *shown = NULL;
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++)
        if (q->frames[i].state == VIDEO_FRAME_SHOWN) shown = &q->frames[i];
    pthread_mutex_unlock(&q->lock);
    return shown;
}

bool video_frames_full(VideoFrameQueue *q) {
    pthread_mutex_lock(&q->lock);
    bool full = true;
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++)
        if (q->frames[i].state == VIDEO_FRAME_FREE) full = false;
    pthread_mutex_unlock(&q->lock);
    return full;
}

bool video_frames_shown_buffer(VideoFrameQueue *q, int *fd, size_t *luma_offset, size_t *chroma_offset) {
    if (q->gpu_buffer_fd < 0) return false;
    pthread_mutex_lock(&q->lock);
    int shown = -1;
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++)
        if (q->frames[i].state == VIDEO_FRAME_SHOWN) shown = i;
    pthread_mutex_unlock(&q->lock);
    if (shown < 0) return false;
    *fd = q->gpu_buffer_fd;
    *luma_offset = (size_t)(q->frames[shown].luma - q->memory);
    *chroma_offset = (size_t)(q->frames[shown].chroma - q->memory);
    return true;
}

void video_frames_count_dropped(VideoFrameQueue *q) {
    pthread_mutex_lock(&q->lock);
    q->dropped++;
    pthread_mutex_unlock(&q->lock);
}

int video_frames_waiting(VideoFrameQueue *q) {
    pthread_mutex_lock(&q->lock);
    int waiting = 0;
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++)
        if (q->frames[i].state == VIDEO_FRAME_READY) waiting++;
    pthread_mutex_unlock(&q->lock);
    return waiting;
}

/* 10-bit samples to 8-bit: the two low bits dropped. */
static void narrow_row(const uint16_t *in, uint8_t *out, int count) {
    int x = 0;
#ifdef HAVE_NEON
    for (; x + 16 <= count; x += 16) {
        uint16x8_t low = vld1q_u16(in + x), high = vld1q_u16(in + x + 8);
        vst1q_u8(out + x, vcombine_u8(vshrn_n_u16(low, 2), vshrn_n_u16(high, 2)));
    }
#endif
    for (; x < count; x++) out[x] = (uint8_t)(in[x] >> 2);
}

static void interleave_row_10bit(const uint16_t *u, const uint16_t *v, uint8_t *out, int count) {
    int x = 0;
#ifdef HAVE_NEON
    for (; x + 8 <= count; x += 8) {
        uint8x8x2_t pair = {{vshrn_n_u16(vld1q_u16(u + x), 2), vshrn_n_u16(vld1q_u16(v + x), 2)}};
        vst2_u8(out + 2 * x, pair);
    }
#endif
    for (; x < count; x++) out[2 * x] = (uint8_t)(u[x] >> 2), out[2 * x + 1] = (uint8_t)(v[x] >> 2);
}

static void interleave_row_8bit(const uint8_t *u, const uint8_t *v, uint8_t *out, int count) {
    int x = 0;
#ifdef HAVE_NEON
    for (; x + 8 <= count; x += 8) {
        uint8x8x2_t pair = {{vld1_u8(u + x), vld1_u8(v + x)}};
        vst2_u8(out + 2 * x, pair);
    }
#endif
    for (; x < count; x++) out[2 * x] = u[x], out[2 * x + 1] = v[x];
}

void video_frame_convert(const uint8_t *const planes[3], const int strides[3], bool ten_bit, int width, int height,
                         uint8_t *luma, uint8_t *chroma) {
    for (int row = 0; row < height; row++) {
        const uint8_t *in = planes[0] + (size_t)row * strides[0];
        if (ten_bit) narrow_row((const uint16_t *)in, luma + (size_t)row * width, width);
        else memcpy(luma + (size_t)row * width, in, (size_t)width);
    }
    for (int row = 0; row < height / 2; row++) {
        const uint8_t *u = planes[1] + (size_t)row * strides[1], *v = planes[2] + (size_t)row * strides[2];
        uint8_t *out = chroma + (size_t)row * width;
        if (ten_bit) interleave_row_10bit((const uint16_t *)u, (const uint16_t *)v, out, width / 2);
        else interleave_row_8bit(u, v, out, width / 2);
    }
}
