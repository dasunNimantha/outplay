/* A stand-in for LG's media pipeline that keeps time, where fake_pipeline.c takes everything at once: it
 * holds BUFFER_NS of video, plays it at normal speed, reports the shown frame every 200 ms, and honours
 * pause and seek. It says on stdout when it is loaded and when a seek reaches it. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "../src/player/pipeline.h"

#define BUFFER_NS 2000000000LL
#define STEP_MS 20
#define STEPS_PER_REPORT 10

struct Pipeline {
    PipelineCallback callback;
    void *user;
    pthread_mutex_t lock;
    pthread_t thread;
    bool thread_started, stop, playing, end_pushed, ended;
    bool started; /* it has a picture from show_from_ns on */
    int64_t clock_ns, last_fed_ns, show_from_ns;
};

static int g_loads;

Pipeline *pipeline_create(void) {
    Pipeline *p = calloc(1, sizeof *p);
    pthread_mutex_init(&p->lock, NULL);
    p->last_fed_ns = -1;
    return p;
}

static void *play(void *arg) {
    Pipeline *p = arg;
    for (int steps = 0;;) {
        usleep(STEP_MS * 1000);
        bool report = false, ends = false;
        pthread_mutex_lock(&p->lock);
        bool stop = p->stop;
        if (p->playing && p->started && !p->ended) {
            if (p->clock_ns < p->last_fed_ns) p->clock_ns += STEP_MS * 1000000LL;
            else if (p->end_pushed) p->ended = ends = true;
            report = ++steps % STEPS_PER_REPORT == 0;
        }
        int64_t clock_ns = p->clock_ns;
        pthread_mutex_unlock(&p->lock);
        if (stop) return NULL;
        if (report) p->callback(PIPELINE_EVENT_FRAMEREADY, clock_ns, "", p->user);
        if (ends) p->callback(PIPELINE_EVENT_ENDOFSTREAM, 0, "", p->user);
    }
}

bool pipeline_load(Pipeline *p, const char *payload, PipelineCallback callback, void *user) {
    (void)payload;
    printf("load %d\n", ++g_loads);
    p->callback = callback, p->user = user;
    callback(PIPELINE_EVENT_LOADCOMPLETED, 0, "", user);
    p->thread_started = pthread_create(&p->thread, NULL, play, p) == 0;
    return true;
}

PipelineFeedResult pipeline_feed(Pipeline *p, const void *data, size_t size, int64_t pts_ns, int es) {
    (void)data, (void)size;
    if (!p) return PIPELINE_REJECTED;
    if (es != PIPELINE_ES_VIDEO) return PIPELINE_FED;
    pthread_mutex_lock(&p->lock);
    bool full = p->started && pts_ns > p->clock_ns + BUFFER_NS;
    if (!full && pts_ns > p->last_fed_ns) p->last_fed_ns = pts_ns;
    if (!full && !p->started && pts_ns >= p->show_from_ns) p->started = true, p->clock_ns = pts_ns;
    pthread_mutex_unlock(&p->lock);
    return full ? PIPELINE_FULL : PIPELINE_FED;
}

bool pipeline_seek_ms(Pipeline *p, int64_t ms) {
    printf("pipeline seek %lld\n", (long long)ms);
    pthread_mutex_lock(&p->lock);
    p->show_from_ns = ms * 1000000;
    p->last_fed_ns = -1;
    p->started = p->end_pushed = p->ended = false;
    pthread_mutex_unlock(&p->lock);
    return true;
}

static bool set_flag(Pipeline *p, bool *flag, bool value) {
    pthread_mutex_lock(&p->lock);
    *flag = value;
    pthread_mutex_unlock(&p->lock);
    return true;
}

bool pipeline_push_eos(Pipeline *p) { return set_flag(p, &p->end_pushed, true); }
bool pipeline_play(Pipeline *p) { return p && set_flag(p, &p->playing, true); }
bool pipeline_pause(Pipeline *p) { return p && set_flag(p, &p->playing, false); }
bool pipeline_flush(Pipeline *p) { return (void)p, true; }
bool pipeline_set_time_to_decode(Pipeline *p, int64_t pts_ns) { return (void)p, (void)pts_ns, true; }
bool pipeline_set_play_rate(Pipeline *p, double rate) { return (void)p, (void)rate, true; }
int64_t pipeline_current_playtime(Pipeline *p) { return (void)p, 0; }

void pipeline_unload(Pipeline *p) {
    if (!p->thread_started) return;
    set_flag(p, &p->stop, true);
    pthread_join(p->thread, NULL);
    p->thread_started = false;
}

void pipeline_destroy(Pipeline *p) {
    pipeline_unload(p);
    pthread_mutex_destroy(&p->lock);
    free(p);
}
