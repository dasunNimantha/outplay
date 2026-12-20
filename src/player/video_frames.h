#pragma once
/* Pictures decoded in software (video the TV's decoders can't play, such as 10-bit H.264), waiting to
 * be drawn by the UI. The decoder thread fills free frames as 8-bit NV12; the UI takes the newest one
 * whose time has come by the player's clock. */
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* a third of a second at 24 fps, to ride out pictures that take longer to decode */
#define VIDEO_FRAME_COUNT 8

typedef enum { VIDEO_FRAME_FREE, VIDEO_FRAME_READY, VIDEO_FRAME_SHOWN } VideoFrameState;

typedef struct {
    uint8_t *luma;   /* width x height */
    uint8_t *chroma; /* width/2 x height/2 interleaved U, V */
    int64_t pts_ns;
    VideoFrameState state;
} VideoFrame;

typedef struct {
    VideoFrame frames[VIDEO_FRAME_COUNT];
    int width, height; /* even */
    pthread_mutex_t lock;
    pthread_cond_t changed;
    long shown, dropped;
    uint8_t *memory; /* the frames, one after another */
    bool owns_memory;
} VideoFrameQueue;

/* One frame of NV12 at this size (rounded down to even). */
size_t video_frame_bytes(int width, int height);
/* memory: VIDEO_FRAME_COUNT frames' worth the queue doesn't own (shared with the decoder helper), or
   NULL to allocate its own. */
bool video_frames_init(VideoFrameQueue *q, int width, int height, uint8_t *memory);
void video_frames_destroy(VideoFrameQueue *q);

/* A free frame to fill, or NULL once *stop is set. Waits while all are taken. */
VideoFrame *video_frames_acquire(VideoFrameQueue *q, const volatile int *stop);
void video_frames_publish(VideoFrameQueue *q, VideoFrame *frame, int64_t pts_ns);
/* Hands a frame back unfilled. */
void video_frames_release(VideoFrameQueue *q, VideoFrame *frame);
/* Pictures waiting (a seek made them stale). The one on screen stays until a new one replaces it. */
void video_frames_drop_waiting(VideoFrameQueue *q);
/* Whether a picture newer than the one on screen is due at clock_ns. */
bool video_frames_due(VideoFrameQueue *q, int64_t clock_ns);
/* The picture to show at clock_ns: the newest due one (older ones are dropped), else the one already
   on screen; NULL before the first. *is_new when it changed. The frame stays valid until the next call. */
const VideoFrame *video_frames_pick(VideoFrameQueue *q, int64_t clock_ns, bool *is_new);
/* Counts a picture the decoder gave up on (decoded too late to show). */
void video_frames_count_dropped(VideoFrameQueue *q);
/* Pictures decoded and waiting to be shown. */
int video_frames_waiting(VideoFrameQueue *q);

/* 4:2:0 planar (8-bit, or 10-bit in 16-bit words) to NV12, rows of `width` bytes. */
void video_frame_convert(const uint8_t *const planes[3], const int strides[3], bool ten_bit, int width, int height,
                         uint8_t *luma, uint8_t *chroma);
