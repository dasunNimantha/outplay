/* outplay-vdec: decodes 10-bit H.264 for Outplay in a 64-bit process (src/player/video_helper_protocol.h
 * says why and how). Started by src/player/video_decoder.c with the socket on fd 3 and the frames'
 * shared memory on fd 4; exits when the socket closes or Outplay dies.
 *   outplay-vdec <parent pid> */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>

#include "../player/video_frames.h"
#include "../player/video_helper_protocol.h"

static const int helper_socket = VIDEO_HELPER_SOCKET_FD;

static AVCodecContext *decoder;
static long pictures_until_death = -1; /* OUTPLAY_VDEC_DIE_AFTER, for the tests: dies as if killed */
static AVFrame *picture;
static uint8_t *frames_memory;
static uint32_t slot_count, frame_width, frame_height;

static void read_all_or_exit(void *buffer, size_t length) {
    uint8_t *bytes = buffer;
    while (length > 0) {
        ssize_t got = recv(helper_socket, bytes, length, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) exit(0); /* Outplay closed the socket, or is gone */
        bytes += got, length -= (size_t)got;
    }
}

static void write_all_or_exit(const void *buffer, size_t length) {
    const uint8_t *bytes = buffer;
    while (length > 0) {
        ssize_t written = send(helper_socket, bytes, length, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) exit(0);
        bytes += written, length -= (size_t)written;
    }
}

static void reply(uint32_t type, const void *body, uint32_t size) {
    VhHeader header = {.type = type, .size = size};
    write_all_or_exit(&header, sizeof header);
    if (size) write_all_or_exit(body, size);
}

/* Reads exactly `expected` bytes of body, skipping anything longer (a newer Outplay's extra fields). */
static void read_body(const VhHeader *header, void *body, uint32_t expected) {
    if (expected) memset(body, 0, expected);
    uint32_t wanted = header->size < expected ? header->size : expected;
    read_all_or_exit(body, wanted);
    for (uint32_t left = header->size - wanted; left > 0;) {
        uint8_t discard[256];
        uint32_t chunk = left < sizeof discard ? left : (uint32_t)sizeof discard;
        read_all_or_exit(discard, chunk);
        left -= chunk;
    }
}

static void apply_discard(const VhHeader *header) {
    VhDiscard discard;
    read_body(header, &discard, sizeof discard);
    decoder->skip_loop_filter = discard.skip_loop_filter_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    decoder->skip_frame = discard.skip_frame_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
}

static uint32_t picture_format(int format) {
    if (format == AV_PIX_FMT_YUV420P10LE) return VH_FORMAT_420_10BIT;
    if (format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P) return VH_FORMAT_420_8BIT;
    return VH_FORMAT_OTHER;
}

static void convert_into(uint32_t slot) {
    VideoFrameLayout layout = video_frame_layout((int)frame_width, (int)frame_height, (int)slot_count);
    uint8_t *luma = frames_memory + layout.slot_bytes * slot, *chroma = luma + layout.chroma_offset;
    const uint8_t *planes[3] = {picture->data[0], picture->data[1], picture->data[2]};
    const int strides[3] = {picture->linesize[0], picture->linesize[1], picture->linesize[2]};
    video_frame_convert(planes, strides, picture->format == AV_PIX_FMT_YUV420P10LE, (int)frame_width,
                        (int)frame_height, luma, chroma);
}

/* Offers the decoded picture and waits for Outplay's answer. */
static void offer_picture(void) {
    VhPicture offer = {.timestamp = picture->best_effort_timestamp == AV_NOPTS_VALUE ? VH_NO_TIMESTAMP
                                                                                     : picture->best_effort_timestamp,
                       .width = (uint32_t)picture->width, .height = (uint32_t)picture->height,
                       .format = picture_format(picture->format)};
    if (pictures_until_death >= 0 && pictures_until_death-- == 0) raise(SIGKILL);
    reply(VH_PICTURE, &offer, sizeof offer);
    for (;;) {
        VhHeader header;
        read_all_or_exit(&header, sizeof header);
        if (header.type == VH_DISCARD) {
            apply_discard(&header);
            continue;
        }
        if (header.type == VH_CONVERT) {
            VhSlot slot;
            read_body(&header, &slot, sizeof slot);
            /* Outplay only converts pictures that fit the frames it set up */
            bool fits = slot.slot < slot_count && offer.format != VH_FORMAT_OTHER && offer.width >= frame_width &&
                        offer.height >= frame_height;
            if (fits) convert_into(slot.slot);
            reply(VH_CONVERTED, NULL, 0);
        } else {
            read_body(&header, NULL, 0);
        }
        break; /* VH_CONVERT or VH_SKIP */
    }
    av_frame_unref(picture);
}

static void decode_packet(const VhHeader *header) {
    VhPacket message;
    if (header->size < sizeof message) exit(1);
    read_all_or_exit(&message, sizeof message);
    if (header->size - sizeof message != message.size) exit(1);
    AVPacket *packet = NULL;
    if (!(message.flags & VH_PACKET_END)) {
        packet = av_packet_alloc();
        if (!packet || av_new_packet(packet, (int)message.size) < 0) exit(1);
        read_all_or_exit(packet->data, message.size);
        packet->pts = message.pts == VH_NO_TIMESTAMP ? AV_NOPTS_VALUE : message.pts;
        packet->dts = message.dts == VH_NO_TIMESTAMP ? AV_NOPTS_VALUE : message.dts;
        packet->duration = message.duration;
        if (message.flags & VH_PACKET_KEY) packet->flags |= AV_PKT_FLAG_KEY;
    }
    avcodec_send_packet(decoder, packet);
    av_packet_free(&packet);
    while (avcodec_receive_frame(decoder, picture) == 0) offer_picture();
    reply(VH_WANTS_INPUT, NULL, 0);
}

static bool open_decoder(const VhHeader *header, VhOpened *opened) {
    VhOpen message;
    if (header->size < sizeof message) return false;
    read_all_or_exit(&message, sizeof message);
    if (header->size - sizeof message != message.extradata_size) return false;
    uint8_t *extradata = av_mallocz(message.extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!extradata) return false;
    read_all_or_exit(extradata, message.extradata_size);
    opened->protocol = VIDEO_HELPER_PROTOCOL;
    if (message.protocol != VIDEO_HELPER_PROTOCOL || message.slot_count == 0 || message.slot_count > 64) return false;

    slot_count = message.slot_count, frame_width = message.frame_width, frame_height = message.frame_height;
    size_t bytes = video_frame_layout((int)frame_width, (int)frame_height, (int)slot_count).total_bytes;
    frames_memory = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, VIDEO_HELPER_FRAMES_FD, 0);
    if (frames_memory == MAP_FAILED) return false;
    close(VIDEO_HELPER_FRAMES_FD);

    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    decoder = codec ? avcodec_alloc_context3(codec) : NULL;
    picture = av_frame_alloc();
    if (!decoder || !picture) return false;
    decoder->width = decoder->coded_width = (int)message.width;
    decoder->height = decoder->coded_height = (int)message.height;
    decoder->profile = message.profile, decoder->level = message.level;
    decoder->extradata = extradata, decoder->extradata_size = (int)message.extradata_size;
    decoder->thread_count = (int)message.threads;
    decoder->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if (avcodec_open2(decoder, codec, NULL) < 0) return false;
    snprintf(opened->decoder, sizeof opened->decoder, "%s", LIBAVCODEC_IDENT);
    return true;
}

int main(int argc, char **argv) {
    /* dies with Outplay; if it is already gone, there is no one to decode for */
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (argc < 2 || getppid() != (pid_t)atoi(argv[1])) return 1;
    signal(SIGPIPE, SIG_IGN);
    long open_max = sysconf(_SC_OPEN_MAX);
    if (open_max < 0 || open_max > 65536) open_max = 65536;
    for (int fd = VIDEO_HELPER_FRAMES_FD + 1; fd < open_max; fd++) close(fd); /* Outplay's, inherited */
    av_log_set_level(AV_LOG_QUIET);
    const char *die_after = getenv("OUTPLAY_VDEC_DIE_AFTER");
    if (die_after) pictures_until_death = atol(die_after);

    VhHeader header;
    read_all_or_exit(&header, sizeof header);
    VhOpened opened = {0};
    if (header.type != VH_OPEN) return 1;
    opened.ok = open_decoder(&header, &opened);
    reply(VH_OPENED, &opened, sizeof opened);
    if (!opened.ok) return 1;

    for (;;) {
        read_all_or_exit(&header, sizeof header);
        switch (header.type) {
        case VH_PACKET: decode_packet(&header); break;
        case VH_FLUSH:
            read_body(&header, NULL, 0);
            avcodec_flush_buffers(decoder);
            break;
        case VH_DISCARD: apply_discard(&header); break;
        default: read_body(&header, NULL, 0); break; /* nothing offered: a stray answer */
        }
    }
}
