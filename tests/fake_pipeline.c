/* A stand-in for LG's media pipeline, for testing the real player on the laptop. It accepts every
 * access unit at once, reports each video frame as shown, and writes the audio stream and the load
 * payload where FAKE_PIPELINE_AUDIO and FAKE_PIPELINE_PAYLOAD point. With FAKE_PIPELINE_NO_PICTURE
 * set it never reports a frame, like a decoder that silently can't play the video.
 *
 * A load of a file (the media server route) is played the way the TV's media server was seen to:
 * no data is fed; a seek before play is ignored; every 100 ms it reports the time played since the
 * last seek (not the position); it ends after FAKE_MEDIA_SERVER_DURATION_MS (default 3000). */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fake_pipeline.h"
#include "../src/player/pipeline.h"

#define REPORT_INTERVAL_MS 100

struct Pipeline {
    PipelineCallback callback;
    void *user;
    FILE *audio;
    FILE *timestamps; /* pts of each audio unit, one per line, for checking their spacing */
    int video_units;
    /* the media server route */
    bool media_server, playing, ended;
    int64_t duration_ms, seeked_to_ms, played_since_seek_ms;
    pthread_t reporter;
    bool reporter_started;
    volatile bool stop;
    pthread_mutex_t lock;
};

static pthread_mutex_t g_current_lock = PTHREAD_MUTEX_INITIALIZER;
static Pipeline *g_current;

Pipeline *pipeline_create(void) {
    Pipeline *p = calloc(1, sizeof(Pipeline));
    pthread_mutex_init(&p->lock, NULL);
    pthread_mutex_lock(&g_current_lock);
    g_current = p;
    pthread_mutex_unlock(&g_current_lock);
    return p;
}

int64_t fake_pipeline_media_server_position_ms(void) {
    pthread_mutex_lock(&g_current_lock);
    int64_t position = -1;
    if (g_current && g_current->media_server) {
        pthread_mutex_lock(&g_current->lock);
        position = g_current->seeked_to_ms + g_current->played_since_seek_ms;
        pthread_mutex_unlock(&g_current->lock);
    }
    pthread_mutex_unlock(&g_current_lock);
    return position;
}

static void *report_time(void *arg) {
    Pipeline *p = arg;
    while (!p->stop) {
        usleep(REPORT_INTERVAL_MS * 1000);
        pthread_mutex_lock(&p->lock);
        bool report = p->playing && !p->ended;
        if (report) p->played_since_seek_ms += REPORT_INTERVAL_MS;
        int64_t played = p->played_since_seek_ms;
        bool ends = report && p->seeked_to_ms + played >= p->duration_ms;
        if (ends) p->ended = true;
        pthread_mutex_unlock(&p->lock);
        if (report) p->callback(PIPELINE_EVENT_CURRENT_TIME, played, "", p->user);
        if (ends) p->callback(PIPELINE_EVENT_ENDOFSTREAM, 1, "true", p->user);
    }
    return NULL;
}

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
    if (strncmp(payload, "{\"args\":[\"", 10) == 0) {
        const char *duration = getenv("FAKE_MEDIA_SERVER_DURATION_MS");
        p->media_server = true;
        p->duration_ms = duration ? atoll(duration) : 3000;
        cb(PIPELINE_EVENT_LOADCOMPLETED, 0, "true", user);
        cb(PIPELINE_EVENT_VIDEO_INFO, 0, "{\"video\":{}}", user);
        p->reporter_started = pthread_create(&p->reporter, NULL, report_time, p) == 0;
        return true;
    }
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
    if (p->reporter_started) {
        p->stop = true;
        pthread_join(p->reporter, NULL);
        p->reporter_started = false;
    }
    if (p->audio) fclose(p->audio), p->audio = NULL;
    if (p->timestamps) fclose(p->timestamps), p->timestamps = NULL;
}

void pipeline_destroy(Pipeline *p) {
    pipeline_unload(p);
    pthread_mutex_lock(&g_current_lock);
    if (g_current == p) g_current = NULL;
    pthread_mutex_unlock(&g_current_lock);
    pthread_mutex_destroy(&p->lock);
    free(p);
}

static void set_playing(Pipeline *p, bool playing) {
    pthread_mutex_lock(&p->lock);
    p->playing = playing;
    pthread_mutex_unlock(&p->lock);
}

/* NULL while music plays, as on the TV */
bool pipeline_play(Pipeline *p) { return p && (set_playing(p, true), true); }
bool pipeline_pause(Pipeline *p) { return p && (set_playing(p, false), true); }
bool pipeline_flush(Pipeline *p) { return (void)p, true; }

bool pipeline_seek_ms(Pipeline *p, int64_t ms) {
    if (!p->media_server) return true;
    pthread_mutex_lock(&p->lock);
    bool takes = p->playing || p->played_since_seek_ms > 0; /* the TV accepts and ignores one before play */
    if (takes) {
        p->seeked_to_ms = ms;
        p->played_since_seek_ms = 0;
        p->ended = false;
    }
    pthread_mutex_unlock(&p->lock);
    if (takes) p->callback(PIPELINE_EVENT_SEEKDONE, 0, "true", p->user);
    return true;
}
bool pipeline_set_time_to_decode(Pipeline *p, int64_t pts_ns) { return (void)p, (void)pts_ns, true; }
bool pipeline_set_play_rate(Pipeline *p, double rate) { return (void)p, (void)rate, true; }
int64_t pipeline_current_playtime(Pipeline *p) { return (void)p, 0; }
