/* Plays a file through the real player into tests/fake_pipeline.c and prints what it reported.
 *   FAKE_PIPELINE_AUDIO=out.ac3 FAKE_PIPELINE_PAYLOAD=load.json player_harness file.mkv
 * HARNESS_START_MS starts part-way (a resume point). HARNESS_SEEK_TO_MS seeks there once it plays.
 * It prints the player's clock after the start and the seek (next to the fake's real position on the
 * media server route), and takes software-decoded pictures as they fall due, as the UI does. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "fake_pipeline.h"
#include "../src/player/player.h"

#define TICK_MS 10
#define SETTLE_MS 600 /* lets a few time reports in before the clock is compared */

static void wake(void) {}

/* FNV-1a, to compare pictures decoded two ways */
static uint32_t checksum(const uint8_t *bytes, size_t length, uint32_t hash) {
    if (!hash) hash = 2166136261u;
    for (size_t i = 0; i < length; i++) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static int64_t env_ms(const char *name) {
    const char *value = getenv(name);
    return value ? atoll(value) : -1;
}

static void print_clock_check(Player *player, const PlayerStatus *status, const char *label) {
    int64_t actual_ms = fake_pipeline_media_server_position_ms();
    if (actual_ms < 0 && !status->software_video) return; /* the clock is checked for these two routes */
    int64_t shown_pts_ns = player_position_pts_ns(player);
    int64_t shown_ms = shown_pts_ns < 0 ? -1 : (shown_pts_ns - status->start_pts_ns) / 1000000;
    printf("clock %s: player %lld ms, actual %lld ms\n", label, (long long)shown_ms, (long long)actual_ms);
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: %s file\n", argv[0]), 2;
    int64_t start_ms = env_ms("HARNESS_START_MS"), seek_to_ms = env_ms("HARNESS_SEEK_TO_MS");
    PlayerOptions options = {.start_ms = start_ms > 0 ? start_ms : 0, .audio_stream = PLAYER_TRACK_DEFAULT,
                             .subtitle_stream = PLAYER_TRACK_DEFAULT};
    /* Settings → languages, as the UI passes them */
    const char *audio_language = getenv("HARNESS_AUDIO_LANGUAGE"), *subtitle_language = getenv("HARNESS_SUBTITLE_LANGUAGE");
    if (audio_language) snprintf(options.audio_language, sizeof options.audio_language, "%s", audio_language);
    if (subtitle_language) snprintf(options.subtitle_language, sizeof options.subtitle_language, "%s", subtitle_language);
    Player *player = player_open(argv[1], &options, "harness", "window", wake);
    PlayerStatus status;
    int playing_ms = 0, pictures_shown = 0;
    uint32_t last_picture_checksum = 0;
    bool seeked = false;
    for (int tick = 0; tick < 60000 / TICK_MS; tick++) { /* at most a minute */
        player_status(player, &status);
        if (status.state == PLAYER_ENDED || status.state == PLAYER_FAILED) break;
        if (status.software_video) {
            const uint8_t *luma, *chroma;
            int width, height;
            bool is_new;
            if (player_video_frame(player, &luma, &chroma, &width, &height, &is_new) && is_new) {
                pictures_shown++;
                last_picture_checksum = checksum(luma, (size_t)width * height, checksum(chroma, (size_t)width * height / 2, 0));
            }
        }
        if (status.state == PLAYER_PLAYING) {
            playing_ms += TICK_MS;
            if (playing_ms == SETTLE_MS) print_clock_check(player, &status, "after start");
            if (playing_ms == SETTLE_MS && seek_to_ms >= 0) {
                player_seek_to(player, seek_to_ms * 1000000);
                seeked = true;
            }
            if (seeked && playing_ms == 2 * SETTLE_MS) print_clock_check(player, &status, "after seek");
        }
        usleep(TICK_MS * 1000);
    }
    printf("state %d, audio: %s, reencoded %d\n", status.state, status.audio_desc, status.audio_reencoded);
    printf("video: %s\n", status.video_format);
    if (status.software_video) printf("software video: %d pictures shown, the last %08x\n", pictures_shown, last_picture_checksum);
    if (status.state == PLAYER_FAILED) printf("error: %s\n", status.error);
    printf("audio tracks %d\n", status.audio_track_count);
    if (status.audio_track_current >= 0) printf("audio track playing: %s\n", status.audio_tracks[status.audio_track_current].label);
    for (int i = 0; i < status.subtitle_track_count; i++)
        printf("subtitle track %d%s: %s\n", i, i == status.subtitle_track_current ? " (shown)" : "", status.subtitle_tracks[i].label);
    SubtitleItem *items = NULL;
    subtitle_queue_drain(player_subtitles(player), &items);
    int count = 0;
    for (SubtitleItem *item = items; item; item = item->next, count++)
        if (count < 3) printf("  %.3f-%.3f s %s\n", item->start_ns / 1e9, item->end_ns / 1e9, item->text ? item->text : "(image)");
    printf("  %d lines queued\n", count);
    subtitle_list_free(items);
    player_close(player);
    return status.state == PLAYER_ENDED ? 0 : 1;
}
