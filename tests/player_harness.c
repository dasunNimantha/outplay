/* Plays a file through the real player into tests/fake_pipeline.c and prints what it reported.
 *   FAKE_PIPELINE_AUDIO=out.ac3 FAKE_PIPELINE_PAYLOAD=load.json player_harness file.mkv */
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "../src/player/player.h"

static void wake(void) {}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: %s file\n", argv[0]), 2;
    PlayerOptions options = {.start_ms = 0, .audio_stream = PLAYER_TRACK_DEFAULT, .subtitle_stream = PLAYER_TRACK_DEFAULT};
    Player *player = player_open(argv[1], &options, "harness", "window", wake);
    PlayerStatus status;
    for (int tick = 0; tick < 600; tick++) { /* at most a minute */
        player_status(player, &status);
        if (status.state == PLAYER_ENDED || status.state == PLAYER_FAILED) break;
        usleep(100000);
    }
    printf("state %d, audio: %s, reencoded %d\n", status.state, status.audio_desc, status.audio_reencoded);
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
