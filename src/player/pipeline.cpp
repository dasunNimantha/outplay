#include "pipeline.h"

#include <starfish-media-pipeline/StarfishMediaAPIs.h>
#include <stdio.h>

struct Pipeline {
    /* Flick found loads fail with "Resource Allocation Error" when the app id is passed here. */
    StarfishMediaAPIs api{nullptr};
};

extern "C" Pipeline *pipeline_create(void) { return new Pipeline(); }

extern "C" bool pipeline_load(Pipeline *p, const char *payload, PipelineCallback cb, void *user) {
    if (!p) return false;
    p->api.notifyForeground();
    return p->api.Load(payload, cb, user);
}

extern "C" bool pipeline_play(Pipeline *p) { return p && p->api.Play(); }
extern "C" bool pipeline_pause(Pipeline *p) { return p && p->api.Pause(); }

extern "C" PipelineFeedResult pipeline_feed(Pipeline *p, const void *data, size_t size, int64_t pts_ns, int es) {
    if (!p) return PIPELINE_REJECTED;
    char payload[192];
    snprintf(payload, sizeof payload, "{\"bufferAddr\":\"%p\",\"bufferSize\":%zu,\"pts\":%lld,\"esData\":%d}", data, size,
             (long long)pts_ns, es);
    std::string result = p->api.Feed(payload);
    if (result.find("Ok") != std::string::npos) return PIPELINE_FED;
    if (result.find("BufferFull") != std::string::npos) return PIPELINE_FULL;
    return PIPELINE_REJECTED;
}

extern "C" bool pipeline_flush(Pipeline *p) { return p && p->api.flush(); }

extern "C" bool pipeline_seek_ms(Pipeline *p, int64_t ms) {
    if (!p) return false;
    char text[32];
    snprintf(text, sizeof text, "%lld", (long long)ms);
    return p->api.Seek(text);
}

extern "C" bool pipeline_set_time_to_decode(Pipeline *p, int64_t pts_ns) {
    if (!p) return false;
    char payload[64];
    snprintf(payload, sizeof payload, "{\"position\":%lld}", (long long)pts_ns);
    return p->api.setTimeToDecode(payload);
}

extern "C" bool pipeline_set_play_rate(Pipeline *p, double rate) {
    if (!p) return false;
    char payload[96];
    snprintf(payload, sizeof payload, "{\"playRate\":%.3f,\"audioOutput\":%s}", rate, rate <= 2.0 ? "true" : "false");
    return p->api.SetPlayRate(payload);
}

extern "C" int64_t pipeline_current_playtime(Pipeline *p) { return p ? p->api.getCurrentPlaytime() : 0; }
extern "C" bool pipeline_push_eos(Pipeline *p) { return p && p->api.pushEOS(); }
extern "C" void pipeline_unload(Pipeline *p) {
    if (p) p->api.Unload();
}
extern "C" void pipeline_destroy(Pipeline *p) { delete p; }
