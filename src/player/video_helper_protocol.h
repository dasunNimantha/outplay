#pragma once
/* Messages between Outplay and outplay-vdec, the video decoder helper (src/vdec/outplay_vdec.c).
 *
 * The TV's userland is 32-bit, but its kernel is 64-bit: a static 64-bit helper runs FFmpeg's aarch64
 * code, which has NEON for 10-bit H.264 (the arm32 code only has it for 8-bit), about 45% faster.
 * The two sides can be built for different architectures (armv7 and aarch64), so every message is
 * plain fixed-size fields laid out without padding, and nothing FFmpeg numbers differently between
 * versions (pixel formats) crosses.
 *
 * Over a stream socket (fd 3 in the helper): a VhHeader, then `size` bytes of payload. The pictures
 * are written into shared memory (fd 4 in the helper): slot_count frames of NV12 where
 * video_frame_layout (video_frames.h) puts them, rows of frame_width bytes.
 *
 * Lockstep, as FFmpeg's send/receive: after each VH_PACKET the helper offers each picture it can
 * now give with VH_PICTURE, waits for VH_CONVERT (answered with VH_CONVERTED once the slot is
 * written) or VH_SKIP, then ends with VH_WANTS_INPUT. VH_FLUSH and VH_DISCARD need no answer. */
#include <stdint.h>

#define VIDEO_HELPER_PROTOCOL 2 /* 2: frames laid out by video_frame_layout */
#define VIDEO_HELPER_SOCKET_FD 3
#define VIDEO_HELPER_FRAMES_FD 4

enum {
    /* to the helper */
    VH_OPEN = 1,  /* VhOpen, then the extradata */
    VH_PACKET,    /* VhPacket, then its data; VH_PACKET_END: the end of the stream */
    VH_FLUSH,     /* after a seek */
    VH_DISCARD,   /* VhDiscard */
    VH_CONVERT,   /* VhSlot: the offered picture into this slot */
    VH_SKIP,      /* the offered picture isn't wanted */
    /* from the helper */
    VH_OPENED = 64, /* VhOpened */
    VH_PICTURE,     /* VhPicture */
    VH_CONVERTED,
    VH_WANTS_INPUT,
};

enum { VH_FORMAT_OTHER, VH_FORMAT_420_8BIT, VH_FORMAT_420_10BIT };

#define VH_PACKET_KEY 1
#define VH_PACKET_END 2

#define VH_NO_TIMESTAMP INT64_MIN

typedef struct {
    uint32_t type, size;
} VhHeader;

typedef struct {
    uint32_t protocol;
    uint32_t threads;
    uint32_t width, height; /* coded size, from the container */
    int32_t profile, level;
    uint32_t slot_count, frame_width, frame_height;
    uint32_t extradata_size;
} VhOpen;

typedef struct {
    int64_t pts, dts, duration; /* the stream's time base; VH_NO_TIMESTAMP */
    uint32_t flags, size;
} VhPacket;

typedef struct {
    uint32_t ok, protocol;
    char decoder[56]; /* "Lavc62.11.100", for the log */
} VhOpened;

typedef struct {
    int64_t timestamp; /* best effort, the stream's time base; VH_NO_TIMESTAMP */
    uint32_t width, height, format;
    uint32_t reserved;
} VhPicture;

typedef struct {
    uint32_t skip_loop_filter_nonref; /* deblock only pictures others refer to */
    uint32_t skip_frame_nonref;       /* don't decode pictures nothing refers to */
} VhDiscard;

typedef struct {
    uint32_t slot;
} VhSlot;

/* The same layout on both sides (armv7 and aarch64): the tests only run both sides on one. */
_Static_assert(sizeof(VhHeader) == 8, "VhHeader layout");
_Static_assert(sizeof(VhOpen) == 40, "VhOpen layout");
_Static_assert(sizeof(VhPacket) == 32, "VhPacket layout");
_Static_assert(sizeof(VhOpened) == 64, "VhOpened layout");
_Static_assert(sizeof(VhPicture) == 24, "VhPicture layout");
_Static_assert(sizeof(VhDiscard) == 8 && sizeof(VhSlot) == 4, "VhDiscard, VhSlot layout");
