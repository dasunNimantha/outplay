#pragma once
/* Video decoded in software, by the 64-bit helper process (outplay-vdec) where the TV can run it,
 * else by FFmpeg in this process. FFmpeg's send/receive pattern: send a packet, then take or skip
 * each picture it gives (video_decoder_next) until it wants the next packet.
 *
 * If the helper dies part-way (the TV's memory runs out), decoding goes on here: the caller sees
 * video_decoder_take_lost() once and seeks to where it was, so decoding restarts from a keyframe. */
#include <stdbool.h>
#include <stdint.h>

#include <libavcodec/avcodec.h>

#include "video_frames.h"

typedef enum { VIDEO_PICTURE_OTHER, VIDEO_PICTURE_420_8BIT, VIDEO_PICTURE_420_10BIT } VideoPictureFormat;

typedef struct {
    int64_t timestamp; /* best effort, in the stream's time base; AV_NOPTS_VALUE */
    int width, height;
    VideoPictureFormat format;
} VideoPicture;

typedef struct VideoDecoder VideoDecoder;

/* helper_path: the helper's executable, or NULL to decode in this process. The decoded pictures go
   into `frames`, which this sets up (video_frames_init) at the stream's size; gpu_memory: in memory
   the GPU draws from without a copy (frames->gpu_buffer_fd), when it can be had. stop: once set,
   every wait on the helper gives up (playback is closing). */
VideoDecoder *video_decoder_open(const AVCodecParameters *par, AVRational time_base, int threads,
                                 const char *helper_path, bool gpu_memory, VideoFrameQueue *frames,
                                 const volatile int *stop);
/* pkt NULL: the end of the stream, the decoder gives up its last pictures. */
void video_decoder_send(VideoDecoder *d, const AVPacket *pkt);
/* The next picture decoded from what was sent, false once it wants more. One of take and skip must
   follow each picture. */
bool video_decoder_next(VideoDecoder *d, VideoPicture *out);
/* Writes the picture (8-bit NV12 at the frames' size) into slot; false when it couldn't (the helper
   died: the slot holds nothing). */
bool video_decoder_take(VideoDecoder *d, VideoFrame *slot);
void video_decoder_skip(VideoDecoder *d);
void video_decoder_flush(VideoDecoder *d);
/* Falling behind: deblock only pictures others refer to; and don't decode pictures nothing refers to. */
void video_decoder_discard(VideoDecoder *d, bool skip_loop_filter_nonref, bool skip_frame_nonref);
bool video_decoder_skips_loop_filter(const VideoDecoder *d);
bool video_decoder_skips_frames(const VideoDecoder *d);
/* True once after the helper died and decoding moved into this process. */
bool video_decoder_take_lost(VideoDecoder *d);
/* The helper died and decoding couldn't start in this process either: no more pictures come. */
bool video_decoder_broken(const VideoDecoder *d);
/* Ends decoding (the helper exits, its memory is freed); the frames stay for the UI to draw. */
void video_decoder_stop(VideoDecoder *d);
/* Frees the frames' memory too: the UI must be done drawing them. */
void video_decoder_close(VideoDecoder *d);
