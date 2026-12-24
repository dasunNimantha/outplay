/* A stand-in for the player in the laptop preview: no decoding, just a believable status (tracks,
 * duration, a running clock, one subtitle line), so the playback screens can be looked at. */
#include <libavformat/avformat.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/util.h"
#include "../../src/library/entries.h"
#include "../../src/player/player.h"
#include "../../src/player/spectrum.h"

struct Player {
    PlayerStatus status;
    SubtitleQueue subtitles;
    int64_t started_ms, start_ns;
    bool paused;
    int64_t paused_at_ns;
};

static void add_track(PlayerTrack *tracks, int *count, int stream, const char *label) {
    tracks[*count].stream_index = stream;
    snprintf(tracks[*count].label, sizeof tracks[*count].label, "%s", label);
    (*count)++;
}

Player *player_open(const char *url, const PlayerOptions *options, const char *app_id, const char *window_id, void (*wake)(void)) {
    (void)url, (void)app_id, (void)window_id, (void)wake;
    Player *p = calloc(1, sizeof *p);
    subtitle_queue_init(&p->subtitles);
    PlayerStatus *s = &p->status;
    s->state = PLAYER_PLAYING;
    s->duration_ns = 22LL * 60 * 1000000000LL;
    s->video_width = 1920, s->video_height = 1080, s->video_aspect = 16.0 / 9;
    snprintf(s->video_format, sizeof s->video_format, "HEVC");
    s->video_bit_depth = 10;
    snprintf(s->audio_format, sizeof s->audio_format, "DTS 5.1");
    s->audio_in_software = true;
    add_track(s->audio_tracks, &s->audio_track_count, 1, "English · DTS 5.1");
    add_track(s->audio_tracks, &s->audio_track_count, 2, "English · AAC 5.1");
    s->audio_track_current = 0;
    add_track(s->subtitle_tracks, &s->subtitle_track_count, 3, "English · VobSub");
    add_track(s->subtitle_tracks, &s->subtitle_track_count, 4, "Spanish · VobSub");
    s->subtitle_track_current = 0;
    s->opened_ms = 7, s->loaded_ms = 336, s->first_frame_ms = 501;
    for (int i = 0; i < 6; i++) s->chapter_starts_ns[s->chapter_count++] = i * 220LL * 1000000000LL;
    p->start_ns = options->start_ms * 1000000LL;
    p->started_ms = mono_ms();
    if (media_type_of(url) == MEDIA_AUDIO) { /* music: the real tags and length, no picture */
        memset(s, 0, sizeof *s);
        s->state = PLAYER_PLAYING;
        s->opened_ms = 5;
        AVFormatContext *format = NULL;
        if (avformat_open_input(&format, url, NULL, NULL) == 0) {
            avformat_find_stream_info(format, NULL);
            s->duration_ns = format->duration > 0 ? format->duration * 1000 : 0;
            const char *keys[] = {"title", "artist", "album", "date"};
            char *fields[] = {s->meta_title, s->meta_artist, s->meta_album, s->meta_year};
            size_t sizes[] = {sizeof s->meta_title, sizeof s->meta_artist, sizeof s->meta_album, sizeof s->meta_year};
            for (int i = 0; i < 4; i++) {
                const AVDictionaryEntry *tag = av_dict_get(format->metadata, keys[i], NULL, 0);
                snprintf(fields[i], sizes[i], "%s", tag ? tag->value : "");
            }
            for (unsigned i = 0; i < format->nb_streams; i++)
                if (format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                    s->sample_rate = format->streams[i]->codecpar->sample_rate;
                    snprintf(s->audio_format, sizeof s->audio_format, "%s stereo", avcodec_get_name(format->streams[i]->codecpar->codec_id));
                    break;
                }
            avformat_close_input(&format);
        }
        return p;
    }
    SubtitleItem *line = calloc(1, sizeof *line);
    line->start_ns = 0, line->end_ns = SUBTITLE_OPEN_END;
    line->text = strdup("How you doin'?");
    subtitle_queue_push(&p->subtitles, line);
    return p;
}

void player_status(Player *p, PlayerStatus *out) {
    *out = p->status;
    out->paused = p->paused;
    out->buffered_pts_ns = player_position_pts_ns(p) + 40LL * 1000000000LL;
}

int64_t player_position_pts_ns(Player *p) {
    if (p->paused) return p->paused_at_ns;
    return p->start_ns + (mono_ms() - p->started_ms) * 1000000LL;
}

int64_t player_frame_age_ms(Player *p) {
    (void)p;
    return 0;
}

void player_toggle_pause(Player *p) {
    if (!p->paused) p->paused_at_ns = player_position_pts_ns(p);
    else p->start_ns = p->paused_at_ns, p->started_ms = mono_ms();
    p->paused = !p->paused;
}

void player_seek_to(Player *p, int64_t content_ns) {
    p->start_ns = p->paused_at_ns = content_ns;
    p->started_ms = mono_ms();
}

void player_seek_relative(Player *p, int64_t delta_ns) { player_seek_to(p, player_position_pts_ns(p) + delta_ns); }
bool player_seek_chapter(Player *p, int direction) {
    player_seek_relative(p, direction * 220LL * 1000000000LL);
    return true;
}
void player_select_subtitle(Player *p, int track) { p->status.subtitle_track_current = track; }
SubtitleQueue *player_subtitles(Player *p) { return &p->subtitles; }

void player_close(Player *p) {
    if (!p) return;
    subtitle_queue_destroy(&p->subtitles);
    free(p);
}

/* Bars that move like music: a few slow waves and a beat, from the clock. */
bool player_spectrum(Player *p, uint8_t *bands) {
    double t = player_position_pts_ns(p) / 1e9;
    double beat = pow(fabs(sin(t * 3.6)), 6);
    for (int i = 0; i < SPECTRUM_BANDS; i++) {
        double x = (double)i / SPECTRUM_BANDS;
        double level = 0.55 * (1 - x) + 0.25 * sin(t * 2.1 + i * 0.37) + 0.15 * sin(t * 5.3 - i * 0.9) + 0.35 * beat * (1 - x);
        bands[i] = (uint8_t)(fmin(1, fmax(0, level)) * 255);
    }
    return true;
}

bool player_video_frame_due(Player *p) { return (void)p, false; }

bool player_video_frame(Player *p, const uint8_t **luma, const uint8_t **chroma, int *width, int *height, bool *is_new) {
    (void)p, (void)luma, (void)chroma, (void)width, (void)height, (void)is_new;
    return false;
}

bool player_video_frame_buffer(Player *p, int *fd, size_t *luma_offset, size_t *chroma_offset) {
    (void)p, (void)fd, (void)luma_offset, (void)chroma_offset;
    return false;
}
