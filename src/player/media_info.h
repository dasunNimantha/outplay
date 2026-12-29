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
    int dolby_vision_profile; /* declared to the TV when > 0; see dolby_vision_profile_to_declare */
} LoadParams;

/* The Dolby Vision profile to declare in the Load payload, or 0 to play the HDR10/SDR base layer.
 * Only single-layer streams (profiles 5 and 8): a profile 7 enhancement layer needs its RPU converted. */
int dolby_vision_profile_to_declare(enum AVCodecID codec, int dv_profile, bool el_present, bool tv_supports);

/* malloc'd JSON for StarfishMediaAPIs::Load in BUFFERSTREAM mode. */
char *build_load_payload(const LoadParams *params);

/* Older formats the pipeline gives no picture when fed as BUFFERSTREAM (MPEG-4 Part 2 such as DivX
 * and XviD, MPEG-1/2, MJPEG), which the TV's media server plays from a file, demuxing and decoding
 * them itself. */
bool media_server_video_codec(enum AVCodecID codec);
/* Whether it plays the sound along with the picture: not DTS, TrueHD (silent) or WMA Pro (an error). */
bool media_server_plays_audio(enum AVCodecID codec);
/* Whether a VC-1 stream may hold interlaced pictures, by its sequence header (Advanced Profile extradata). */
bool vc1_may_be_interlaced(const uint8_t *extradata, int size);
/* Its decoders stall on mono MP2 sound above 192 kbit/s: the load never completes. MPEG doesn't allow it,
 * but FFmpeg's encoder makes it (384 kbit/s unless told otherwise). */
bool media_server_refuses_audio(enum AVCodecID codec, int channels, int64_t bit_rate);
/* "file://" URI of an absolute path, percent-encoded. malloc'd. */
char *file_uri(const char *path);
/* An HTTP address as a server gave it, with what mustn't stand in a URI or in JSON percent-encoded. malloc'd. */
char *http_uri(const char *address);
/* malloc'd JSON for StarfishMediaAPIs::Load of a file the media server opens itself. */
char *build_file_load_payload(const char *uri, const char *app_id, const char *window_id);

/* Core sample rate from an AAC AudioSpecificConfig (HE-AAC streams report the doubled output rate
 * in codecpar; the pipeline wants the core rate). 0 when it can't be read. */
int aac_config_sample_rate(const uint8_t *config, int size);
