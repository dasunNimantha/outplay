/* Drives the real player over tests/paced_pipeline.c by a script, for tests/player_requests.py:
 *   player_script FILE COMMAND...
 * wait:MS  seek:MS  pause  subtitle:TRACK (-1 off)  show  close  open:FILE */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/core/util.h"
#include "../src/player/player.h"

static void wake(void) {}

static Player *open_file(const char *path) {
    PlayerOptions options = {.audio_stream = PLAYER_TRACK_DEFAULT, .subtitle_stream = PLAYER_TRACK_DEFAULT};
    return player_open(path, &options, "script", "window", wake);
}

static void show(Player *player) {
    PlayerStatus status;
    player_status(player, &status);
    int64_t position = player_position_pts_ns(player);
    printf("show state=%d seeking=%d position=%lld subtitle=%d subtitles=%d error=%s\n", status.state, status.seeking,
           position < 0 ? -1LL : (long long)((position - status.start_pts_ns) / 1000000), status.subtitle_track_current,
           status.subtitle_track_count, status.error);
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: %s FILE COMMAND...\n", argv[0]), 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    Player *player = open_file(argv[1]);
    for (int i = 2; i < argc; i++) {
        const char *colon = strchr(argv[i], ':'), *value = colon ? colon + 1 : "";
        if (str_starts(argv[i], "wait:")) {
            usleep((useconds_t)atoi(value) * 1000);
        } else if (str_starts(argv[i], "open:")) {
            player = open_file(value);
        } else if (!player) {
            continue;
        } else if (str_starts(argv[i], "seek:")) {
            player_seek_to(player, atoll(value) * 1000000);
        } else if (str_starts(argv[i], "subtitle:")) {
            player_select_subtitle(player, atoi(value));
        } else if (strcmp(argv[i], "pause") == 0) {
            player_toggle_pause(player);
        } else if (strcmp(argv[i], "show") == 0) {
            show(player);
        } else if (strcmp(argv[i], "close") == 0) {
            int64_t started_ms = mono_ms();
            player_close(player);
            player = NULL;
            printf("closed ms=%lld\n", (long long)(mono_ms() - started_ms));
        }
    }
    player_close(player);
    return 0;
}
