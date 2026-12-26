#pragma once
/* Plays one file or URL: FFmpeg demuxes it on the player thread, the TV's hardware pipeline decodes
 * video (and the audio it supports), audio it doesn't support is decoded here and fed as PCM, and
 * subtitles are decoded here for the UI to draw over the video. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "subtitles.h"

typedef enum { PLAYER_OPENING, PLAYER_PLAYING, PLAYER_ENDED, PLAYER_FAILED } PlayerState;

#define PLAYER_MAX_TRACKS 32
#define PLAYER_MAX_CHAPTERS 64

typedef struct {
    int stream_index;
    char label[112]; /* "English · DTS 5.1 · Commentary" */
} PlayerTrack;

typedef struct {
    PlayerState state;
    bool paused, seeking;
    char error[200];
    /* Content time: 0 is the start of the file (its first timestamp). */
    int64_t duration_ns;
    int64_t start_pts_ns; /* timestamp of content time 0, for subtitle timing */
    int video_width, video_height;
    double video_aspect; /* display aspect ratio (sample aspect applied) */
    char video_desc[96], audio_desc[96];
    char video_format[16]; /* "HEVC" */
    int video_bit_depth;
    char audio_format[48]; /* "DTS 5.1" */
    bool audio_in_software;
    bool audio_reencoded; /* decoded here and sent to the TV as Dolby Digital 5.1 */
    bool software_video;  /* decoded here, drawn by the UI (player_video_frame) */
    bool sd_colours;      /* the decoded pictures are BT.601, not BT.709 */
    bool interlaced;      /* the decoded pictures hold two moments, on alternate lines */
    int64_t buffered_pts_ns; /* the last video timestamp handed to the TV: how far ahead is loaded */
    PlayerTrack audio_tracks[PLAYER_MAX_TRACKS];
    int audio_track_count;
    int audio_track_current; /* index into audio_tracks, -1 = none */
    PlayerTrack subtitle_tracks[PLAYER_MAX_TRACKS];
    int subtitle_track_count;
    int subtitle_track_current; /* index into subtitle_tracks, -1 = off */
    int64_t chapter_starts_ns[PLAYER_MAX_CHAPTERS]; /* content time */
    int chapter_count;
    /* Music: the file's tags ("" when it has none) and its sample rate. */
    char meta_title[160], meta_artist[160], meta_album[160], meta_year[16];
    int sample_rate;
    /* Milliseconds since player_open, 0 until reached. */
    int64_t opened_ms, loaded_ms, first_frame_ms;
} PlayerStatus;

typedef struct Player Player;

#define PLAYER_TRACK_DEFAULT (-1)
#define PLAYER_TRACK_OFF (-2)
#define PLAYER_SUBTITLES_FORCED_ONLY "off"

typedef struct {
    int64_t start_ms;    /* content time to start at (resume, or reopening for an audio switch) */
    int audio_stream;    /* stream index, or PLAYER_TRACK_DEFAULT */
    int subtitle_stream; /* stream index, PLAYER_TRACK_DEFAULT or PLAYER_TRACK_OFF */
    /* With PLAYER_TRACK_DEFAULT: the track in this language (ISO 639-2) when the file has one. For
       subtitles, PLAYER_SUBTITLES_FORCED_ONLY shows only a forced track (lines in another language). */
    char audio_language[4], subtitle_language[4];
    /* software-decoded pictures in GPU memory, drawn without a copy (gfx_video_import_supported) */
    bool frames_in_gpu_memory;
} PlayerOptions;

/* window_id: the exported video window the pipeline draws into. wake: called from other threads
 * when the status changed (the UI redraws). */
Player *player_open(const char *url, const PlayerOptions *options, const char *app_id, const char *window_id,
                    void (*wake)(void));
void player_status(Player *p, PlayerStatus *out);
/* The stream timestamp being shown now (ns), or -1 before the first picture. */
int64_t player_position_pts_ns(Player *p);
/* Milliseconds since the TV last reported a new picture (-1 before the first): a long gap while
   playing means the stream can't keep up. */
int64_t player_frame_age_ms(Player *p);
void player_toggle_pause(Player *p);
/* Relative seeks accumulate while one is pending (holding the arrow key). */
void player_seek_relative(Player *p, int64_t delta_ns);
/* Content time to seek to (0 = the start). */
void player_seek_to(Player *p, int64_t content_ns);
/* Jumps to the next (direction > 0) or previous chapter; false when there is none. */
bool player_seek_chapter(Player *p, int direction);
/* track: index into PlayerStatus.subtitle_tracks, or -1 for off. */
void player_select_subtitle(Player *p, int track);
SubtitleQueue *player_subtitles(Player *p);
/* Music: loudness in SPECTRUM_BANDS bands (spectrum.h) at what is being heard now; false before any. */
bool player_spectrum(Player *p, uint8_t *bands);
void player_close(Player *p);
/* Software-decoded video (status.software_video): whether a new picture is due, and the picture to
   draw now as tightly packed NV12 planes, valid until the next call. False before the first. *is_new
   when it changed since the last call. */
bool player_video_frame_due(Player *p);
bool player_video_frame(Player *p, const uint8_t **luma, const uint8_t **chroma, int *width, int *height, bool *is_new);
/* Where the picture player_video_frame last gave lies in GPU memory (a dma-buf and its planes'
   offsets: NV12, rows of `width` bytes); false when the pictures aren't in GPU memory. */
bool player_video_frame_buffer(Player *p, int *fd, size_t *luma_offset, size_t *chroma_offset);
