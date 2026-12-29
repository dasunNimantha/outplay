/* Host tests for the pure parts of the player: codec mapping, Load payloads, subtitle conversion. */
#include <libavcodec/avcodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/player/ffmpeg_compat.h"
#include "../src/player/media_info.h"
#include "../src/player/video_frames.h"
#include "../src/player/spectrum.h"
#include "../src/player/subtitles.h"
#include "../src/ui/settings.h"
#include <unistd.h>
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
                      .audio_sample_rate = 48000, .audio_profile = PROFILE_AAC_HE, .audio_extradata = he_aac,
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

static void test_dolby_vision(void) {
    CHECK(dolby_vision_profile_to_declare(AV_CODEC_ID_HEVC, 8, false, true) == 8);
    CHECK(dolby_vision_profile_to_declare(AV_CODEC_ID_HEVC, 5, false, true) == 5);
    CHECK(dolby_vision_profile_to_declare(AV_CODEC_ID_HEVC, 8, false, false) == 0);
    CHECK(dolby_vision_profile_to_declare(AV_CODEC_ID_HEVC, 7, true, true) == 0);
    CHECK(dolby_vision_profile_to_declare(AV_CODEC_ID_AV1, 10, false, true) == 0);

    LoadParams params = {.app_id = "a", .window_id = "w", .video_codec = "H265", .width = 3840, .height = 2160,
                         .dolby_vision_profile = 8};
    char *payload = build_load_payload(&params);
    CHECK_CONTAINS(payload, "\"DolbyHdrInfo\":{\"encryptionType\":\"clear\",\"profileId\":8,\"trackType\":\"single\"}");
    CHECK_CONTAINS(payload, "\"codec\":{\"video\":\"H265\"}");
    free(payload);

    params.dolby_vision_profile = 0;
    payload = build_load_payload(&params);
    CHECK(strstr(payload, "DolbyHdrInfo") == NULL);
    free(payload);
}

static void test_media_server_route(void) {
    CHECK(media_server_video_codec(AV_CODEC_ID_MPEG4));
    CHECK(media_server_video_codec(AV_CODEC_ID_MPEG2VIDEO));
    CHECK(!media_server_video_codec(AV_CODEC_ID_H264));
    CHECK(media_server_refuses_audio(AV_CODEC_ID_MP2, 1, 384000));
    CHECK(!media_server_refuses_audio(AV_CODEC_ID_MP2, 1, 192000));
    CHECK(!media_server_refuses_audio(AV_CODEC_ID_MP2, 2, 384000));
    CHECK(!media_server_refuses_audio(AV_CODEC_ID_MP3, 1, 320000));
    CHECK(media_server_plays_audio(AV_CODEC_ID_AC3) && !media_server_plays_audio(AV_CODEC_ID_DTS));
    /* a 1440x576 film, and the same header with the interlace flag */
    uint8_t vc1_header[] = {0x25, 0, 0, 1, 0x0f, 0xd3, 0xfe, 0x2c, 0xf1, 0x1f, 0x8a, 0x1f};
    CHECK(!vc1_may_be_interlaced(vc1_header, sizeof vc1_header));
    vc1_header[10] |= 0x40;
    CHECK(vc1_may_be_interlaced(vc1_header, sizeof vc1_header));
    CHECK(!vc1_may_be_interlaced(vc1_header, 10));
    char *uri = file_uri("/tmp/usb/sda1/Old films/Ça va (1999) #2.avi");
    CHECK(strcmp(uri, "file:///tmp/usb/sda1/Old%20films/%C3%87a%20va%20%281999%29%20%232.avi") == 0);
    char *payload = build_file_load_payload(uri, "com.dasun.outplay", "_Window_Id_3");
    CHECK(strcmp(payload, "{\"args\":[\"file:///tmp/usb/sda1/Old%20films/%C3%87a%20va%20%281999%29%20%232.avi\","
                          "{\"option\":{\"appId\":\"com.dasun.outplay\",\"windowId\":\"_Window_Id_3\"}}]}") == 0);
    free(payload);
    free(uri);
    uri = http_uri("http://nas:32469/object/1f/file.mpg?name=\"Ça va\"&x=%20");
    CHECK(strcmp(uri, "http://nas:32469/object/1f/file.mpg?name=%22%C3%87a%20va%22&x=%20") == 0);
    free(uri);
}

/* 34 pixels wide: a remainder after the 16-pixel vector loop for luma and the 8-pixel one for chroma. */
static void test_video_frame_convert(void) {
    enum { W = 34, H = 4 };
    uint16_t y10[W * H], u10[W / 2 * H / 2], v10[W / 2 * H / 2];
    for (int i = 0; i < W * H; i++) y10[i] = (uint16_t)((i * 7) % 1024);
    for (int i = 0; i < W / 2 * H / 2; i++) u10[i] = (uint16_t)((i * 13) % 1024), v10[i] = (uint16_t)(1023 - u10[i]);
    uint8_t luma[W * H], chroma[W * H / 2];
    const uint8_t *planes10[3] = {(const uint8_t *)y10, (const uint8_t *)u10, (const uint8_t *)v10};
    const int strides10[3] = {W * 2, W, W};
    video_frame_convert(planes10, strides10, true, W, H, luma, chroma);
    bool luma_ok = true, chroma_ok = true;
    for (int i = 0; i < W * H; i++) luma_ok &= luma[i] == y10[i] >> 2;
    for (int i = 0; i < W / 2 * H / 2; i++) chroma_ok &= chroma[2 * i] == u10[i] >> 2 && chroma[2 * i + 1] == v10[i] >> 2;
    CHECK(luma_ok);
    CHECK(chroma_ok);

    uint8_t y8[W * H], u8[W / 2 * H / 2], v8[W / 2 * H / 2];
    for (int i = 0; i < W * H; i++) y8[i] = (uint8_t)i;
    for (int i = 0; i < W / 2 * H / 2; i++) u8[i] = (uint8_t)(i * 3), v8[i] = (uint8_t)(255 - i);
    const uint8_t *planes8[3] = {y8, u8, v8};
    const int strides8[3] = {W, W / 2, W / 2};
    video_frame_convert(planes8, strides8, false, W, H, luma, chroma);
    CHECK(memcmp(luma, y8, sizeof y8) == 0);
    CHECK(chroma[2 * 5] == u8[5] && chroma[2 * 5 + 1] == v8[5] && chroma[2 * 16] == u8[16]);
}

static void test_settings(void) {
    char path[] = "/tmp/outplay-settings-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    unlink(path);
    settings_load(path); /* no file: the defaults */
    Settings *s = settings();
    CHECK(s->subtitle_scale == 1.0f && s->subtitle_colour == 0 && s->subtitle_background == SUBTITLE_OUTLINE);
    CHECK(s->seek_step_s == 30 && s->up_next && !s->subtitle_language[0] && !s->audio_language[0]);
    s->subtitle_colour = 1, s->subtitle_scale = 1.3f, s->subtitle_background = SUBTITLE_BOX, s->seek_step_s = 10, s->up_next = false;
    snprintf(s->subtitle_language, sizeof s->subtitle_language, "spa");
    snprintf(s->audio_language, sizeof s->audio_language, "jpn");
    snprintf(s->theme, sizeof s->theme, "dusk");
    CHECK(s->slideshow_s == 5 && !s->slideshow_music_on && !s->slideshow_music[0] && !s->show_hidden_folders);
    s->slideshow_s = 30, s->slideshow_music_on = true, s->show_hidden_folders = true;
    snprintf(s->slideshow_music, sizeof s->slideshow_music, "smb://ab/Music");
    snprintf(s->slideshow_music_name, sizeof s->slideshow_music_name, "Music");
    settings_save();
    memset(s, 0, sizeof *s);
    settings_load(path);
    CHECK(s->subtitle_colour == 1 && fabsf(s->subtitle_scale - 1.3f) < 0.001f && s->subtitle_background == SUBTITLE_BOX);
    CHECK(s->seek_step_s == 10 && !s->up_next && strcmp(s->subtitle_language, "spa") == 0 && strcmp(s->audio_language, "jpn") == 0);
    CHECK(s->slideshow_s == 30 && s->slideshow_music_on && strcmp(s->slideshow_music, "smb://ab/Music") == 0 && s->show_hidden_folders);
    CHECK(strcmp(s->theme, "dusk") == 0 && strcmp(settings_colour_name(1), "Yellow") == 0);
    /* values from a hand-edited or older file: out of range or unknown fall back */
    FILE *file = fopen(path, "w");
    fputs("{\"subtitle_colour\":99,\"subtitle_scale\":9,\"subtitle_background\":-1,\"subtitle_language\":\"xx\","
          "\"audio_language\":\"zzz\",\"seek_step_s\":7,\"view\":\"list\",\"slideshow_s\":4,\"slideshow_music_on\":true}",
          file);
    fclose(file);
    settings_load(path);
    CHECK(s->subtitle_colour == 0 && s->subtitle_scale == SUBTITLE_SCALE_MAX && s->subtitle_background == SUBTITLE_OUTLINE);
    CHECK(!s->subtitle_language[0] && !s->audio_language[0] && s->seek_step_s == 30 && strcmp(s->view, "list") == 0);
    CHECK(s->slideshow_s == 5 && !s->slideshow_music_on); /* on, but no folder chosen */
    unlink(path);
}

static void test_video_frame_layout(void) {
    /* 1080p: planes on pages, heights padded to the GPU's tiles, a guard after the last frame */
    VideoFrameLayout layout = video_frame_layout(1920, 1080, 8);
    CHECK(layout.chroma_offset % 4096 == 0 && layout.chroma_offset >= (size_t)1920 * 1088);
    CHECK(layout.slot_bytes % 4096 == 0 && layout.slot_bytes >= layout.chroma_offset + (size_t)1920 * 544);
    CHECK(layout.total_bytes >= layout.slot_bytes * 8 + 64 * 1024);
    layout = video_frame_layout(1281, 721, 2); /* odd sizes round down to even */
    CHECK(layout.chroma_offset >= (size_t)1280 * 736 && layout.slot_bytes >= layout.chroma_offset + (size_t)1280 * 368);
}

static void test_video_frames_full(void) {
    VideoFrameQueue q;
    CHECK(video_frames_init(&q, 64, 32, NULL));
    int stop = 0;
    CHECK(!video_frames_full(&q));
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++) video_frames_publish(&q, video_frames_acquire(&q, &stop), (i + 1) * 40);
    CHECK(video_frames_full(&q));
    bool is_new;
    video_frames_pick(&q, 40, &is_new); /* one on screen, the rest waiting: still full */
    CHECK(video_frames_full(&q));
    video_frames_destroy(&q);
}

static void test_video_frame_queue(void) {
    VideoFrameQueue q;
    CHECK(video_frames_init(&q, 64, 37, NULL)); /* odd height rounds down */
    CHECK(q.width == 64 && q.height == 36);
    int stop = 0;
    bool is_new;
    CHECK(video_frames_pick(&q, 0, &is_new) == NULL && !is_new);
    for (int i = 0; i < VIDEO_FRAME_COUNT; i++) video_frames_publish(&q, video_frames_acquire(&q, &stop), (i + 1) * 40);
    stop = 1;
    CHECK(video_frames_acquire(&q, &stop) == NULL); /* all taken: gives up once stopped */
    stop = 0;
    CHECK(!video_frames_due(&q, 39));
    CHECK(video_frames_due(&q, 40));
    const VideoFrame *shown = video_frames_pick(&q, 95, &is_new); /* 40 and 80 are due: the newest wins */
    CHECK(is_new && shown && shown->pts_ns == 80 && q.dropped == 1 && q.shown == 1);
    shown = video_frames_pick(&q, 100, &is_new); /* nothing newer due: the same picture stays */
    CHECK(!is_new && shown && shown->pts_ns == 80);
    CHECK(video_frames_waiting(&q) == VIDEO_FRAME_COUNT - 2);
    video_frames_drop_waiting(&q); /* a seek: the ones after 80 go, the picture on screen stays */
    CHECK(video_frames_waiting(&q) == 0 && !video_frames_due(&q, 1000));
    shown = video_frames_pick(&q, 1000, &is_new);
    CHECK(!is_new && shown && shown->pts_ns == 80);
    VideoFrame *frame = video_frames_acquire(&q, &stop);
    video_frames_release(&q, frame);
    CHECK(frame->state == VIDEO_FRAME_FREE);
    /* copied pictures are free as soon as another is on screen */
    VideoFrame *previous = (VideoFrame *)shown;
    video_frames_publish(&q, video_frames_acquire(&q, &stop), 1020);
    shown = video_frames_pick(&q, 1025, &is_new);
    CHECK(is_new && shown->pts_ns == 1020 && previous->state == VIDEO_FRAME_FREE);
    int fd;
    size_t luma_offset, chroma_offset;
    CHECK(!video_frames_shown_buffer(&q, &fd, &luma_offset, &chroma_offset)); /* not in GPU memory */
    /* in GPU memory, a picture off screen is kept one picture longer (the GPU may still draw from it) */
    q.gpu_buffer_fd = 7;
    previous = (VideoFrame *)shown;
    video_frames_publish(&q, video_frames_acquire(&q, &stop), 1040);
    shown = video_frames_pick(&q, 1050, &is_new);
    CHECK(is_new && shown->pts_ns == 1040 && previous->state == VIDEO_FRAME_RETIRED);
    video_frames_drop_waiting(&q); /* a seek keeps it too */
    CHECK(previous->state == VIDEO_FRAME_RETIRED);
    video_frames_publish(&q, video_frames_acquire(&q, &stop), 1080);
    shown = video_frames_pick(&q, 1090, &is_new);
    CHECK(is_new && previous->state == VIDEO_FRAME_RETIRED); /* one picture later: still kept */
    video_frames_publish(&q, video_frames_acquire(&q, &stop), 1120);
    shown = video_frames_pick(&q, 1130, &is_new);
    CHECK(is_new && previous->state == VIDEO_FRAME_FREE); /* two: free */
    CHECK(video_frames_shown_buffer(&q, &fd, &luma_offset, &chroma_offset) && fd == 7);
    CHECK(luma_offset == (size_t)(shown->luma - q.memory) && chroma_offset == (size_t)(shown->chroma - q.memory));
    q.gpu_buffer_fd = -1;
    video_frames_destroy(&q);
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
    test_dolby_vision();
    test_media_server_route();
    test_video_frame_convert();
    test_settings();
    test_video_frame_layout();
    test_video_frames_full();
    test_video_frame_queue();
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
