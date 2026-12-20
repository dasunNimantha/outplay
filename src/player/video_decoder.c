#define _GNU_SOURCE /* POSIX_SPAWN_USEVFORK */
#include "video_decoder.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../core/gpu_memory.h"
#include "../core/util.h"
#include "video_helper_protocol.h"

#define TAG "video"

/* The helper answers within one picture's decoding time; this long silent, it is stuck. Starting
   (loading the binary, opening FFmpeg) has a shorter limit: in-process decoding is the better bet. */
#define HELPER_ANSWER_TIMEOUT_MS 10000
#define HELPER_OPEN_TIMEOUT_MS 3000
#define HELPER_POLL_SLICE_MS 100
/* glibc before 2.27 (the webOS SDK has 2.12) has no wrapper, and its headers may lack the number */
#ifndef SYS_memfd_create
#if defined(__arm__)
#define SYS_memfd_create 385
#elif defined(__aarch64__)
#define SYS_memfd_create 279
#elif defined(__x86_64__)
#define SYS_memfd_create 319
#endif
#endif

extern char **environ;

struct VideoDecoder {
    AVCodecParameters *par;
    AVRational time_base;
    int threads;
    VideoFrameQueue *frames;
    bool frames_ready;
    bool skip_loop_filter_nonref, skip_frame_nonref;
    bool lost;   /* the helper died: not yet reported */
    bool broken; /* the helper died and decoding here couldn't start either */
    const volatile int *stop; /* set: waits on the helper give up */
    char description[96];

    /* in this process */
    AVCodecContext *local;
    AVFrame *picture;

    /* the helper */
    bool remote;
    pid_t helper_pid;
    int socket_fd;
    int frames_fd; /* the frames' shared memory: a dma-buf in GPU memory, or a memfd; -1 */
    bool frames_in_gpu_memory;
    uint8_t *shared_frames;
    size_t shared_bytes;
    bool remote_has_output; /* a packet was sent: pictures, then VH_WANTS_INPUT, are due */
};

/* ---- in this process */

static bool open_local(VideoDecoder *d) {
    const AVCodec *codec = avcodec_find_decoder(d->par->codec_id);
    d->local = codec ? avcodec_alloc_context3(codec) : NULL;
    if (!d->local || avcodec_parameters_to_context(d->local, d->par) < 0) return false;
    d->local->thread_count = d->threads;
    d->local->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    d->local->pkt_timebase = d->time_base;
    d->local->skip_loop_filter = d->skip_loop_filter_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    d->local->skip_frame = d->skip_frame_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    if (avcodec_open2(d->local, codec, NULL) < 0) return false;
    d->picture = av_frame_alloc();
    snprintf(d->description, sizeof d->description, "this process (%s)", LIBAVCODEC_IDENT);
    return d->picture != NULL;
}

static VideoPictureFormat local_format(int format) {
    if (format == AV_PIX_FMT_YUV420P10LE) return VIDEO_PICTURE_420_10BIT;
    if (format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P) return VIDEO_PICTURE_420_8BIT;
    return VIDEO_PICTURE_OTHER;
}

/* ---- the helper */

/* Waits for the socket in slices, so a stop isn't held up; false once stopped or timed out. */
static bool wait_socket(VideoDecoder *d, short events, int timeout_ms) {
    for (int waited_ms = 0;;) {
        struct pollfd ready = {.fd = d->socket_fd, .events = events};
        int polled = poll(&ready, 1, HELPER_POLL_SLICE_MS);
        if (polled < 0 && errno == EINTR) continue;
        if (polled < 0) return false;
        if (polled > 0) return true;
        if ((d->stop && *d->stop) || (waited_ms += HELPER_POLL_SLICE_MS) >= timeout_ms) return false;
    }
}

static bool write_all(VideoDecoder *d, const void *buffer, size_t length) {
    const uint8_t *bytes = buffer;
    while (length > 0) {
        if (!wait_socket(d, POLLOUT, HELPER_ANSWER_TIMEOUT_MS)) return false;
        ssize_t written = send(d->socket_fd, bytes, length, MSG_NOSIGNAL | MSG_DONTWAIT); /* dead: an error, not SIGPIPE */
        if (written < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (written <= 0) return false;
        bytes += written, length -= (size_t)written;
    }
    return true;
}

static bool send_message(VideoDecoder *d, uint32_t type, const void *body, uint32_t body_size, const void *data,
                         uint32_t data_size) {
    VhHeader header = {.type = type, .size = body_size + data_size};
    return write_all(d, &header, sizeof header) && (!body_size || write_all(d, body, body_size)) &&
           (!data_size || write_all(d, data, data_size));
}

static bool read_all(VideoDecoder *d, void *buffer, size_t length, int timeout_ms) {
    uint8_t *bytes = buffer;
    while (length > 0) {
        if (!wait_socket(d, POLLIN, timeout_ms)) return false;
        ssize_t got = recv(d->socket_fd, bytes, length, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        bytes += got, length -= (size_t)got;
    }
    return true;
}

/* The next message, its body read into `body` (up to body_capacity; any more is discarded). */
static bool read_message(VideoDecoder *d, uint32_t *type, void *body, uint32_t body_capacity, int timeout_ms) {
    VhHeader header;
    if (!read_all(d, &header, sizeof header, timeout_ms)) return false;
    *type = header.type;
    uint32_t wanted = header.size < body_capacity ? header.size : body_capacity;
    if (wanted && !read_all(d, body, wanted, timeout_ms)) return false;
    for (uint32_t left = header.size - wanted; left > 0;) {
        uint8_t discard[256];
        uint32_t chunk = left < sizeof discard ? left : (uint32_t)sizeof discard;
        if (!read_all(d, discard, chunk, timeout_ms)) return false;
        left -= chunk;
    }
    return true;
}

/* Its exit status, as waitpid gives it; 0 when there was none. */
static int end_helper(VideoDecoder *d) {
    int status = 0;
    if (d->socket_fd >= 0) close(d->socket_fd), d->socket_fd = -1; /* it exits on the closed socket */
    if (d->helper_pid > 0) {
        for (int waited_ms = 0; waited_ms < 500; waited_ms += 10) {
            if (waitpid(d->helper_pid, &status, WNOHANG) == d->helper_pid) {
                d->helper_pid = 0;
                return status;
            }
            usleep(10000);
        }
        kill(d->helper_pid, SIGKILL);
        waitpid(d->helper_pid, NULL, 0);
        d->helper_pid = 0;
    }
    return status;
}

/* The helper died or stopped answering: decoding goes on in this process. */
static void lose_helper(VideoDecoder *d, const char *what) {
    int status = end_helper(d);
    if (WIFSIGNALED(status))
        LOGI(TAG, "decoder helper killed by signal %d (%s): decoding in this process from here", WTERMSIG(status), what);
    else
        LOGI(TAG, "decoder helper lost (%s): decoding in this process from here", what);
    d->remote = false;
    d->remote_has_output = false;
    d->lost = true;
    if (!open_local(d)) {
        LOGI(TAG, "couldn't open the decoder here either");
        d->broken = true;
    }
}

static int make_shared_memory(size_t bytes) {
#ifdef SYS_memfd_create
    int fd = (int)syscall(SYS_memfd_create, "outplay-frames", 1u /* MFD_CLOEXEC */);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)bytes) != 0) {
        close(fd);
        return -1;
    }
    return fd;
#else
    (void)bytes;
    return -1;
#endif
}

/* An fd at 10 or above: posix_spawn's dup2 onto 3 and 4 must not be a no-op on an fd already there
   (old glibc then leaves close-on-exec set). */
static int move_high(int fd) {
    if (fd < 0 || fd >= 10) return fd;
    int moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    close(fd);
    return moved;
}

static bool open_remote(VideoDecoder *d, const char *helper_path) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) return false;
    sockets[0] = move_high(sockets[0]), sockets[1] = move_high(sockets[1]);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, sockets[1], VIDEO_HELPER_SOCKET_FD);
    posix_spawn_file_actions_adddup2(&actions, d->frames_fd, VIDEO_HELPER_FRAMES_FD);
    /* glibc before 2.24 forks (copying this large process) unless asked for vfork */
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
#ifdef POSIX_SPAWN_USEVFORK
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_USEVFORK);
#endif
    char parent_pid[16];
    snprintf(parent_pid, sizeof parent_pid, "%d", (int)getpid());
    char *const argv[] = {(char *)helper_path, parent_pid, NULL};
    int spawned = posix_spawn(&d->helper_pid, helper_path, &actions, &attributes, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    close(sockets[1]);
    d->socket_fd = sockets[0];
    if (spawned != 0) {
        LOGI(TAG, "decoder helper didn't start: %s", strerror(spawned));
        d->helper_pid = 0;
        close(d->socket_fd);
        d->socket_fd = -1;
        return false;
    }
    VhOpen open_message = {.protocol = VIDEO_HELPER_PROTOCOL, .threads = (uint32_t)d->threads,
                           .width = (uint32_t)d->par->width, .height = (uint32_t)d->par->height,
                           .profile = d->par->profile, .level = d->par->level, .slot_count = VIDEO_FRAME_COUNT,
                           .frame_width = (uint32_t)d->frames->width, .frame_height = (uint32_t)d->frames->height,
                           .extradata_size = (uint32_t)d->par->extradata_size};
    VhOpened opened = {0};
    uint32_t type = 0;
    /* a 64-bit binary on a 32-bit kernel fails exec after the spawn: the socket just closes */
    if (!send_message(d, VH_OPEN, &open_message, sizeof open_message, d->par->extradata, open_message.extradata_size) ||
        !read_message(d, &type, &opened, sizeof opened, HELPER_OPEN_TIMEOUT_MS) || type != VH_OPENED || !opened.ok ||
        opened.protocol != VIDEO_HELPER_PROTOCOL) {
        LOGI(TAG, "decoder helper didn't open the stream: decoding in this process");
        end_helper(d);
        return false;
    }
    opened.decoder[sizeof opened.decoder - 1] = '\0';
    snprintf(d->description, sizeof d->description, "the decoder helper (%s)", opened.decoder);
    d->remote = true;
    return true;
}

/* ---- either */

/* The GPU takes rows (luma, and chroma at half as many texels) at a multiple of 64 bytes. */
#define GPU_ROW_ALIGNMENT 64

static bool map_shared_frames(VideoDecoder *d, int fd) {
    void *mapped = mmap(NULL, d->shared_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED) {
        LOGI(TAG, "shared memory for the pictures: %s", strerror(errno));
        close(fd);
        return false;
    }
    d->frames_fd = fd;
    d->shared_frames = mapped;
    return true;
}

/* Memory for the frames that the helper and the GPU can share: GPU memory when asked for and the
   width suits the GPU's row alignment, else a memfd when there is a helper to share it with. */
static void allocate_shared_frames(VideoDecoder *d, bool gpu_memory, bool for_helper) {
    d->shared_bytes = video_frame_layout(d->par->width, d->par->height, VIDEO_FRAME_COUNT).total_bytes;
    if (gpu_memory && d->frames->width % GPU_ROW_ALIGNMENT == 0) {
        int fd = move_high(gpu_memory_allocate(d->shared_bytes));
        if (fd < 0) LOGI(TAG, "no GPU memory for the pictures (%s): they are copied", strerror(errno));
        d->frames_in_gpu_memory = fd >= 0 && map_shared_frames(d, fd);
    } else if (gpu_memory) {
        LOGI(TAG, "%d pixels wide isn't a whole number of the GPU's rows: pictures are copied", d->frames->width);
    }
    if (!d->frames_in_gpu_memory && for_helper) {
        int fd = move_high(make_shared_memory(d->shared_bytes));
        if (fd >= 0) map_shared_frames(d, fd);
    }
}

VideoDecoder *video_decoder_open(const AVCodecParameters *par, AVRational time_base, int threads,
                                 const char *helper_path, bool gpu_memory, VideoFrameQueue *frames,
                                 const volatile int *stop) {
    VideoDecoder *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->socket_fd = -1;
    d->frames_fd = -1;
    d->stop = stop;
    d->time_base = time_base;
    d->threads = threads;
    d->frames = frames;
    d->par = avcodec_parameters_alloc();
    if (!d->par || avcodec_parameters_copy(d->par, par) < 0) {
        video_decoder_close(d);
        return NULL;
    }
    /* The frames: shared with the helper and the GPU, so pictures are written once and never copied;
       set up first, as their size goes to the helper. */
    frames->width = par->width & ~1, frames->height = par->height & ~1;
    allocate_shared_frames(d, gpu_memory, helper_path != NULL);
    bool remote = helper_path && d->frames_fd >= 0 && open_remote(d, helper_path);
    if (!remote && !d->frames_in_gpu_memory && d->shared_frames) { /* a memfd only the helper needed */
        munmap(d->shared_frames, d->shared_bytes);
        d->shared_frames = NULL;
        close(d->frames_fd);
        d->frames_fd = -1;
    }
    d->frames_ready = video_frames_init(frames, par->width, par->height, d->shared_frames);
    if (!d->frames_ready) {
        video_decoder_close(d);
        return NULL;
    }
    if (d->frames_in_gpu_memory) frames->gpu_buffer_fd = d->frames_fd;
    if (!remote && !open_local(d)) {
        video_decoder_close(d);
        return NULL;
    }
    LOGI(TAG, "decoding in %s; pictures in %s", d->description,
         d->frames_in_gpu_memory ? "GPU memory" : d->shared_frames ? "shared memory" : "this process's memory");
    return d;
}

void video_decoder_send(VideoDecoder *d, const AVPacket *pkt) {
    if (d->remote) {
        VhPacket message = {.pts = VH_NO_TIMESTAMP, .dts = VH_NO_TIMESTAMP, .duration = 0, .flags = VH_PACKET_END};
        if (pkt) {
            message.pts = pkt->pts == AV_NOPTS_VALUE ? VH_NO_TIMESTAMP : pkt->pts;
            message.dts = pkt->dts == AV_NOPTS_VALUE ? VH_NO_TIMESTAMP : pkt->dts;
            message.duration = pkt->duration;
            message.flags = (pkt->flags & AV_PKT_FLAG_KEY) ? VH_PACKET_KEY : 0;
            message.size = (uint32_t)pkt->size;
        }
        if (send_message(d, VH_PACKET, &message, sizeof message, pkt ? pkt->data : NULL, message.size))
            d->remote_has_output = true;
        else
            lose_helper(d, "sending a packet");
        return;
    }
    if (d->local) avcodec_send_packet(d->local, pkt);
}

bool video_decoder_next(VideoDecoder *d, VideoPicture *out) {
    if (d->remote) {
        if (!d->remote_has_output) return false;
        VhPicture picture;
        uint32_t type = 0;
        if (!read_message(d, &type, &picture, sizeof picture, HELPER_ANSWER_TIMEOUT_MS)) {
            if (!(d->stop && *d->stop)) lose_helper(d, "waiting for a picture");
            return false;
        }
        if (type == VH_WANTS_INPUT) {
            d->remote_has_output = false;
            return false;
        }
        if (type != VH_PICTURE) {
            lose_helper(d, "an unexpected message");
            return false;
        }
        out->timestamp = picture.timestamp == VH_NO_TIMESTAMP ? AV_NOPTS_VALUE : picture.timestamp;
        out->width = (int)picture.width, out->height = (int)picture.height;
        out->format = picture.format == VH_FORMAT_420_10BIT  ? VIDEO_PICTURE_420_10BIT
                      : picture.format == VH_FORMAT_420_8BIT ? VIDEO_PICTURE_420_8BIT
                                                             : VIDEO_PICTURE_OTHER;
        return true;
    }
    if (!d->local || avcodec_receive_frame(d->local, d->picture) != 0) return false;
    out->timestamp = d->picture->best_effort_timestamp;
    out->width = d->picture->width, out->height = d->picture->height;
    out->format = local_format(d->picture->format);
    return true;
}

bool video_decoder_take(VideoDecoder *d, VideoFrame *slot) {
    if (d->remote) {
        VhSlot message = {.slot = (uint32_t)(slot - d->frames->frames)};
        uint32_t type = 0;
        if (!send_message(d, VH_CONVERT, &message, sizeof message, NULL, 0) ||
            !read_message(d, &type, NULL, 0, HELPER_ANSWER_TIMEOUT_MS) || type != VH_CONVERTED) {
            if (!(d->stop && *d->stop)) lose_helper(d, "converting a picture");
            return false;
        }
        return true;
    }
    AVFrame *picture = d->picture;
    const uint8_t *planes[3] = {picture->data[0], picture->data[1], picture->data[2]};
    const int strides[3] = {picture->linesize[0], picture->linesize[1], picture->linesize[2]};
    video_frame_convert(planes, strides, picture->format == AV_PIX_FMT_YUV420P10LE, d->frames->width,
                        d->frames->height, slot->luma, slot->chroma);
    av_frame_unref(picture);
    return true;
}

void video_decoder_skip(VideoDecoder *d) {
    if (d->remote) {
        if (!send_message(d, VH_SKIP, NULL, 0, NULL, 0)) lose_helper(d, "skipping a picture");
        return;
    }
    if (d->picture) av_frame_unref(d->picture);
}

void video_decoder_flush(VideoDecoder *d) {
    if (d->remote) {
        if (!send_message(d, VH_FLUSH, NULL, 0, NULL, 0)) lose_helper(d, "flushing");
        return;
    }
    if (d->local) avcodec_flush_buffers(d->local);
}

void video_decoder_discard(VideoDecoder *d, bool skip_loop_filter_nonref, bool skip_frame_nonref) {
    if (skip_loop_filter_nonref == d->skip_loop_filter_nonref && skip_frame_nonref == d->skip_frame_nonref) return;
    d->skip_loop_filter_nonref = skip_loop_filter_nonref, d->skip_frame_nonref = skip_frame_nonref;
    if (d->remote) {
        VhDiscard message = {.skip_loop_filter_nonref = skip_loop_filter_nonref, .skip_frame_nonref = skip_frame_nonref};
        if (!send_message(d, VH_DISCARD, &message, sizeof message, NULL, 0)) lose_helper(d, "changing what it skips");
        return;
    }
    if (d->local) {
        d->local->skip_loop_filter = skip_loop_filter_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
        d->local->skip_frame = skip_frame_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    }
}

bool video_decoder_skips_loop_filter(const VideoDecoder *d) {
    return d->skip_loop_filter_nonref;
}

bool video_decoder_skips_frames(const VideoDecoder *d) {
    return d->skip_frame_nonref;
}

bool video_decoder_take_lost(VideoDecoder *d) {
    bool lost = d->lost;
    d->lost = false;
    return lost;
}

bool video_decoder_broken(const VideoDecoder *d) {
    return d->broken;
}

void video_decoder_stop(VideoDecoder *d) {
    if (!d) return;
    end_helper(d);
    d->remote = false;
    if (d->local) avcodec_free_context(&d->local);
    if (d->picture) av_frame_free(&d->picture);
}

void video_decoder_close(VideoDecoder *d) {
    if (!d) return;
    video_decoder_stop(d);
    if (d->frames_ready) video_frames_destroy(d->frames);
    if (d->shared_frames) munmap(d->shared_frames, d->shared_bytes);
    if (d->frames_fd >= 0) close(d->frames_fd);
    avcodec_parameters_free(&d->par);
    free(d);
}
