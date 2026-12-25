/* A slideshow's music through the real player: songs in order and round again, one that won't play
 * skipped, paused and stopped. Sound goes to SDL's dummy driver. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/util.h"
#include "../src/library/hidden.h"
#include "../src/ui/settings.h"
#include "../src/ui/slideshow_music.h"

#define SONG_SECONDS 1
#define SAMPLE_RATE 48000

static int failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

static void write_little(FILE *file, unsigned value, int bytes) {
    for (int i = 0; i < bytes; i++) fputc((int)(value >> (8 * i)) & 255, file);
}

static void write_silent_wav(const char *path) {
    unsigned data_bytes = SONG_SECONDS * SAMPLE_RATE * 2;
    FILE *file = fopen(path, "wb");
    fputs("RIFF", file), write_little(file, 36 + data_bytes, 4), fputs("WAVEfmt ", file);
    write_little(file, 16, 4), write_little(file, 1, 2), write_little(file, 1, 2);
    write_little(file, SAMPLE_RATE, 4), write_little(file, SAMPLE_RATE * 2, 4), write_little(file, 2, 2), write_little(file, 16, 2);
    fputs("data", file), write_little(file, data_bytes, 4);
    for (unsigned i = 0; i < data_bytes; i++) fputc(0, file);
    fclose(file);
}

/* Ticks as the viewer does until this song plays; false after timeout_ms. */
static bool plays_within(const char *song, int timeout_ms) {
    for (int64_t until = mono_ms() + timeout_ms; mono_ms() < until; usleep(20000)) {
        slideshow_music_tick();
        const char *title = slideshow_music_title();
        if (title && strcmp(title, song) == 0) return true;
    }
    return false;
}

static void tick_for(int duration_ms) {
    for (int64_t until = mono_ms() + duration_ms; mono_ms() < until; usleep(20000)) slideshow_music_tick();
}

/* An artist's folder: songs only in its albums, one album hidden, and a link leading back up. */
static void test_folders_below(void) {
    char artist[] = "/tmp/outplay-artist-XXXXXX";
    CHECK(mkdtemp(artist) != NULL);
    static const char *const ALBUMS[] = {"Album 1", "Album 1/Bonus", "Album 2", "Hidden"};
    static const char *const SONGS[] = {"Album 1/a.wav", "Album 1/Bonus/b.wav", "Album 2/c.wav", "Hidden/h.wav"};
    char path[320], link_path[320], keys_path[320], hidden_folder[320];
    for (size_t i = 0; i < ARRAY_LEN(ALBUMS); i++) snprintf(path, sizeof path, "%s/%s", artist, ALBUMS[i]), mkdir(path, 0755);
    for (size_t i = 0; i < ARRAY_LEN(SONGS); i++) snprintf(path, sizeof path, "%s/%s", artist, SONGS[i]), write_silent_wav(path);
    snprintf(link_path, sizeof link_path, "%s/Album 2/up", artist);
    CHECK(symlink(artist, link_path) == 0);
    snprintf(keys_path, sizeof keys_path, "%s/hidden.json", artist);
    snprintf(hidden_folder, sizeof hidden_folder, "%s/Hidden", artist);
    hidden_open(keys_path);
    hidden_set(hidden_folder, true);

    snprintf(settings()->slideshow_music, sizeof settings()->slideshow_music, "%s", artist);
    slideshow_music_play(NULL);
    CHECK(plays_within("a.wav", 5000));
    CHECK(plays_within("b.wav", 5000));
    CHECK(plays_within("c.wav", 5000));
    CHECK(plays_within("a.wav", 5000));
    CHECK(!plays_within("h.wav", 4 * SONG_SECONDS * 1000));
    slideshow_music_stop();
    hidden_close();

    unlink(link_path), unlink(keys_path);
    for (size_t i = 0; i < ARRAY_LEN(SONGS); i++) snprintf(path, sizeof path, "%s/%s", artist, SONGS[i]), unlink(path);
    for (size_t i = ARRAY_LEN(ALBUMS); i-- > 0;) snprintf(path, sizeof path, "%s/%s", artist, ALBUMS[i]), rmdir(path);
    CHECK(rmdir(artist) == 0);
}

int main(void) {
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    char folder[] = "/tmp/outplay-songs-XXXXXX", first[256], second[256], broken[256];
    CHECK(mkdtemp(folder) != NULL);
    snprintf(first, sizeof first, "%s/1.wav", folder);
    snprintf(second, sizeof second, "%s/2.wav", folder);
    snprintf(broken, sizeof broken, "%s/3.mp3", folder);
    write_silent_wav(first), write_silent_wav(second);
    FILE *file = fopen(broken, "wb");
    fputs("not music", file);
    fclose(file);

    Settings *prefs = settings();
    slideshow_music_play(NULL); /* none chosen */
    tick_for(300);
    CHECK(slideshow_music_title() == NULL);

    prefs->slideshow_music_on = true;
    snprintf(prefs->slideshow_music, sizeof prefs->slideshow_music, "%s", folder);
    slideshow_music_play(NULL);
    CHECK(plays_within("1.wav", 5000) && !slideshow_music_failed());
    CHECK(plays_within("2.wav", 5000));
    CHECK(plays_within("1.wav", 8000)); /* past the broken one, and round again */
    slideshow_music_pause();
    tick_for(SONG_SECONDS * 1000 + 1500);
    CHECK(slideshow_music_title() && strcmp(slideshow_music_title(), "1.wav") == 0); /* it waited */
    slideshow_music_play(NULL);
    CHECK(plays_within("2.wav", 5000));
    slideshow_music_stop();
    CHECK(slideshow_music_title() == NULL);

    unlink(first), unlink(second); /* only the broken one left: it gives up instead of trying for ever */
    slideshow_music_play(NULL);
    CHECK(plays_within("3.mp3", 5000));
    tick_for(1500);
    CHECK(slideshow_music_title() == NULL && slideshow_music_failed());
    write_silent_wav(first); /* the songs are back: starting the slideshow again tries them again */
    slideshow_music_play(NULL);
    CHECK(plays_within("1.wav", 5000));
    slideshow_music_stop();

    unlink(first), unlink(broken), rmdir(folder);

    test_folders_below();
    printf("%s\n", failures ? "slideshow music tests FAILED" : "slideshow music tests passed");
    return failures ? 1 : 0;
}
