#pragma once
/* What the TV's hardware pipeline accepts, and the Load payload that describes a stream to it.
 * Pure functions (no TV libraries) so they are unit-tested on the laptop. */
#include <libavcodec/codec_id.h>
#include <stdbool.h>
#include <stdint.h>

/* The pipeline's codec name for a video stream, or NULL when it must be decoded in software. */
const char *hw_video_codec_name(enum AVCodecID codec);
/* The pipeline's codec name for an audio stream, or NULL when it must be decoded in software. */
const char *hw_audio_codec_name(enum AVCodecID codec);

typedef struct {
    const char *app_id, *window_id;
    const char *video_codec; /* hw_video_codec_name */
    int width, height;
    int fps_num, fps_den; /* 0 when unknown */
    int64_t first_pts_ns;
    /* Audio: hw codec name, or "PCM" for software-decoded audio, or NULL for no audio. */
    const char *audio_codec;
    enum AVCodecID audio_codec_id;
    int audio_channels, audio_sample_rate, audio_profile;
    const uint8_t *audio_extradata;
    int audio_extradata_size;
} LoadParams;

/* malloc'd JSON for StarfishMediaAPIs::Load in BUFFERSTREAM mode. */
char *build_load_payload(const LoadParams *params);

/* Core sample rate from an AAC AudioSpecificConfig (HE-AAC streams report the doubled output rate
 * in codecpar; the pipeline wants the core rate). 0 when it can't be read. */
int aac_config_sample_rate(const uint8_t *config, int size);
