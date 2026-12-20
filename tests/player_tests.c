/* Host tests for the pure parts of the player: codec mapping, Load payloads, subtitle conversion. */
#include <libavcodec/avcodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/player/media_info.h"
#include "../src/player/spectrum.h"
#include "../src/player/subtitles.h"
#include <math.h>

static int failures;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                   \
        }                                                                 \
    } while (0)

#define CHECK_CONTAINS(haystack, needle)                                                   \
    do {                                                                                   \
        if (!strstr((haystack), (needle))) {                                               \
            fprintf(stderr, "%s:%d: missing %s in %s\n", __FILE__, __LINE__, (needle), (haystack)); \
            failures++;                                                                    \
        }                                                                                  \
    } while (0)

static void test_codec_names(void) {
    CHECK(strcmp(hw_video_codec_name(AV_CODEC_ID_HEVC), "H265") == 0);
    CHECK(strcmp(hw_video_codec_name(AV_CODEC_ID_H264), "H264") == 0);
    CHECK(hw_video_codec_name(AV_CODEC_ID_MPEG4) == NULL);
    CHECK(hw_audio_codec_name(AV_CODEC_ID_DTS) == NULL);
    CHECK(strcmp(hw_audio_codec_name(AV_CODEC_ID_EAC3), "AC3 PLUS") == 0);
    CHECK(hw_audio_codec_name(AV_CODEC_ID_TRUEHD) == NULL);
    CHECK(hw_audio_codec_name(AV_CODEC_ID_FLAC) == NULL);
}

static void test_aac_sample_rate(void) {
    const uint8_t aac_lc_48k_stereo[] = {0x11, 0x90};
    CHECK(aac_config_sample_rate(aac_lc_48k_stereo, 2) == 48000);
    const uint8_t he_aac_24k_core[] = {0x13, 0x10, 0x56, 0xE5, 0x98}; /* AOT 2 at 24 kHz + SBR extension */
    CHECK(aac_config_sample_rate(he_aac_24k_core, 5) == 24000);
    CHECK(aac_config_sample_rate(NULL, 0) == 0);
}

static void test_payload_hardware_audio(void) {
    LoadParams params = {.app_id = "com.dasun.outplay", .window_id = "_Window_Id_1", .video_codec = "H265",
                         .width = 1920, .height = 1080, .fps_num = 24000, .fps_den = 1001,
                         .first_pts_ns = 42000000, .audio_codec = "DTS", .audio_codec_id = AV_CODEC_ID_DTS,
                         .audio_channels = 6, .audio_sample_rate = 48000};
    char *payload = build_load_payload(&params);
    CHECK_CONTAINS(payload, "\"mediaTransportType\":\"BUFFERSTREAM\"");
    CHECK_CONTAINS(payload, "\"windowId\":\"_Window_Id_1\"");
    CHECK_CONTAINS(payload, "\"codec\":{\"video\":\"H265\",\"audio\":\"DTS\"}");
    CHECK_CONTAINS(payload, "\"ptsToDecode\":42000000");
    CHECK_CONTAINS(payload, "\"dtsInfo\":{\"channels\":6,\"frequency\":48.000}");
    CHECK_CONTAINS(payload, "\"videoFpsValue\":24000,\"videoFpsScale\":1001");
    CHECK(strstr(payload, "needAudio") == NULL);
    free(payload);
}

static void test_payload_pcm_and_silent(void) {
    LoadParams params = {.app_id = "a", .window_id = "w", .video_codec = "H264", .width = 1280, .height = 720,
                         .audio_codec = "PCM", .audio_codec_id = AV_CODEC_ID_TRUEHD, .audio_channels = 2,
                         .audio_sample_rate = 48000};
    char *payload = build_load_payload(&params);
    CHECK_CONTAINS(payload, "\"pcmInfo\":{\"channelMode\":\"stereo\",\"format\":\"S16LE\",\"sampleRate\":48.000");
    CHECK_CONTAINS(payload, "\"layout\":\"interleaved\"");
    free(payload);

    LoadParams silent = {.app_id = "a", .window_id = "w", .video_codec = "VP9", .width = 3840, .height = 2160};
    payload = build_load_payload(&silent);
    CHECK_CONTAINS(payload, "\"needAudio\":false");
    CHECK(strstr(payload, "\"audio\":") == NULL);
    free(payload);
}

static void test_payload_aac_and_opus(void) {
    const uint8_t he_aac[] = {0x13, 0x10, 0x56, 0xE5, 0x98};
    LoadParams aac = {.app_id = "a", .window_id = "w", .video_codec = "H264", .width = 1920, .height = 1080,
                      .audio_codec = "AAC", .audio_codec_id = AV_CODEC_ID_AAC, .audio_channels = 6,
                      .audio_sample_rate = 48000, .audio_profile = FF_PROFILE_AAC_HE, .audio_extradata = he_aac,
                      .audio_extradata_size = 5};
    char *payload = build_load_payload(&aac);
    CHECK_CONTAINS(payload, "\"aacInfo\":{\"channels\":6,\"format\":\"raw\",\"frequency\":24.000,\"profile\":5}");
    free(payload);

    const uint8_t opus_head[] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
    LoadParams opus = {.app_id = "a", .window_id = "w", .video_codec = "VP9", .width = 1920, .height = 1080,
                       .audio_codec = "OPUS", .audio_codec_id = AV_CODEC_ID_OPUS, .audio_channels = 2,
                       .audio_sample_rate = 48000, .audio_extradata = opus_head, .audio_extradata_size = 8};
    payload = build_load_payload(&opus);
    CHECK_CONTAINS(payload, "\"streamHeader\":\"T3B1c0hlYWQ=\"");
    free(payload);
}

static void test_media_server_route(void) {
    CHECK(media_server_video_codec(AV_CODEC_ID_MPEG4));
    CHECK(media_server_video_codec(AV_CODEC_ID_MPEG2VIDEO));
    CHECK(!media_server_video_codec(AV_CODEC_ID_H264));
    CHECK(media_server_refuses_audio(AV_CODEC_ID_MP2));
    CHECK(!media_server_refuses_audio(AV_CODEC_ID_MP3));
    char *uri = file_uri("/tmp/usb/sda1/Old films/Ça va (1999) #2.avi");
    CHECK(strcmp(uri, "file:///tmp/usb/sda1/Old%20films/%C3%87a%20va%20%281999%29%20%232.avi") == 0);
    char *payload = build_file_load_payload(uri, "com.dasun.outplay", "_Window_Id_3");
    CHECK(strcmp(payload, "{\"args\":[\"file:///tmp/usb/sda1/Old%20films/%C3%87a%20va%20%281999%29%20%232.avi\","
                          "{\"option\":{\"appId\":\"com.dasun.outplay\",\"windowId\":\"_Window_Id_3\"}}]}") == 0);
    free(payload);
    free(uri);
}

static void test_palette_to_rgba(void) {
    const uint32_t palette[2] = {0x00000000, 0xFF102030};
    uint8_t rgba[2 * 2 * 4];
    const uint8_t strided[] = {0, 1, 9, 1, 0, 9}; /* 2 wide, stride 3: the 9s are padding */
    subtitle_palette_to_rgba(strided, 3, 2, 2, palette, rgba);
    const uint8_t expected[] = {0, 0, 0, 0, 0x10, 0x20, 0x30, 0xFF, 0x10, 0x20, 0x30, 0xFF, 0, 0, 0, 0};
    CHECK(memcmp(rgba, expected, sizeof expected) == 0);
}

static void test_ass_to_plain(void) {
    char *plain = subtitle_ass_to_plain("0,0,Default,,0,0,0,,{\\i1}Hello,{\\b1} there{\\b0}\\Nsecond line");
    CHECK(strcmp(plain, "Hello, there\nsecond line") == 0);
    free(plain);
    plain = subtitle_ass_to_plain("1,0,Default,,0,0,0,,no\\hbreak");
    CHECK(strcmp(plain, "no break") == 0);
    free(plain);
}

static void test_subtitle_queue(void) {
    SubtitleQueue queue;
    subtitle_queue_init(&queue);
    SubtitleItem *first = calloc(1, sizeof *first), *second = calloc(1, sizeof *second);
    first->start_ns = 1, second->start_ns = 2;
    subtitle_queue_push(&queue, first);
    subtitle_queue_push(&queue, second);
    SubtitleItem *taken = NULL;
    unsigned generation = subtitle_queue_drain(&queue, &taken);
    CHECK(taken == first && taken->next == second && second->next == NULL);
    subtitle_queue_push(&queue, calloc(1, sizeof(SubtitleItem)));
    subtitle_queue_reset(&queue);
    SubtitleItem *after_reset = NULL;
    CHECK(subtitle_queue_drain(&queue, &after_reset) == generation + 1);
    CHECK(after_reset == NULL);
    subtitle_list_free(taken);
    subtitle_queue_destroy(&queue);
}

static void test_spectrum(void) {
    float samples[SPECTRUM_SAMPLES];
    for (int i = 0; i < SPECTRUM_SAMPLES; i++) samples[i] = 0.8f * sinf(2 * 3.14159265f * 1000 * i / 44100.0f);
    uint8_t bands[SPECTRUM_BANDS];
    spectrum_bands(samples, 44100, bands);
    int loudest = 0;
    for (int i = 1; i < SPECTRUM_BANDS; i++)
        if (bands[i] > bands[loudest]) loudest = i;
    float low = 40.0f * powf(16000.0f / 40.0f, (float)loudest / SPECTRUM_BANDS);
    float high = 40.0f * powf(16000.0f / 40.0f, (float)(loudest + 1) / SPECTRUM_BANDS);
    CHECK(low <= 1050 && high >= 950); /* the band holding 1 kHz */
    CHECK(bands[loudest] > 200);
    CHECK(bands[0] < 120); /* 40 Hz: far from the tone */
    float silence[SPECTRUM_SAMPLES] = {0};
    spectrum_bands(silence, 44100, bands);
    CHECK(bands[10] == 0);
}

int main(void) {
    test_spectrum();
    test_codec_names();
    test_aac_sample_rate();
    test_payload_hardware_audio();
    test_payload_pcm_and_silent();
    test_payload_aac_and_opus();
    test_media_server_route();
    test_palette_to_rgba();
    test_ass_to_plain();
    test_subtitle_queue();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("player tests passed\n");
    return 0;
}
