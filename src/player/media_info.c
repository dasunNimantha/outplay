#include "media_info.h"

#include <libavcodec/avcodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/util.h"

const char *hw_video_codec_name(enum AVCodecID codec) {
    switch (codec) {
    case AV_CODEC_ID_H264: return "H264";
    case AV_CODEC_ID_HEVC: return "H265";
    case AV_CODEC_ID_VP8: return "VP8";
    case AV_CODEC_ID_VP9: return "VP9";
    case AV_CODEC_ID_AV1: return "AV1";
    default: return NULL;
    }
}

const char *hw_audio_codec_name(enum AVCodecID codec) {
    switch (codec) {
    case AV_CODEC_ID_AAC: return "AAC";
    case AV_CODEC_ID_AC3: return "AC3";
    case AV_CODEC_ID_EAC3: return "AC3 PLUS";
    case AV_CODEC_ID_OPUS: return "OPUS";
    case AV_CODEC_ID_MP3: return "MP3";
    /* DTS is listed in the TV's codec table, but fed as BUFFERSTREAM the pipeline takes ~23 s of it,
       never starts its clock and never plays (webOS 10.3.2). Through the media server (the TV opening
       the file) the picture plays with no sound: it allocates no audio decoder (no ADEC resource),
       where AC3 in the same file gets one. So it is decoded here instead. */
    default: return NULL;
    }
}

static const int AAC_SAMPLE_RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                         22050, 16000, 12000, 11025, 8000,  7350};

typedef struct {
    const uint8_t *data;
    int size, bit;
} BitReader;

static unsigned read_bits(BitReader *r, int count) {
    unsigned value = 0;
    for (int i = 0; i < count; i++, r->bit++) {
        if (r->bit >= r->size * 8) return value << (count - i);
        value = value << 1 | ((r->data[r->bit / 8] >> (7 - r->bit % 8)) & 1);
    }
    return value;
}

int aac_config_sample_rate(const uint8_t *config, int size) {
    if (!config || size < 2) return 0;
    BitReader reader = {config, size, 0};
    unsigned object_type = read_bits(&reader, 5);
    if (object_type == 31) read_bits(&reader, 6);
    unsigned rate_index = read_bits(&reader, 4);
    if (rate_index == 15) return (int)read_bits(&reader, 24);
    return rate_index < 13 ? AAC_SAMPLE_RATES[rate_index] : 0;
}

static const char *pcm_channel_mode(int channels) {
    if (channels == 1) return "mono";
    if (channels == 6) return "6-channel";
    return "stereo";
}

static char *base64(const uint8_t *data, int size) {
    static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *out = malloc((size_t)(size + 2) / 3 * 4 + 1), *o = out;
    for (int i = 0; i < size; i += 3) {
        unsigned triple = (unsigned)data[i] << 16 | (i + 1 < size ? data[i + 1] << 8 : 0) | (i + 2 < size ? data[i + 2] : 0);
        *o++ = ALPHABET[triple >> 18 & 63];
        *o++ = ALPHABET[triple >> 12 & 63];
        *o++ = i + 1 < size ? ALPHABET[triple >> 6 & 63] : '=';
        *o++ = i + 2 < size ? ALPHABET[triple & 63] : '=';
    }
    *o = 0;
    return out;
}

/* The per-codec "xxxInfo" object inside contents, with its leading comma; "" when none applies. */
static void append_audio_info(Buf *out, const LoadParams *p) {
    double khz = p->audio_sample_rate / 1000.0;
    if (str_eq(p->audio_codec, "PCM")) {
        buf_printf(out,
                   ",\"pcmInfo\":{\"channelMode\":\"%s\",\"format\":\"S16LE\",\"sampleRate\":%.3f,\"bitsPerSample\":16,"
                   "\"layout\":\"interleaved\"}",
                   pcm_channel_mode(p->audio_channels), khz);
        return;
    }
    switch (p->audio_codec_id) {
    case AV_CODEC_ID_AAC: {
        int core_rate = aac_config_sample_rate(p->audio_extradata, p->audio_extradata_size);
        buf_printf(out, ",\"aacInfo\":{\"channels\":%d,\"format\":\"%s\",\"frequency\":%.3f,\"profile\":%d}",
                   p->audio_channels, p->audio_extradata_size > 0 ? "raw" : "adts",
                   (core_rate ? core_rate : p->audio_sample_rate) / 1000.0, p->audio_profile >= 0 ? p->audio_profile + 1 : 2);
        break;
    }
    case AV_CODEC_ID_AC3:
    case AV_CODEC_ID_EAC3:
        buf_printf(out, ",\"ac3PlusInfo\":{\"channels\":%d,\"frequency\":%.3f}", p->audio_channels, khz);
        break;
    case AV_CODEC_ID_DTS:
        buf_printf(out, ",\"dtsInfo\":{\"channels\":%d,\"frequency\":%.3f}", p->audio_channels, khz);
        break;
    case AV_CODEC_ID_OPUS: {
        buf_printf(out, ",\"opusInfo\":{\"channels\":%d,\"frequency\":%.3f", p->audio_channels, khz);
        if (p->audio_extradata_size > 0) {
            char *header = base64(p->audio_extradata, p->audio_extradata_size);
            buf_printf(out, ",\"streamHeader\":\"%s\"", header);
            free(header);
        }
        buf_puts(out, "}");
        break;
    }
    default: break;
    }
}

int dolby_vision_profile_to_declare(enum AVCodecID codec, int dv_profile, bool el_present, bool tv_supports) {
    if (!tv_supports || codec != AV_CODEC_ID_HEVC || el_present) return 0;
    return dv_profile == 5 || dv_profile == 8 ? dv_profile : 0;
}

bool media_server_video_codec(enum AVCodecID codec) {
    switch (codec) {
    case AV_CODEC_ID_MPEG4:
    case AV_CODEC_ID_MPEG1VIDEO:
    case AV_CODEC_ID_MPEG2VIDEO:
    case AV_CODEC_ID_MJPEG: return true;
    default: return false;
    }
}

bool media_server_plays_audio(enum AVCodecID codec) {
    switch (codec) {
    case AV_CODEC_ID_DTS:
    case AV_CODEC_ID_TRUEHD:
    case AV_CODEC_ID_MLP:
    case AV_CODEC_ID_WMAPRO:
    case AV_CODEC_ID_WMALOSSLESS: return false;
    default: return true;
    }
}

bool vc1_may_be_interlaced(const uint8_t *extradata, int size) {
    static const uint8_t SEQUENCE_HEADER[] = {0, 0, 1, 0x0f};
    for (int i = 0; i + 10 <= size; i++) /* 41 bits of profile, rates and size come before the flag */
        if (memcmp(extradata + i, SEQUENCE_HEADER, sizeof SEQUENCE_HEADER) == 0) return extradata[i + 9] & 0x40;
    return false;
}

bool media_server_refuses_audio(enum AVCodecID codec, int channels, int64_t bit_rate) {
    return codec == AV_CODEC_ID_MP2 && channels == 1 && bit_rate > 192000;
}

char *file_uri(const char *path) {
    static const char HEX[] = "0123456789ABCDEF";
    Buf out = {0};
    buf_puts(&out, "file://");
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("/-._~", *c)) {
            char plain[2] = {(char)*c, 0};
            buf_puts(&out, plain);
        } else {
            char escaped[4] = {'%', HEX[*c >> 4], HEX[*c & 15], 0};
            buf_puts(&out, escaped);
        }
    }
    return buf_cstr(&out);
}

char *http_uri(const char *address) {
    static const char HEX[] = "0123456789ABCDEF";
    Buf out = {0};
    for (const unsigned char *c = (const unsigned char *)address; *c; c++) {
        bool unsafe = *c <= ' ' || *c >= 0x7f || strchr("\"\\<>^`{|}", *c);
        char text[4] = {(char)*c, 0};
        if (unsafe) text[0] = '%', text[1] = HEX[*c >> 4], text[2] = HEX[*c & 15];
        buf_puts(&out, text);
    }
    return buf_cstr(&out);
}

char *build_file_load_payload(const char *uri, const char *app_id, const char *window_id) {
    Buf out = {0};
    buf_printf(&out, "{\"args\":[\"%s\",{\"option\":{\"appId\":\"%s\",\"windowId\":\"%s\"}}]}", uri, app_id, window_id);
    return buf_cstr(&out);
}

char *build_load_payload(const LoadParams *p) {
    Buf out = {0};
    buf_printf(&out,
               "{\"args\":[{\"mediaTransportType\":\"BUFFERSTREAM\",\"option\":{\"appId\":\"%s\",\"windowId\":\"%s\","
               "\"transmission\":{\"contentsType\":\"LIVE\",\"trickType\":\"client-side\"},\"seekMode\":\"keep-rate\","
               "\"externalStreamingInfo\":{\"contents\":{\"codec\":{\"video\":\"%s\"",
               p->app_id, p->window_id, p->video_codec);
    if (p->audio_codec) buf_printf(&out, ",\"audio\":\"%s\"", p->audio_codec);
    buf_printf(&out,
               "},\"esInfo\":{\"pauseAtDecodeTime\":true,\"seperatedPTS\":true,\"ptsToDecode\":%lld,\"videoWidth\":%d,"
               "\"videoHeight\":%d",
               (long long)p->first_pts_ns, p->width, p->height);
    if (p->fps_num > 0 && p->fps_den > 0) buf_printf(&out, ",\"videoFpsValue\":%d,\"videoFpsScale\":%d", p->fps_num, p->fps_den);
    buf_printf(&out, "},\"format\":\"RAW\",\"provider\":\"%s\"", p->app_id);
    if (p->dolby_vision_profile > 0)
        buf_printf(&out, ",\"DolbyHdrInfo\":{\"encryptionType\":\"clear\",\"profileId\":%d,\"trackType\":\"single\"}",
                   p->dolby_vision_profile);
    if (p->audio_codec) append_audio_info(&out, p);
    /* No pre-buffering and the TV's default queue sizes (Kodi's values): playback starts on the first frames. */
    buf_puts(&out,
             "},\"streamQualityInfo\":true,\"streamQualityInfoNonFlushable\":true,\"streamQualityInfoCorruptedFrame\":true,"
             "\"bufferingCtrInfo\":{\"preBufferByte\":0,\"bufferMinLevel\":0,\"bufferMaxLevel\":0,\"qBufferLevelVideo\":0,"
             "\"qBufferLevelAudio\":0,\"srcBufferLevelVideo\":{\"minimum\":0,\"maximum\":8388608},"
             "\"srcBufferLevelAudio\":{\"minimum\":0,\"maximum\":2097152}}}");
    if (!p->audio_codec) buf_puts(&out, ",\"needAudio\":false");
    buf_puts(&out, "}}]}");
    return buf_cstr(&out);
}
