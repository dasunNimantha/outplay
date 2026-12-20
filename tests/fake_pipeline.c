/* A stand-in for LG's media pipeline, for testing the real player on the laptop. It accepts every
 * access unit at once, reports each video frame as shown, and writes the audio stream and the load
 * payload where FAKE_PIPELINE_AUDIO and FAKE_PIPELINE_PAYLOAD point. With FAKE_PIPELINE_NO_PICTURE
 * set it never reports a frame, like a decoder that silently can't play the video. */
#include <stdio.h>
#include <stdlib.h>

#include "../src/player/pipeline.h"

struct Pipeline {
    PipelineCallback callback;
    void *user;
    FILE *audio;
    FILE *timestamps; /* pts of each audio unit, one per line, for checking their spacing */
    int video_units;
};

Pipeline *pipeline_create(void) { return calloc(1, sizeof(Pipeline)); }

static FILE *open_from_env(const char *name, const char *suffix) {
    const char *path = getenv(name);
    if (!path) return NULL;
    char full[1024];
    snprintf(full, sizeof full, "%s%s", path, suffix);
    return fopen(full, "wb");
}

bool pipeline_load(Pipeline *p, const char *payload, PipelineCallback cb, void *user) {
    p->callback = cb, p->user = user;
    FILE *out = open_from_env("FAKE_PIPELINE_PAYLOAD", "");
    if (out) fputs(payload, out), fclose(out);
    p->audio = open_from_env("FAKE_PIPELINE_AUDIO", "");
    p->timestamps = open_from_env("FAKE_PIPELINE_AUDIO", ".pts");
    cb(PIPELINE_EVENT_LOADCOMPLETED, 0, "", user);
    return true;
}

PipelineFeedResult pipeline_feed(Pipeline *p, const void *data, size_t size, int64_t pts_ns, int es) {
    bool silent = getenv("FAKE_PIPELINE_NO_PICTURE") != NULL;
    if (silent && es == PIPELINE_ES_VIDEO && p->video_units >= 50) return PIPELINE_FULL; /* stuck: it fills up */
    if (es == PIPELINE_ES_VIDEO) p->video_units++;
    if (es == PIPELINE_ES_AUDIO) {
        if (p->audio) fwrite(data, 1, size, p->audio);
        if (p->timestamps) fprintf(p->timestamps, "%lld %zu\n", (long long)pts_ns, size);
    } else if (!silent) {
        p->callback(PIPELINE_EVENT_FRAMEREADY, pts_ns, "", p->user);
    }
    return PIPELINE_FED;
}

bool pipeline_push_eos(Pipeline *p) {
    if (!getenv("FAKE_PIPELINE_NO_PICTURE")) p->callback(PIPELINE_EVENT_ENDOFSTREAM, 0, "", p->user);
    return true;
}

void pipeline_unload(Pipeline *p) {
    if (p->audio) fclose(p->audio), p->audio = NULL;
    if (p->timestamps) fclose(p->timestamps), p->timestamps = NULL;
}

void pipeline_destroy(Pipeline *p) {
    pipeline_unload(p);
    free(p);
}

bool pipeline_play(Pipeline *p) { return (void)p, true; }
bool pipeline_pause(Pipeline *p) { return (void)p, true; }
bool pipeline_flush(Pipeline *p) { return (void)p, true; }
bool pipeline_seek_ms(Pipeline *p, int64_t ms) { return (void)p, (void)ms, true; }
bool pipeline_set_time_to_decode(Pipeline *p, int64_t pts_ns) { return (void)p, (void)pts_ns, true; }
bool pipeline_set_play_rate(Pipeline *p, double rate) { return (void)p, (void)rate, true; }
int64_t pipeline_current_playtime(Pipeline *p) { return (void)p, 0; }
