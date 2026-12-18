#include "thumbnail.h"

#include "../core/util.h"
#include "media_open.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Far enough in to be past titles and black frames, near enough to keep the seek short. */
#define POSITION_FRACTION 0.1
#define POSITION_MAX_SECONDS 300
#define MAX_VIDEO_PACKETS 300 /* this many video packets without a picture gives up */

static int decode_packet(AVCodecContext *decoder, const AVPacket *packet, AVFrame *frame) {
    int err = avcodec_send_packet(decoder, packet);
    if (err < 0 && err != AVERROR(EAGAIN)) return err;
    return avcodec_receive_frame(decoder, frame);
}

static unsigned char *scale_to_rgba(const AVFrame *frame, double aspect, int max_w, int max_h, int *w, int *h) {
    double box = (double)max_w / max_h;
    *w = aspect > box ? max_w : (int)(max_h * aspect + 0.5);
    *h = aspect > box ? (int)(max_w / aspect + 0.5) : max_h;
    if (*w < 1 || *h < 1) return NULL;
    struct SwsContext *scaler = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format, *w, *h, AV_PIX_FMT_RGBA,
                                               SWS_BILINEAR, NULL, NULL, NULL);
    if (!scaler) return NULL;
    unsigned char *rgba = aligned_malloc((size_t)*w * *h * 4);
    uint8_t *planes[1] = {rgba};
    int strides[1] = {*w * 4};
    sws_scale(scaler, (const uint8_t *const *)frame->data, frame->linesize, 0, frame->height, planes, strides);
    sws_freeContext(scaler);
    return rgba;
}

unsigned char *thumbnail_grab(const char *path, int max_w, int max_h, int *w, int *h, char *error, size_t error_size) {
    AVFormatContext *format = NULL;
    AVCodecContext *decoder = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    unsigned char *rgba = NULL;
    snprintf(error, error_size, "no picture");
    if (media_open(&format, path, NULL) < 0) {
        snprintf(error, error_size, "can't open");
        goto done;
    }
    /* Matroska and MP4 headers describe their streams; other formats need a short probe */
    const char *name = format->iformat->name;
    if (!strstr(name, "matroska") && !strstr(name, "mov")) {
        format->probesize = 2 << 20;
        format->max_analyze_duration = AV_TIME_BASE;
        avformat_find_stream_info(format, NULL);
    }
    AVStream *cover = NULL, *video = NULL;
    for (unsigned i = 0; i < format->nb_streams; i++) {
        AVStream *stream = format->streams[i];
        if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) continue;
        if (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) {
            if (!cover) cover = stream;
        } else if (!video) {
            video = stream;
        }
    }
    AVStream *source = cover ? cover : video;
    if (!source) goto done;
    const AVCodec *codec = avcodec_find_decoder(source->codecpar->codec_id);
    if (!codec) {
        snprintf(error, error_size, "no decoder for %s", avcodec_get_name(source->codecpar->codec_id));
        goto done;
    }
    decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(decoder, source->codecpar);
    decoder->thread_count = 1;
    decoder->skip_frame = AVDISCARD_NONKEY;      /* keyframes only: no reference frames to keep */
    decoder->skip_loop_filter = AVDISCARD_ALL;   /* a little blur is invisible at thumbnail size */
    if (avcodec_open2(decoder, codec, NULL) < 0) goto done;

    bool got = false;
    if (cover) {
        got = decode_packet(decoder, &cover->attached_pic, frame) == 0;
        if (!got) got = decode_packet(decoder, NULL, frame) == 0;
    } else {
        double seconds = format->duration > 0 ? format->duration / (double)AV_TIME_BASE * POSITION_FRACTION : 0;
        if (seconds > POSITION_MAX_SECONDS) seconds = POSITION_MAX_SECONDS;
        if (seconds > 1) av_seek_frame(format, -1, (int64_t)(seconds * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
        for (unsigned i = 0; i < format->nb_streams; i++)
            if (format->streams[i] != video) format->streams[i]->discard = AVDISCARD_ALL;
        for (int packets = 0; !got && packets < MAX_VIDEO_PACKETS && av_read_frame(format, packet) >= 0;) {
            if (packet->stream_index == video->index) {
                got = decode_packet(decoder, packet, frame) == 0;
                packets++;
            }
            av_packet_unref(packet);
        }
        if (!got) got = decode_packet(decoder, NULL, frame) == 0; /* a picture still inside the decoder */
    }
    if (!got) goto done;
    AVRational sar = source->codecpar->sample_aspect_ratio;
    double aspect = (double)frame->width / frame->height * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0);
    rgba = scale_to_rgba(frame, aspect, max_w, max_h, w, h);
done:
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    media_close(&format);
    return rgba;
}
