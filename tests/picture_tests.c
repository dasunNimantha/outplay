/* Photos through the real loader (src/library/picture.c): sizes, rotation and where the colours land.
 *   picture_tests <folder of tests/pictures>
 * Formats the FFmpeg it runs with can't read are skipped: HEIF tile grids need 7.1, AV1 needs dav1d. */
#define _GNU_SOURCE
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/library/picture.h"

static int failures, skipped;

typedef struct {
    int x_percent, y_percent; /* where in the picture as shown */
    unsigned char r, g, b;    /* roughly */
} Sample;

/* flat colours survive the encoding almost exactly; wrong colour range or matrix moves them further */
static bool near(unsigned char value, unsigned char expected) { return abs((int)value - (int)expected) <= 12; }

static void check_picture(const char *folder, const char *name, int expected_w, int expected_h, const Sample *samples,
                          int sample_count, bool supported) {
    char path[512], error[128] = "";
    snprintf(path, sizeof path, "%s/%s", folder, name);
    if (!supported) {
        printf("skip %s: this FFmpeg can't read it\n", name);
        skipped++;
        return;
    }
    int w = 0, h = 0, full_w = 0, full_h = 0;
    unsigned char *rgba = picture_load(path, 960, 960, &w, &h, &full_w, &full_h, error, sizeof error);
    if (!rgba) {
        printf("FAIL %s: %s\n", name, error);
        failures++;
        return;
    }
    bool ok = full_w == expected_w && full_h == expected_h && (double)w / h > (double)expected_w / expected_h - 0.02 &&
              (double)w / h < (double)expected_w / expected_h + 0.02;
    if (!ok) printf("FAIL %s: %dx%d (full %dx%d), expected %dx%d\n", name, w, h, full_w, full_h, expected_w, expected_h);
    for (int i = 0; i < sample_count; i++) {
        const unsigned char *pixel = rgba + ((size_t)(samples[i].y_percent * (h - 1) / 100) * w + samples[i].x_percent * (w - 1) / 100) * 4;
        if (!near(pixel[0], samples[i].r) || !near(pixel[1], samples[i].g) || !near(pixel[2], samples[i].b)) {
            printf("FAIL %s: at %d%%,%d%% %d,%d,%d, expected about %d,%d,%d\n", name, samples[i].x_percent, samples[i].y_percent,
                   pixel[0], pixel[1], pixel[2], samples[i].r, samples[i].g, samples[i].b);
            ok = false;
        }
    }
    if (ok) printf("ok %s: %dx%d (full %dx%d)\n", name, w, h, full_w, full_h);
    else failures++;
    free(rgba);
}

/* An EXIF block that points far outside itself: ignored, not followed. */
static void check_bad_exif(void) {
    static const unsigned char PHOTO[] = {0xFF, 0xD8, 0xFF, 0xE1, 0, 24, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0,
                                          0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xD9};
    char path[] = "/tmp/outplay-exif-XXXXXX.jpg", error[128];
    int fd = mkstemps(path, 4), w, h;
    bool written = fd >= 0 && write(fd, PHOTO, sizeof PHOTO) == (ssize_t)sizeof PHOTO;
    if (fd >= 0) close(fd);
    unsigned char *rgba = picture_load(path, 100, 100, &w, &h, NULL, NULL, error, sizeof error);
    if (!written || rgba) printf("FAILED bad EXIF\n"), failures++;
    free(rgba);
    unlink(path);
}

int main(int argc, char **argv) {
    const char *folder = argc > 1 ? argv[1] : "tests/pictures";
    /* the quadrants as stored: red, green / blue, white; yellow in the bottom-right corner */
    static const Sample UPRIGHT[] = {{25, 25, 220, 30, 30}, {75, 25, 30, 200, 30}, {25, 75, 30, 30, 220},
                                     {75, 75, 240, 240, 240}, {99, 99, 250, 200, 0}};
    /* turned 90 degrees clockwise: blue, red / white, green; yellow in the bottom-left corner */
    static const Sample TURNED[] = {{25, 25, 30, 30, 220}, {75, 25, 220, 30, 30}, {25, 75, 240, 240, 240},
                                    {75, 75, 30, 200, 30}, {1, 99, 250, 200, 0}};
    /* mirrored (HEIF imir, with irot for 5 and 7), as EXIF orientations 2, 4, 5 and 7 show them */
    static const Sample MIRRORED_2[] = {{25, 25, 30, 200, 30}, {75, 25, 220, 30, 30}, {25, 75, 240, 240, 240},
                                        {75, 75, 30, 30, 220}, {1, 99, 250, 200, 0}};
    static const Sample MIRRORED_4[] = {{25, 25, 30, 30, 220}, {75, 25, 240, 240, 240}, {25, 75, 220, 30, 30},
                                        {75, 75, 30, 200, 30}, {99, 1, 250, 200, 0}};
    static const Sample TRANSPOSED_5[] = {{25, 25, 220, 30, 30}, {75, 25, 30, 30, 220}, {25, 75, 30, 200, 30},
                                          {75, 75, 240, 240, 240}, {99, 99, 250, 200, 0}};
    static const Sample TRANSVERSE_7[] = {{25, 25, 240, 240, 240}, {75, 25, 30, 200, 30}, {25, 75, 30, 30, 220},
                                          {75, 75, 220, 30, 30}, {1, 1, 250, 200, 0}};
    bool tile_grids = LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(61, 9, 100);
    bool heif = LIBAVFORMAT_VERSION_INT >= AV_VERSION_INT(61, 1, 100);
    /* FFmpeg's own av1 decoder needs hardware: only dav1d decodes AVIF here */
    bool av1 = avcodec_find_decoder_by_name("libdav1d") != NULL;
    check_bad_exif();
    check_picture(folder, "grid.heic", 1920, 1440, UPRIGHT, 5, tile_grids);
    check_picture(folder, "rotated.heic", 1440, 1920, TURNED, 5, tile_grids);
    check_picture(folder, "single.heic", 640, 480, UPRIGHT, 5, heif);
    check_picture(folder, "photo.avif", 640, 480, UPRIGHT, 5, av1);
    check_picture(folder, "orientation-2.heic", 640, 480, MIRRORED_2, 5, heif);
    check_picture(folder, "orientation-4.heic", 640, 480, MIRRORED_4, 5, heif);
    check_picture(folder, "orientation-5.heic", 480, 640, TRANSPOSED_5, 5, heif);
    check_picture(folder, "orientation-7.heic", 480, 640, TRANSVERSE_7, 5, heif);
    printf("%s (%d skipped)\n", failures ? "picture tests FAILED" : "picture tests passed", skipped);
    return failures ? 1 : 0;
}
