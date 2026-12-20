#pragma once
/* C wrapper for LG's in-process hardware media pipeline (StarfishMediaAPIs, libplayerAPIs.so.1).
 * Elementary streams are fed one access unit at a time (BUFFERSTREAM): the TV decodes them and draws
 * the picture on the video plane under our UI window. */
#ifdef __cplusplus
extern "C" {
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Event types (StarfishMediaAPIs.h PF_EVENT_TYPE_*). */
enum {
    PIPELINE_EVENT_FRAMEREADY = 0x0,
    PIPELINE_EVENT_BUFFER_RANGE = 0x2,
    PIPELINE_EVENT_VIDEO_INFO = 0x4,
    PIPELINE_EVENT_AUDIO_INFO = 0x7,
    PIPELINE_EVENT_INT_ERROR = 0x12,
    PIPELINE_EVENT_STR_ERROR = 0x13,
    PIPELINE_EVENT_LOADCOMPLETED = 0x16,
    PIPELINE_EVENT_UNLOADCOMPLETED = 0x17,
    PIPELINE_EVENT_SEEKDONE = 0x19,
    PIPELINE_EVENT_PLAYING = 0x1a,
    PIPELINE_EVENT_PAUSED = 0x1b,
    PIPELINE_EVENT_ENDOFSTREAM = 0x1c,
    PIPELINE_EVENT_CURRENT_TIME = 0x21, /* ms, from the media server playing a file */
    PIPELINE_EVENT_BUFFERFULL = 0x2d,
    PIPELINE_EVENT_DROPPED_FRAME = 0x30,
};

typedef enum { PIPELINE_FED, PIPELINE_FULL, PIPELINE_REJECTED } PipelineFeedResult;
enum { PIPELINE_ES_VIDEO = 1, PIPELINE_ES_AUDIO = 2 };

typedef struct Pipeline Pipeline;
typedef void (*PipelineCallback)(int type, int64_t num, const char *str, void *user);

Pipeline *pipeline_create(void);
bool pipeline_load(Pipeline *p, const char *payload, PipelineCallback cb, void *user);
bool pipeline_play(Pipeline *p);
bool pipeline_pause(Pipeline *p);
/* Copies nothing: data must stay valid until the call returns (the pipeline copies it). */
PipelineFeedResult pipeline_feed(Pipeline *p, const void *data, size_t size, int64_t pts_ns, int es);
bool pipeline_flush(Pipeline *p);
bool pipeline_seek_ms(Pipeline *p, int64_t ms);
bool pipeline_set_time_to_decode(Pipeline *p, int64_t pts_ns);
bool pipeline_set_play_rate(Pipeline *p, double rate);
int64_t pipeline_current_playtime(Pipeline *p);
bool pipeline_push_eos(Pipeline *p);
void pipeline_unload(Pipeline *p);
void pipeline_destroy(Pipeline *p);

#ifdef __cplusplus
}
#endif
