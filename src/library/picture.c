#define _GNU_SOURCE
#include "picture.h"

#include <dlfcn.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libswscale/swscale.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../core/util.h"
#include "media_open.h"
#include "vfs.h"

#define STBI_NO_STDIO
#include "../../third_party/stb_image.h"

/* A decoded picture this large (in pixels) is refused: 60 MP is 240 MB of RGBA. */
#define MAX_PIXELS (60LL * 1000 * 1000)

static bool has_extension(const char *name, const char *const *extensions, size_t count) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    for (size_t i = 0; i < count; i++)
        if (strcasecmp(dot + 1, extensions[i]) == 0) return true;
    return false;
}

static const char *const FFMPEG_PHOTOS[] = {"jpg", "jpeg", "jpe", "webp", "tif", "tiff", "heic", "heif", "avif"};
static const char *const STB_PHOTOS[] = {"png", "gif", "bmp"};

bool picture_is_photo(const char *name) {
    return has_extension(name, FFMPEG_PHOTOS, ARRAY_LEN(FFMPEG_PHOTOS)) || has_extension(name, STB_PHOTOS, ARRAY_LEN(STB_PHOTOS));
}

bool picture_is_pdf(const char *name) { return has_extension(name, (const char *const[]){"pdf"}, 1); }

/* ---- EXIF orientation (JPEG APP1 → TIFF IFD0 tag 0x0112) */

static unsigned read16(const unsigned char *p, bool little) { return little ? p[0] | p[1] << 8 : p[0] << 8 | p[1]; }
static uint32_t read32(const unsigned char *p, bool little) {
    return little ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24
                  : (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static int jpeg_orientation(const unsigned char *data, size_t size) {
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) return 1;
    for (size_t i = 2; i + 4 <= size;) {
        if (data[i] != 0xFF) return 1;
        unsigned marker = data[i + 1];
        if (marker == 0xD9 || marker == 0xDA) return 1; /* end, or the image data: no EXIF before it */
        size_t length = (size_t)data[i + 2] << 8 | data[i + 3];
        if (marker == 0xE1 && length >= 16 && i + 2 + length <= size && memcmp(data + i + 4, "Exif\0\0", 6) == 0) {
            const unsigned char *tiff = data + i + 10;
            size_t tiff_size = length - 8;
            bool little = tiff[0] == 'I';
            uint32_t ifd = read32(tiff + 4, little);
            if (ifd > tiff_size - 2) return 1;
            unsigned count = read16(tiff + ifd, little);
            for (unsigned k = 0; k < count; k++) {
                size_t at = ifd + 2 + (size_t)k * 12;
                if (at + 12 > tiff_size) break;
                if (read16(tiff + at, little) == 0x0112) {
                    unsigned value = read16(tiff + at + 8, little);
                    return value >= 1 && value <= 8 ? (int)value : 1;
                }
            }
            return 1;
        }
        i += 2 + length;
    }
    return 1;
}

static bool swaps_sides(int orientation) { return orientation >= 5; }

/* Turns pixels upright: orientations 2-8 are flips and quarter turns (EXIF 2.3). */
static unsigned char *apply_orientation(unsigned char *rgba, int *w, int *h, int orientation) {
    if (orientation <= 1) return rgba;
    int sw = *w, sh = *h, nw = swaps_sides(orientation) ? sh : sw, nh = swaps_sides(orientation) ? sw : sh;
    uint32_t *out = aligned_malloc((size_t)nw * nh * 4);
    const uint32_t *in = (const uint32_t *)rgba;
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++) {
            int sx, sy;
            switch (orientation) {
            case 2: sx = sw - 1 - x, sy = y; break;
            case 3: sx = sw - 1 - x, sy = sh - 1 - y; break;
            case 4: sx = x, sy = sh - 1 - y; break;
            case 5: sx = y, sy = x; break;
            case 6: sx = y, sy = sh - 1 - x; break;
            case 7: sx = sw - 1 - y, sy = sh - 1 - x; break;
            default: sx = sw - 1 - y, sy = x; break; /* 8 */
            }
            out[(size_t)y * nw + x] = in[(size_t)sy * sw + sx];
        }
    free(rgba);
    *w = nw, *h = nh;
    return (unsigned char *)out;
}

/* ---- scaling */

static void fit_size(int w, int h, int max_w, int max_h, int *out_w, int *out_h) {
    double scale = MIN(1.0, MIN((double)max_w / w, (double)max_h / h));
    *out_w = MAX(1, (int)(w * scale + 0.5)), *out_h = MAX(1, (int)(h * scale + 0.5));
}

static unsigned char *scale_rgba(const unsigned char *rgba, int w, int h, int stride, int out_w, int out_h) {
    struct SwsContext *sws = sws_getContext(w, h, AV_PIX_FMT_RGBA, out_w, out_h, AV_PIX_FMT_RGBA, SWS_AREA, NULL, NULL, NULL);
    if (!sws) return NULL;
    unsigned char *out = aligned_malloc((size_t)out_w * out_h * 4);
    const uint8_t *src[1] = {rgba};
    int src_stride[1] = {stride}, dst_stride[1] = {out_w * 4};
    uint8_t *dst[1] = {out};
    sws_scale(sws, src, src_stride, 0, h, dst, dst_stride);
    sws_freeContext(sws);
    return out;
}

/* A converter from the decoded picture to RGBA that knows its colours: full range (most photos,
   which swscale assumes only for the deprecated yuvj formats) and its matrix (BT.709 or BT.601). */
static struct SwsContext *rgba_converter(struct SwsContext *reused, const AVFrame *frame, int out_w, int out_h) {
    struct SwsContext *sws = sws_getCachedContext(reused, frame->width, frame->height, frame->format, out_w, out_h,
                                                  AV_PIX_FMT_RGBA, SWS_AREA, NULL, NULL, NULL);
    if (!sws) return NULL;
    int *in_table, *out_table, in_full, out_full, brightness, contrast, saturation;
    if (sws_getColorspaceDetails(sws, &in_table, &in_full, &out_table, &out_full, &brightness, &contrast, &saturation) >= 0) {
        if (frame->colorspace != AVCOL_SPC_UNSPECIFIED && frame->colorspace != AVCOL_SPC_RGB)
            in_table = (int *)sws_getCoefficients(frame->colorspace);
        if (frame->color_range == AVCOL_RANGE_JPEG) in_full = 1;
        sws_setColorspaceDetails(sws, in_table, in_full, out_table, out_full, brightness, contrast, saturation);
    }
    return sws;
}

/* ---- HEIF and AVIF: rotation, and pictures stored as a grid of tiles */

/* HEIF's own rotation and mirroring (irot, imir) as FFmpeg gives them, as the EXIF orientation code
   apply_orientation takes; 1 when there is none (or this FFmpeg can't say: before 6.1). */
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 30, 100)
static int display_matrix_orientation(const AVPacketSideData *side_data, int count) {
    const AVPacketSideData *matrix = av_packet_side_data_get(side_data, count, AV_PKT_DATA_DISPLAYMATRIX);
    if (!matrix || matrix->size < 9 * 4) return 1;
    const int32_t *values = (const int32_t *)matrix->data;
    double rotation = av_display_rotation_get(values); /* counter-clockwise, as it should be turned */
    if (rotation != rotation) return 1;
    int quarter = ((int)lround(-rotation / 90.0) % 4 + 4) % 4; /* clockwise quarter turns */
    bool mirrored = (int64_t)values[0] * values[4] - (int64_t)values[1] * values[3] < 0;
    /* a mirror reads as a half turn plus a vertical flip: a left-right mirror (2) is quarter 2 */
    static const int TURNED[4] = {1, 6, 3, 8}, MIRRORED[4] = {4, 5, 2, 7};
    return mirrored ? MIRRORED[quarter] : TURNED[quarter];
}

static int stream_orientation(const AVStream *stream) {
    return display_matrix_orientation(stream->codecpar->coded_side_data, stream->codecpar->nb_coded_side_data);
}
#else
static int stream_orientation(const AVStream *stream) { return (void)stream, 1; }
#endif

static void fit_size(int w, int h, int max_w, int max_h, int *out_w, int *out_h);

#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(60, 22, 100)
#define HAVE_TILE_GRIDS 1

static AVStream *group_stream(const AVStreamGroup *group, unsigned index) {
#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(63, 10, 100)
    if (index >= group->nb_entries || group->entries[index]->type != AV_STREAM_GROUP_ENTRY_STREAM) return NULL;
    return group->entries[index]->stream;
#else
    return index < group->nb_streams ? group->streams[index] : NULL;
#endif
}

static int group_orientation(const AVStreamGroup *group) {
#if LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(63, 10, 100)
    return display_matrix_orientation(group->coded_side_data, group->nb_coded_side_data);
#elif LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(61, 9, 100)
    return display_matrix_orientation(group->params.tile_grid->coded_side_data, group->params.tile_grid->nb_coded_side_data);
#else
    return (void)group, 1;
#endif
}

/* The grid that is the picture itself: a HEIF can also hold others (a gain map, a thumbnail). The
   primary image is the one marked default; a single default picture means it isn't a grid. */
static const AVStreamGroup *tile_grid(const AVFormatContext *format) {
    const AVStreamGroup *first = NULL;
    for (unsigned i = 0; i < format->nb_stream_groups; i++) {
        const AVStreamGroup *group = format->stream_groups[i];
        if (group->type != AV_STREAM_GROUP_PARAMS_TILE_GRID) continue;
        if (group->disposition & AV_DISPOSITION_DEFAULT) return group;
        if (!first) first = group;
    }
    for (unsigned i = 0; first && i < format->nb_streams; i++)
        if (format->streams[i]->disposition & AV_DISPOSITION_DEFAULT) return NULL;
    return first;
}

/* Scales one decoded tile into its place in the fitted picture (the grid is cropped by its offsets);
   *sws is kept for the next tile, which is usually the same size. */
static void draw_tile(const AVFrame *tile, const AVStreamGroupTileGrid *grid, unsigned position, double scale,
                      unsigned char *canvas, int w, int h, struct SwsContext **sws) {
    double left = (grid->offsets[position].horizontal - grid->horizontal_offset) * scale;
    double top = (grid->offsets[position].vertical - grid->vertical_offset) * scale;
    int x0 = (int)lround(left), y0 = (int)lround(top);
    int x1 = (int)lround(left + tile->width * scale), y1 = (int)lround(top + tile->height * scale);
    int from = MAX(0, x0), to = MIN(w, x1);
    if (x1 <= x0 || y1 <= y0 || to <= from || y1 <= 0 || y0 >= h) return;
    unsigned char *scaled = aligned_malloc((size_t)(x1 - x0) * (y1 - y0) * 4);
    *sws = rgba_converter(*sws, tile, x1 - x0, y1 - y0);
    if (*sws && scaled) {
        uint8_t *dst[1] = {scaled};
        int dst_stride[1] = {(x1 - x0) * 4};
        sws_scale(*sws, (const uint8_t *const *)tile->data, tile->linesize, 0, tile->height, dst, dst_stride);
        for (int row = MAX(0, y0); row < MIN(h, y1); row++)
            memcpy(canvas + ((size_t)row * w + from) * 4, scaled + ((size_t)(row - y0) * (x1 - x0) + (from - x0)) * 4,
                   (size_t)(to - from) * 4);
    }
    free(scaled);
}

/* Draws a decoded tile at every position its stream fills (one stream can fill several). */
static unsigned draw_tile_everywhere(const AVFrame *tile, int stream_index, const AVStreamGroup *group, double scale,
                                     unsigned char *canvas, int w, int h, bool *drawn, struct SwsContext **sws) {
    const AVStreamGroupTileGrid *grid = group->params.tile_grid;
    unsigned count = 0;
    for (unsigned i = 0; i < grid->nb_tiles; i++) {
        AVStream *stream = group_stream(group, grid->offsets[i].idx);
        if (drawn[i] || !stream || stream->index != stream_index) continue;
        draw_tile(tile, grid, i, scale, canvas, w, h, sws);
        drawn[i] = true;
        count++;
    }
    return count;
}

/* Each tile is decoded and scaled straight into its place in the fitted picture, so a 12 MP photo
   never needs a full-size canvas. */
static unsigned char *decode_tile_grid(AVFormatContext *format, const AVStreamGroup *group, int max_w, int max_h, int *w,
                                       int *h, int *full_w, int *full_h, char *error, size_t error_size) {
    const AVStreamGroupTileGrid *grid = group->params.tile_grid;
    AVStream *first = group_stream(group, 0);
    if (!first || grid->width <= 0 || grid->height <= 0 || (long long)grid->width * grid->height > MAX_PIXELS) {
        snprintf(error, error_size, "unreadable size");
        return NULL;
    }
    *full_w = grid->width, *full_h = grid->height;
    fit_size(grid->width, grid->height, max_w, max_h, w, h);
    double scale = (double)*w / grid->width;
    const AVCodec *codec = avcodec_find_decoder(first->codecpar->codec_id);
    AVCodecContext *decoder = codec ? avcodec_alloc_context3(codec) : NULL;
    unsigned char *canvas = aligned_malloc((size_t)*w * *h * 4);
    bool *drawn = calloc(grid->nb_tiles, sizeof *drawn);
    int *pending = calloc(grid->nb_tiles + 1, sizeof *pending); /* streams sent, their pictures not yet out */
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    struct SwsContext *sws = NULL;
    unsigned positions_drawn = 0, pending_count = 0;
    if (!canvas || !drawn || !pending || !packet || !frame) {
        snprintf(error, error_size, "out of memory");
        goto done;
    }
    if (decoder) {
        decoder->thread_count = 1; /* one picture at a time: threads would only add buffers */
        decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
    }
    if (!decoder || avcodec_parameters_to_context(decoder, first->codecpar) < 0 || avcodec_open2(decoder, codec, NULL) < 0) {
        snprintf(error, error_size, "can't decode it");
        goto done;
    }
    memset(canvas, 0, (size_t)*w * *h * 4);
    bool end = false;
    while (positions_drawn < grid->nb_tiles && !end) {
        end = av_read_frame(format, packet) < 0;
        if (end) {
            avcodec_send_packet(decoder, NULL); /* the pictures still held */
        } else {
            bool in_grid = false;
            for (unsigned i = 0; i < grid->nb_tiles && !in_grid; i++) {
                AVStream *stream = group_stream(group, grid->offsets[i].idx);
                in_grid = stream && stream->index == packet->stream_index;
            }
            bool sent = in_grid && pending_count <= grid->nb_tiles && avcodec_send_packet(decoder, packet) >= 0;
            if (sent) pending[pending_count++] = packet->stream_index;
            av_packet_unref(packet);
            if (!sent) continue;
        }
        while (pending_count > 0 && avcodec_receive_frame(decoder, frame) == 0) {
            int stream_index = pending[0];
            memmove(pending, pending + 1, --pending_count * sizeof *pending);
            positions_drawn += draw_tile_everywhere(frame, stream_index, group, scale, canvas, *w, *h, drawn, &sws);
            av_frame_unref(frame);
        }
    }
    if (!positions_drawn) snprintf(error, error_size, "no picture in it");
done:
    sws_freeContext(sws);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    free(drawn);
    free(pending);
    if (!positions_drawn) {
        free(canvas);
        return NULL;
    }
    return canvas;
}
#endif

/* ---- FFmpeg (JPEG, WebP, TIFF, HEIC, AVIF) */

/* max_w x max_h: the box for the picture as shown. *orientation: in, the EXIF one (JPEG); out, the
   picture's own rotation when it has one (HEIF, AVIF). It is decoded fitted to the box turned the
   way the picture is stored. */
static unsigned char *decode_ffmpeg(const char *path, int max_w, int max_h, int *w, int *h, int *full_w, int *full_h,
                                    int *orientation, char *error, size_t error_size) {
    AVFormatContext *format = NULL;
    if (media_open(&format, path, NULL) < 0) {
        snprintf(error, error_size, "can't open");
        return NULL;
    }
    unsigned char *result = NULL;
    AVCodecContext *decoder = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    if (avformat_find_stream_info(format, NULL) < 0 || format->nb_streams < 1) {
        snprintf(error, error_size, "not a picture");
        goto done;
    }
#ifdef HAVE_TILE_GRIDS
    const AVStreamGroup *grid = tile_grid(format);
    if (grid) {
        *orientation = group_orientation(grid);
        bool turned = swaps_sides(*orientation);
        result = decode_tile_grid(format, grid, turned ? max_h : max_w, turned ? max_w : max_h, w, h, full_w, full_h, error,
                                  error_size);
        goto done;
    }
#endif
    /* the picture itself, not a thumbnail or depth map beside it (HEIF, AVIF) */
    int best = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    AVStream *stream = format->streams[best >= 0 ? best : 0];
    int own_orientation = stream_orientation(stream);
    if (own_orientation != 1) *orientation = own_orientation;
    if (swaps_sides(*orientation)) {
        int swap = max_w;
        max_w = max_h, max_h = swap;
    }
    const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec || !(decoder = avcodec_alloc_context3(codec)) || avcodec_parameters_to_context(decoder, stream->codecpar) < 0) {
        snprintf(error, error_size, "no decoder for it");
        goto done;
    }
    int width = stream->codecpar->width, height = stream->codecpar->height;
    /* JPEG may be larger: it decodes at a fraction of its size (below); the others at full size */
    long long pixel_limit = codec->id == AV_CODEC_ID_MJPEG ? 4 * MAX_PIXELS : MAX_PIXELS;
    if (width <= 0 || height <= 0 || (long long)width * height > pixel_limit) {
        snprintf(error, error_size, "unreadable size");
        goto done;
    }
    *full_w = width, *full_h = height;
    int target_w, target_h;
    fit_size(width, height, max_w, max_h, &target_w, &target_h);
    /* JPEG decodes straight to 1/2, 1/4 or 1/8 size: far less memory and time for a big photo */
    if (codec->id == AV_CODEC_ID_MJPEG)
        while (decoder->lowres < MIN(3, codec->max_lowres) && (width >> (decoder->lowres + 1)) >= target_w &&
               (height >> (decoder->lowres + 1)) >= target_h)
            decoder->lowres++;
    /* one picture: frame threads would only add buffers, slices can still share the work */
    decoder->thread_count = 2;
    decoder->thread_type = FF_THREAD_SLICE;
    if (avcodec_open2(decoder, codec, NULL) < 0) {
        snprintf(error, error_size, "can't decode it");
        goto done;
    }
    bool got = false;
    while (!got && av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == stream->index && avcodec_send_packet(decoder, packet) >= 0)
            got = avcodec_receive_frame(decoder, frame) == 0;
        av_packet_unref(packet);
    }
    if (!got && avcodec_send_packet(decoder, NULL) >= 0) got = avcodec_receive_frame(decoder, frame) == 0;
    if (!got) {
        snprintf(error, error_size, "no picture in it");
        goto done;
    }
    fit_size(frame->width, frame->height, max_w, max_h, w, h);
    struct SwsContext *sws = rgba_converter(NULL, frame, *w, *h);
    if (!sws) {
        snprintf(error, error_size, "can't convert it");
        goto done;
    }
    result = aligned_malloc((size_t)*w * *h * 4);
    if (!result) {
        sws_freeContext(sws);
        snprintf(error, error_size, "out of memory");
        goto done;
    }
    uint8_t *dst[1] = {result};
    int dst_stride[1] = {*w * 4};
    sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0, frame->height, dst, dst_stride);
    sws_freeContext(sws);
done:
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    media_close(&format);
    return result;
}

/* ---- stb_image (PNG, GIF, BMP; JPEG when FFmpeg couldn't) */

static unsigned char *decode_stb(const unsigned char *bytes, size_t size, int max_w, int max_h, int *w, int *h, int *full_w,
                                 int *full_h, char *error, size_t error_size) {
    int width, height, channels;
    if (!stbi_info_from_memory(bytes, (int)size, &width, &height, &channels)) {
        snprintf(error, error_size, "not a picture");
        return NULL;
    }
    if ((long long)width * height > MAX_PIXELS) {
        snprintf(error, error_size, "too large (%d x %d)", width, height);
        return NULL;
    }
    unsigned char *pixels = stbi_load_from_memory(bytes, (int)size, &width, &height, &channels, 4);
    if (!pixels) {
        snprintf(error, error_size, "can't decode it");
        return NULL;
    }
    *full_w = width, *full_h = height;
    fit_size(width, height, max_w, max_h, w, h);
    if (*w == width && *h == height) return pixels;
    unsigned char *aligned = aligned_malloc((size_t)width * height * 4); /* swscale reads it with NEON too */
    unsigned char *scaled = NULL;
    if (aligned) {
        memcpy(aligned, pixels, (size_t)width * height * 4);
        scaled = scale_rgba(aligned, width, height, width * 4, *w, *h);
        free(aligned);
    }
    stbi_image_free(pixels);
    if (!scaled) snprintf(error, error_size, "can't scale it");
    return scaled;
}

unsigned char *picture_load(const char *path, int max_w, int max_h, int *w, int *h, int *full_w, int *full_h, char *error,
                            size_t error_size) {
    int ignored_w, ignored_h;
    if (!full_w) full_w = &ignored_w;
    if (!full_h) full_h = &ignored_h;
    size_t size = 0;
    unsigned char *bytes = NULL;
    int orientation = 1;
    bool ffmpeg = has_extension(path, FFMPEG_PHOTOS, ARRAY_LEN(FFMPEG_PHOTOS));
    if (!ffmpeg || has_extension(path, (const char *const[]){"jpg", "jpeg", "jpe"}, 3)) {
        bytes = (unsigned char *)any_file_read(path, &size);
        if (!bytes) {
            snprintf(error, error_size, "can't read the file");
            return NULL;
        }
        orientation = jpeg_orientation(bytes, size);
    }
    unsigned char *rgba = ffmpeg ? decode_ffmpeg(path, max_w, max_h, w, h, full_w, full_h, &orientation, error, error_size) : NULL;
    /* a sideways photo is fitted after turning: its box is the other way round while decoding */
    int box_w = swaps_sides(orientation) ? max_h : max_w, box_h = swaps_sides(orientation) ? max_w : max_h;
    if (!rgba && bytes) rgba = decode_stb(bytes, size, box_w, box_h, w, h, full_w, full_h, error, error_size);
    free(bytes);
    if (rgba && swaps_sides(orientation)) {
        int swap = *full_w;
        *full_w = *full_h, *full_h = swap;
    }
    return rgba ? apply_orientation(rgba, w, h, orientation) : NULL;
}

/* ---- PDF through the TV's PDFium */

typedef void *Handle;

static struct {
    pthread_once_t once;
    bool ok;
    void (*init)(void);
    Handle (*load_document)(const char *path, const char *password);
    Handle (*load_memory_document)(const void *data, int size, const char *password);
    unsigned long (*last_error)(void);
    int (*page_count)(Handle document);
    int (*page_size)(Handle document, int page, double *width, double *height);
    Handle (*load_page)(Handle document, int page);
    void (*close_page)(Handle page);
    void (*close_document)(Handle document);
    Handle (*bitmap_create)(int w, int h, int alpha);
    void (*bitmap_fill)(Handle bitmap, int left, int top, int w, int h, unsigned long argb);
    void *(*bitmap_buffer)(Handle bitmap);
    int (*bitmap_stride)(Handle bitmap);
    void (*bitmap_destroy)(Handle bitmap);
    void (*render)(Handle bitmap, Handle page, int x, int y, int w, int h, int rotate, int flags);
} g_pdfium = {.once = PTHREAD_ONCE_INIT};

static pthread_mutex_t g_pdf_lock = PTHREAD_MUTEX_INITIALIZER;

#define FPDF_ANNOT 0x01

static void load_pdfium(void) {
    void *library = dlopen("libpdfium.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library) library = dlopen("libpdfium.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) return;
#define FIND(field, name) *(void **)&g_pdfium.field = dlsym(library, name)
    FIND(init, "FPDF_InitLibrary");
    FIND(load_document, "FPDF_LoadDocument");
    FIND(load_memory_document, "FPDF_LoadMemDocument");
    FIND(last_error, "FPDF_GetLastError");
    FIND(page_count, "FPDF_GetPageCount");
    FIND(page_size, "FPDF_GetPageSizeByIndex");
    FIND(load_page, "FPDF_LoadPage");
    FIND(close_page, "FPDF_ClosePage");
    FIND(close_document, "FPDF_CloseDocument");
    FIND(bitmap_create, "FPDFBitmap_Create");
    FIND(bitmap_fill, "FPDFBitmap_FillRect");
    FIND(bitmap_buffer, "FPDFBitmap_GetBuffer");
    FIND(bitmap_stride, "FPDFBitmap_GetStride");
    FIND(bitmap_destroy, "FPDFBitmap_Destroy");
    FIND(render, "FPDF_RenderPageBitmap");
#undef FIND
    g_pdfium.ok = g_pdfium.init && g_pdfium.load_document && g_pdfium.page_count && g_pdfium.page_size && g_pdfium.load_page &&
                  g_pdfium.close_page && g_pdfium.close_document && g_pdfium.bitmap_create && g_pdfium.bitmap_fill &&
                  g_pdfium.bitmap_buffer && g_pdfium.bitmap_stride && g_pdfium.bitmap_destroy && g_pdfium.render;
    if (g_pdfium.ok) g_pdfium.init();
}

bool pdf_available(void) {
    pthread_once(&g_pdfium.once, load_pdfium);
    return g_pdfium.ok;
}

struct PdfDocument {
    Handle handle;
    char *bytes; /* a PDF from a share is read into memory; PDFium reads it there until closed */
};

PdfDocument *pdf_open(const char *path, char *error, size_t error_size) {
    if (!pdf_available()) {
        snprintf(error, error_size, "This TV can't show PDFs");
        return NULL;
    }
    char *bytes = NULL;
    size_t size = 0;
    if (vfs_is_remote(path)) {
        if (!g_pdfium.load_memory_document || !(bytes = vfs_read_all(path, &size))) {
            snprintf(error, error_size, "Couldn't read the file");
            return NULL;
        }
    }
    pthread_mutex_lock(&g_pdf_lock);
    Handle handle = bytes ? g_pdfium.load_memory_document(bytes, (int)size, NULL) : g_pdfium.load_document(path, NULL);
    unsigned long reason = handle || !g_pdfium.last_error ? 0 : g_pdfium.last_error();
    pthread_mutex_unlock(&g_pdf_lock);
    if (!handle) {
        free(bytes);
        /* PDFium's errors: 2 file, 3 format, 4 password, 5 security */
        snprintf(error, error_size, reason == 4 ? "This PDF needs a password" : reason == 3 ? "This file isn't a readable PDF"
                                                : reason == 2                  ? "Couldn't read the file"
                                                                               : "Couldn't open this PDF");
        return NULL;
    }
    PdfDocument *document = malloc(sizeof *document);
    document->handle = handle;
    document->bytes = bytes;
    return document;
}

int pdf_page_count(PdfDocument *document) {
    pthread_mutex_lock(&g_pdf_lock);
    int count = g_pdfium.page_count(document->handle);
    pthread_mutex_unlock(&g_pdf_lock);
    return count;
}

bool pdf_page_size(PdfDocument *document, int page, double *width, double *height) {
    pthread_mutex_lock(&g_pdf_lock);
    bool ok = g_pdfium.page_size(document->handle, page, width, height) != 0;
    pthread_mutex_unlock(&g_pdf_lock);
    return ok && *width > 0 && *height > 0;
}

unsigned char *pdf_render(PdfDocument *document, int page, int w, int h) {
    if (w <= 0 || h <= 0 || (long long)w * h > MAX_PIXELS) return NULL;
    pthread_mutex_lock(&g_pdf_lock);
    unsigned char *rgba = NULL;
    Handle loaded = g_pdfium.load_page(document->handle, page);
    Handle bitmap = loaded ? g_pdfium.bitmap_create(w, h, 0) : NULL;
    if (bitmap) {
        g_pdfium.bitmap_fill(bitmap, 0, 0, w, h, 0xFFFFFFFFul);
        g_pdfium.render(bitmap, loaded, 0, 0, w, h, 0, FPDF_ANNOT);
        const unsigned char *bgrx = g_pdfium.bitmap_buffer(bitmap);
        int stride = g_pdfium.bitmap_stride(bitmap);
        rgba = aligned_malloc((size_t)w * h * 4);
        for (int y = 0; y < h; y++) {
            const unsigned char *in = bgrx + (size_t)y * stride;
            unsigned char *out = rgba + (size_t)y * w * 4;
            for (int x = 0; x < w; x++, in += 4, out += 4) out[0] = in[2], out[1] = in[1], out[2] = in[0], out[3] = 255;
        }
        g_pdfium.bitmap_destroy(bitmap);
    }
    if (loaded) g_pdfium.close_page(loaded);
    pthread_mutex_unlock(&g_pdf_lock);
    return rgba;
}

void pdf_close(PdfDocument *document) {
    if (!document) return;
    pthread_mutex_lock(&g_pdf_lock);
    g_pdfium.close_document(document->handle);
    pthread_mutex_unlock(&g_pdf_lock);
    free(document->bytes);
    free(document);
}

unsigned char *pdf_thumbnail(const char *path, int w, int h, char *error, size_t error_size) {
    PdfDocument *document = pdf_open(path, error, error_size);
    if (!document) return NULL;
    double page_w, page_h;
    unsigned char *canvas = NULL;
    if (pdf_page_size(document, 0, &page_w, &page_h)) {
        /* the page whole, on a quiet tile: cropping a page to the frame's shape would cut its text */
        int margin = h / 10, fit_w, fit_h;
        fit_size((int)(page_w * 4), (int)(page_h * 4), w - 2 * margin, h - 2 * margin, &fit_w, &fit_h);
        unsigned char *page = pdf_render(document, 0, fit_w, fit_h);
        if (page) {
            canvas = aligned_malloc((size_t)w * h * 4);
            for (long i = 0; i < (long)w * h; i++) canvas[i * 4] = 0x2A, canvas[i * 4 + 1] = 0x31, canvas[i * 4 + 2] = 0x50, canvas[i * 4 + 3] = 255;
            int left = (w - fit_w) / 2, top = (h - fit_h) / 2;
            for (int y = 0; y < fit_h; y++) memcpy(canvas + ((size_t)(top + y) * w + left) * 4, page + (size_t)y * fit_w * 4, (size_t)fit_w * 4);
            free(page);
        }
    }
    pdf_close(document);
    if (!canvas) snprintf(error, error_size, "couldn't draw its first page");
    return canvas;
}
