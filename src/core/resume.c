#include "resume.h"

#include <stdlib.h>
#include <string.h>

#include "../../third_party/cJSON.h"
#include "util.h"

/* Too early to be worth resuming, or close enough to the end to count as watched. */
#define RESUME_MIN_MS (30 * 1000)
#define RESUME_END_MARGIN_MS (60 * 1000)
#define RESUME_MAX_FILES 500

static cJSON *g_points;
static char *g_path;
/* The points by location, as a folder of thousands of files looks up each one. Built when asked for
   after a change. */
static StrMap g_by_location;

static void forget_index(void) { strmap_free(&g_by_location, NULL); }

static const cJSON *find_point(const char *location) {
    if (!g_by_location.count)
        for (cJSON *point = g_points ? g_points->child : NULL; point; point = point->next)
            if (!strmap_has(&g_by_location, point->string)) strmap_put(&g_by_location, point->string, point);
    return strmap_get(&g_by_location, location);
}

void resume_open(const char *path) {
    resume_close();
    g_path = strdup(path);
    char *text = file_read(path, NULL);
    g_points = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!cJSON_IsObject(g_points)) {
        cJSON_Delete(g_points);
        g_points = cJSON_CreateObject();
    }
}

int64_t resume_get(const char *location) {
    const cJSON *point = find_point(location);
    const cJSON *position = cJSON_GetObjectItemCaseSensitive(point, "position_ms");
    return cJSON_IsNumber(position) ? (int64_t)position->valuedouble : 0;
}

static void drop_oldest_beyond_limit(void) {
    while (cJSON_GetArraySize(g_points) > RESUME_MAX_FILES) {
        cJSON *oldest = NULL;
        double oldest_time = 0;
        for (cJSON *point = g_points->child; point; point = point->next) {
            const cJSON *updated = cJSON_GetObjectItemCaseSensitive(point, "updated_ms");
            double time = cJSON_IsNumber(updated) ? updated->valuedouble : 0;
            if (!oldest || time < oldest_time) oldest = point, oldest_time = time;
        }
        cJSON_Delete(cJSON_DetachItemViaPointer(g_points, oldest));
    }
}

static void save(void) {
    if (!g_path) return;
    char *text = cJSON_PrintUnformatted(g_points);
    if (text) file_write_atomic(g_path, text, strlen(text));
    free(text);
}

void resume_set(const char *location, const ResumeDetails *details, int64_t position_ms, int64_t duration_ms,
                int64_t now_epoch_ms) {
    if (!g_points || !location) return;
    forget_index();
    cJSON_DeleteItemFromObjectCaseSensitive(g_points, location);
    bool worth_keeping = position_ms >= RESUME_MIN_MS && (duration_ms <= 0 || position_ms < duration_ms - RESUME_END_MARGIN_MS);
    if (worth_keeping) {
        cJSON *point = cJSON_AddObjectToObject(g_points, location);
        if (details->title) cJSON_AddStringToObject(point, "title", details->title);
        if (details->art) cJSON_AddStringToObject(point, "art", details->art);
        cJSON_AddNumberToObject(point, "audio_stream", details->audio_stream);
        cJSON_AddNumberToObject(point, "subtitle_stream", details->subtitle_stream);
        cJSON_AddNumberToObject(point, "position_ms", (double)position_ms);
        cJSON_AddNumberToObject(point, "duration_ms", (double)duration_ms);
        cJSON_AddNumberToObject(point, "updated_ms", (double)now_epoch_ms);
        drop_oldest_beyond_limit();
    }
    save();
}

static double number_field_or(const cJSON *point, const char *name, double fallback) {
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(point, name);
    return cJSON_IsNumber(value) ? value->valuedouble : fallback;
}

static double number_field(const cJSON *point, const char *name) { return number_field_or(point, name, 0); }

bool resume_tracks(const char *location, int *audio_stream, int *subtitle_stream) {
    const cJSON *point = find_point(location);
    if (!point) return false;
    *audio_stream = (int)number_field_or(point, "audio_stream", -1);
    *subtitle_stream = (int)number_field_or(point, "subtitle_stream", -1);
    return true;
}

int resume_recent(ResumeItem *out, int max) {
    int count = 0;
    double updated[64];
    if (max > (int)ARRAY_LEN(updated)) max = (int)ARRAY_LEN(updated);
    for (const cJSON *point = g_points ? g_points->child : NULL; point; point = point->next) {
        double time = number_field(point, "updated_ms");
        /* insertion into the newest-first list */
        int slot = count;
        while (slot > 0 && updated[slot - 1] < time) slot--;
        if (slot >= max) continue;
        if (count == max) resume_items_free(&out[--count], 1);
        memmove(&out[slot + 1], &out[slot], sizeof *out * (size_t)(count - slot));
        memmove(&updated[slot + 1], &updated[slot], sizeof *updated * (size_t)(count - slot));
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(point, "title");
        const cJSON *art = cJSON_GetObjectItemCaseSensitive(point, "art");
        out[slot] = (ResumeItem){.location = strdup(point->string),
                                 .title = strdup(cJSON_IsString(title) ? title->valuestring : point->string),
                                 .art = cJSON_IsString(art) ? strdup(art->valuestring) : NULL,
                                 .position_ms = (int64_t)number_field(point, "position_ms"),
                                 .duration_ms = (int64_t)number_field(point, "duration_ms")};
        updated[slot] = time;
        count++;
    }
    return count;
}

void resume_items_free(ResumeItem *items, int count) {
    for (int i = 0; i < count; i++) free(items[i].location), free(items[i].title), free(items[i].art);
}

void resume_close(void) {
    forget_index();
    cJSON_Delete(g_points);
    g_points = NULL;
    free(g_path);
    g_path = NULL;
}
