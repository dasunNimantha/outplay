#define _GNU_SOURCE
#include "player.h"

#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <pthread.h>
#include <SDL2/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <strings.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../third_party/cJSON.h"
#include "../capabilities.h"
#include "../core/util.h"
#include "../library/media_open.h"
#include "../library/share_relay.h"
#include "../library/vfs.h"
#include "ffmpeg_compat.h"
#include "media_info.h"
#include "pipeline.h"
#include "spectrum.h"
#include "video_decoder.h"
#include "video_frames.h"

#define TAG "player"
#define NS_PER_SEC 1000000000LL
#define NO_PTS INT64_MIN
#define LOAD_TIMEOUT_MS 10000
/* After a seek the first keyframe can land later than the target (sparse keyframes or a coarse
   index): the pipeline would wait for the target, so it is moved to the keyframe. */
#define SEEK_LATE_KEYFRAME_NS (1 * NS_PER_SEC)
#define STATS_INTERVAL_MS 10000
/* A seek has landed once a shown frame is this close to its target (the keyframe is before it). */
#define SEEK_SETTLE_BEFORE_NS (15 * NS_PER_SEC)
#define SEEK_SETTLE_AFTER_NS (5 * NS_PER_SEC)
/* how long a media server time report can take to arrive */
#define REPORT_DELAY_MAX_MS 1000

static const AVRational NS_TIME_BASE = {1, (int)NS_PER_SEC};

/* Surround the TV can't decode (DTS, TrueHD) is sent on as Dolby Digital 5.1 at this rate, the
   highest AC3 allows: the TV plays AC3 itself and passes it on to a soundbar or receiver. */
#define REENCODE_BIT_RATE 640000
/* A full buffer stays full while paused; resuming ends the wait at once. */
#define PAUSED_FEED_RETRY_MS 500
/* no picture this long after the pipeline loaded: the decoder isn't going to show one */
#define FIRST_PICTURE_TIMEOUT_MS 10000
#define REENCODE_RESYNC_NS (100 * 1000000LL)

#define PLAYER_MAX_SIDECARS 8
/* Subtitle tracks from files next to the video carry this plus their index as stream index. */
#define SIDECAR_STREAM_BASE 100000

typedef struct {
    AVCodecContext *decoder;
    SwrContext *resampler;
    /* what the resampler was made for: a stream can change these part-way */
    AVChannelLayout resampler_layout;
    int resampler_format, resampler_rate;
    int out_rate, out_channels;
    int64_t next_pts_ns; /* where the last decoded frame ended: WMA packets hold several, only the first with a time */
    uint8_t *pcm;
    int pcm_capacity; /* bytes */
    /* re-encoding to AC3: decoded frames gather in the fifo until there is a whole AC3 frame */
    AVCodecContext *encoder;
    AVAudioFifo *fifo;
    AVFrame *encoder_frame;
    AVPacket *encoded;
    uint8_t **planes;
    int planes_capacity; /* samples per plane */
    int64_t base_pts_ns;     /* of the first sample sent since opening or seeking; NO_PTS until then */
    int64_t encoded_samples; /* sent to the encoder since then: the next frame's pts, in samples */
} SoftwareAudio;

/* Video the TV can't play (10-bit H.264, MPEG-4 that isn't a local file): decoded on a thread of its own and drawn by the
   UI, timed by the sound played through SDL (as music is), or by the wall clock without sound. */
#define VIDEO_PACKET_CAPACITY 256
typedef struct {
    VideoDecoder *decoder; /* set: this file plays this way */
    VideoFrameQueue frames;
    pthread_t thread;
    bool thread_started;
    /* Under the player lock: the packets for the decoder thread (NULL is the end of the file). */
    AVPacket *packets[VIDEO_PACKET_CAPACITY];
    int packet_head, packet_count;
    pthread_cond_t packets_changed;
    int generation;       /* bumped by each seek: the decoder thread flushes */
    int64_t show_from_pts_ns; /* pictures before this are decoded but not shown (a seek's target) */
    int64_t landed_pts_ns; /* the first picture to show after a seek; NO_PTS until decoded */
    int64_t landed_ms;     /* when it was decoded */
    bool decoder_done;    /* every picture up to the end of the file is decoded */
    /* owned by the player thread, no lock */
    SDL_AudioDeviceID device;
    int64_t queued_end_ns;
    bool sound_held;      /* after a seek, until the pictures from where it landed are ready */
    int64_t held_since_ms;
    int64_t wall_base_pts_ns, wall_base_ms; /* the clock without sound */
} SoftwareVideo;

struct Player {
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t lock; /* status, requests */
    pthread_cond_t wakeup;
    pthread_mutex_t pipeline_lock; /* StarfishMediaAPIs calls come from both threads */
    void (*wake)(void);
    char *url, *app_id, *window_id;
    PlayerOptions options;

    /* requests from the UI thread (under lock) */
    volatile int stop;
    volatile int seek_pending;
    /* reads are interrupted for a pending seek only once the main loop can carry it out */
    volatile int seeks_allowed;
    int64_t seek_target_ns; /* content time */
    int64_t last_read_pts_ns; /* the last video packet read, for telling an early end from a real one */
    /* music: band levels with the time they are heard at, newest at spectrum_head - 1 (under lock) */
    struct {
        int64_t pts_ns;
        uint8_t bands[SPECTRUM_BANDS];
    } spectrum[96];
    int spectrum_head, spectrum_count;
    float spectrum_samples[SPECTRUM_SAMPLES];
    int spectrum_fill;
    int64_t spectrum_start_ns; /* the time of spectrum_samples[0] */
    int subtitle_request;   /* subtitle_tracks index + 1, 0 = none pending; -1 = off */
    bool paused;

    PlayerStatus status;
    SubtitleQueue subtitles;
    /* subtitle files next to the video (Film.en.srt): decoded whole when the file opens */
    struct {
        char label[112];
        SubtitleItem *items; /* in order, content time */
    } sidecars[PLAYER_MAX_SIDECARS];
    int sidecar_count;
    int sidecar_current; /* -1: none shown */

    /* pipeline state (events arrive on LG's threads) */
    Pipeline *pipeline;
    bool loaded, unloaded;
    bool first_frame_seen;
    /* Position clock: getCurrentPlaytime() stays 0 on webOS 10, but FRAMEREADY (about every 200 ms)
       carries the shown frame's timestamp; between events the clock runs on. */
    int64_t clock_frame_pts_ns, clock_frame_mono_ms;
    int64_t seek_clock_target_ns; /* stream timestamp a pending seek is going to */
    int events_logged;
    int64_t t0_ms;
    int64_t loaded_mono_ms; /* when the pipeline finished loading; 0 before */

    /* player-thread state */
    AVFormatContext *format;
    AVStream *video, *audio, *subtitle;
    AVBSFContext *annexb;
    AVPacket *packet, *filtered;
    SoftwareAudio soft_audio;
    bool audio_in_software;
    AVCodecContext *subtitle_decoder;
    int64_t start_pts_ns;
    int64_t audio_floor_pts_ns;  /* drop audio before this (seek target) */
    int64_t pending_seek_check_ns; /* target of the last seek, until its first video packet */
    bool eos_pushed;
    SoftwareVideo soft_video;
    bool interlaced; /* VC-1 with interlaced pictures */
    ShareRelay *relay; /* the file, for the media server, when it is on a share it can't read */
    bool through_media_server; /* the TV opens and demuxes the file itself: nothing is fed */
    int64_t media_server_report_base_ns; /* its time reports count from the last seek: its target */
    int64_t media_server_seek_mono_ms;
    int64_t last_stats_ms;
    long long last_cpu_ticks;
    /* feed counters for the stats log */
    long fed_units[3], full_waits[3];
    int64_t last_fed_pts_ns[3];
};

/* ---- small helpers */

static int64_t to_ns(int64_t ts, AVRational time_base) {
    return ts == AV_NOPTS_VALUE ? NO_PTS : av_rescale_q(ts, time_base, NS_TIME_BASE);
}

static int64_t packet_pts_ns(const AVPacket *pkt, const AVStream *st) {
    int64_t ts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
    return to_ns(ts, st->time_base);
}

static void notify(Player *p) {
    if (p->wake) p->wake();
}

static void fail(Player *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(Player *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&p->lock);
    if (p->status.state != PLAYER_FAILED) {
        p->status.state = PLAYER_FAILED;
        vsnprintf(p->status.error, sizeof p->status.error, fmt, ap);
        LOGI(TAG, "failed: %s", p->status.error);
    }
    pthread_mutex_unlock(&p->lock);
    va_end(ap);
    notify(p);
}

static void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }

static struct timespec deadline_after(int ms) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    int64_t ns = until.tv_nsec + ms * 1000000LL;
    until.tv_sec += (time_t)(ns / NS_PER_SEC);
    until.tv_nsec = (long)(ns % NS_PER_SEC);
    return until;
}

/* Sleeps up to ms; a stop, a seek, a subtitle change, or pausing and resuming end it early. (Music has no
   subtitles and never takes such a request, so it mustn't wait for one.) */
static void wait_for_request(Player *p, int ms) {
    struct timespec until = deadline_after(ms);
    pthread_mutex_lock(&p->lock);
    if (!p->stop && !p->seek_pending && !(p->video && p->subtitle_request)) pthread_cond_timedwait(&p->wakeup, &p->lock, &until);
    pthread_mutex_unlock(&p->lock);
}

static bool interrupted(const Player *p) { return p->stop || (p->seek_pending && p->seeks_allowed); }

static int interrupt_callback(void *opaque) { return interrupted(opaque); }

static const char *language_name(const char *code) {
    static const struct { const char *code, *name; } LANGUAGES[] = {
        {"eng", "English"}, {"chi", "Chinese"}, {"zho", "Chinese"}, {"dan", "Danish"}, {"dut", "Dutch"},
        {"nld", "Dutch"}, {"fin", "Finnish"}, {"fre", "French"}, {"fra", "French"}, {"ger", "German"},
        {"deu", "German"}, {"jpn", "Japanese"}, {"nob", "Norwegian"}, {"nor", "Norwegian"}, {"por", "Portuguese"},
        {"spa", "Spanish"}, {"swe", "Swedish"}, {"ita", "Italian"}, {"kor", "Korean"}, {"rus", "Russian"},
        {"sin", "Sinhala"}, {"tam", "Tamil"}, {"hin", "Hindi"}, {"ara", "Arabic"}, {"pol", "Polish"},
        {"cze", "Czech"}, {"ces", "Czech"}, {"gre", "Greek"}, {"ell", "Greek"}, {"heb", "Hebrew"}, {"hun", "Hungarian"},
        {"ind", "Indonesian"}, {"tur", "Turkish"}, {"tha", "Thai"}, {"vie", "Vietnamese"}, {"ukr", "Ukrainian"},
        {"rum", "Romanian"}, {"ron", "Romanian"}, {"bul", "Bulgarian"}, {"hrv", "Croatian"}, {"srp", "Serbian"},
        {"slv", "Slovenian"}, {"slo", "Slovak"}, {"slk", "Slovak"}, {"cat", "Catalan"}, {"may", "Malay"},
        {"msa", "Malay"}, {"per", "Persian"}, {"fas", "Persian"}, {"ben", "Bengali"}, {"urd", "Urdu"},
        {"tel", "Telugu"}, {"mal", "Malayalam"}, {"est", "Estonian"}, {"lav", "Latvian"}, {"lit", "Lithuanian"},
        {"ice", "Icelandic"}, {"isl", "Icelandic"}, {"fil", "Filipino"}};
    for (size_t i = 0; code && i < ARRAY_LEN(LANGUAGES); i++)
        if (strcmp(code, LANGUAGES[i].code) == 0) return LANGUAGES[i].name;
    return code;
}

static const char *channel_desc(int channels) {
    switch (channels) {
    case 1: return "mono";
    case 2: return "stereo";
    case 3: return "3.0";
    case 4: return "4.0";
    case 5: return "5.0";
    case 6: return "5.1";
    case 7: return "6.1";
    case 8: return "7.1";
    default: return "";
    }
}

/* What people call the format, rather than FFmpeg's codec name. */
static const char *format_name(enum AVCodecID codec) {
    switch (codec) {
    case AV_CODEC_ID_AAC: return "AAC";
    case AV_CODEC_ID_AC3: return "Dolby Digital";
    case AV_CODEC_ID_EAC3: return "Dolby Digital Plus";
    case AV_CODEC_ID_TRUEHD: return "Dolby TrueHD";
    case AV_CODEC_ID_DTS: return "DTS";
    case AV_CODEC_ID_FLAC: return "FLAC";
    case AV_CODEC_ID_OPUS: return "Opus";
    case AV_CODEC_ID_VORBIS: return "Vorbis";
    case AV_CODEC_ID_MP3: return "MP3";
    case AV_CODEC_ID_MP2: return "MP2";
    case AV_CODEC_ID_MPEG4: return "MPEG-4 (DivX/XviD)";
    case AV_CODEC_ID_MSMPEG4V1:
    case AV_CODEC_ID_MSMPEG4V2:
    case AV_CODEC_ID_MSMPEG4V3: return "DivX 3";
    case AV_CODEC_ID_WMV1:
    case AV_CODEC_ID_WMV2:
    case AV_CODEC_ID_WMV3: return "WMV";
    case AV_CODEC_ID_VC1: return "VC-1";
    case AV_CODEC_ID_FLV1: return "Sorenson H.263";
    case AV_CODEC_ID_H263: return "H.263";
    case AV_CODEC_ID_MPEG1VIDEO: return "MPEG-1";
    case AV_CODEC_ID_MPEG2VIDEO: return "MPEG-2";
    case AV_CODEC_ID_MJPEG: return "Motion JPEG";
    case AV_CODEC_ID_DVD_SUBTITLE: return "VobSub";
    case AV_CODEC_ID_HDMV_PGS_SUBTITLE: return "PGS";
    case AV_CODEC_ID_DVB_SUBTITLE: return "DVB";
    case AV_CODEC_ID_SUBRIP:
    case AV_CODEC_ID_TEXT: return "SRT";
    case AV_CODEC_ID_ASS:
    case AV_CODEC_ID_SSA: return "ASS";
    case AV_CODEC_ID_WEBVTT: return "WebVTT";
    case AV_CODEC_ID_MOV_TEXT: return "Text";
    default: break;
    }
    const AVCodecDescriptor *descriptor = avcodec_descriptor_get(codec);
    if (descriptor && strncmp(descriptor->name, "pcm_", 4) == 0) return "PCM";
    return descriptor ? descriptor->name : "unknown";
}

/* "English · DTS 5.1", plus the track's title when it says something else ("Commentary"). */
static void describe_track(const AVStream *st, char *out, size_t size) {
    const AVDictionaryEntry *lang = av_dict_get(st->metadata, "language", NULL, 0);
    const AVDictionaryEntry *title = av_dict_get(st->metadata, "title", NULL, 0);
    const char *name = lang && strcmp(lang->value, "und") != 0 ? language_name(lang->value) : "Unknown language";
    char format[48];
    const char *channels = st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO ? channel_desc(st->codecpar->ch_layout.nb_channels) : "";
    snprintf(format, sizeof format, "%s%s%s", format_name(st->codecpar->codec_id), *channels ? " " : "", channels);
    bool title_adds = title && *title->value && !strstr(format, title->value) && !strstr(title->value, format);
    snprintf(out, size, "%s · %s%s%s", name, format, title_adds ? " · " : "", title_adds ? title->value : "");
    if (st->disposition & AV_DISPOSITION_FORCED) snprintf(out + strlen(out), size - strlen(out), " · forced");
}

static void log_stats(Player *p) {
    int64_t now = mono_ms();
    if (now - p->last_stats_ms < STATS_INTERVAL_MS) return;
    long pages_total = 0, pages_resident = 0;
    FILE *statm = fopen("/proc/self/statm", "r");
    if (statm) {
        if (fscanf(statm, "%ld %ld", &pages_total, &pages_resident) != 2) pages_resident = 0;
        fclose(statm);
    }
    long long cpu_ticks = 0;
    FILE *stat = fopen("/proc/self/stat", "r");
    if (stat) {
        unsigned long user = 0, system = 0;
        if (fscanf(stat, "%*d %*s %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &user, &system) == 2)
            cpu_ticks = (long long)(user + system);
        fclose(stat);
    }
    if (p->last_stats_ms) {
        double seconds = (now - p->last_stats_ms) / 1000.0;
        double cpu_percent = (cpu_ticks - p->last_cpu_ticks) * 100.0 / sysconf(_SC_CLK_TCK) / seconds;
        int64_t playtime = player_position_pts_ns(p);
        LOGI(TAG, "stats: cpu %.0f%% of one core, rss %ld MB, position %lld ms, paused %d; fed video %ld (to %lld ms, %ld full waits), audio %ld (to %lld ms, %ld full waits)",
             cpu_percent, pages_resident * (sysconf(_SC_PAGESIZE) / 1024) / 1024, (long long)(playtime / 1000000), p->paused,
             p->fed_units[PIPELINE_ES_VIDEO], (long long)(p->last_fed_pts_ns[PIPELINE_ES_VIDEO] / 1000000),
             p->full_waits[PIPELINE_ES_VIDEO], p->fed_units[PIPELINE_ES_AUDIO],
             (long long)(p->last_fed_pts_ns[PIPELINE_ES_AUDIO] / 1000000), p->full_waits[PIPELINE_ES_AUDIO]);
    }
    p->last_stats_ms = now;
    p->last_cpu_ticks = cpu_ticks;
}

/* ---- pipeline events (called on LG's threads) */

static void on_pipeline_event(int type, int64_t num, const char *str, void *user) {
    Player *p = user;
    if (type != PIPELINE_EVENT_FRAMEREADY && type != PIPELINE_EVENT_CURRENT_TIME && type != PIPELINE_EVENT_BUFFER_RANGE && p->events_logged < 60) {
        p->events_logged++;
        LOGI(TAG, "pipeline event 0x%x %lld %.200s", type, (long long)num, str ? str : "");
    }
    switch (type) {
    case PIPELINE_EVENT_LOADCOMPLETED:
        pthread_mutex_lock(&p->lock);
        p->loaded = true;
        p->status.loaded_ms = mono_ms() - p->t0_ms;
        pthread_cond_broadcast(&p->wakeup);
        pthread_mutex_unlock(&p->lock);
        break;
    case PIPELINE_EVENT_UNLOADCOMPLETED:
        pthread_mutex_lock(&p->lock);
        p->unloaded = true;
        pthread_cond_broadcast(&p->wakeup);
        pthread_mutex_unlock(&p->lock);
        break;
    case PIPELINE_EVENT_FRAMEREADY:
    case PIPELINE_EVENT_VIDEO_INFO:
        pthread_mutex_lock(&p->lock);
        /* Frames still in flight from before a seek are not the new position. */
        bool settles_seek = num >= p->seek_clock_target_ns - SEEK_SETTLE_BEFORE_NS &&
                            num <= p->seek_clock_target_ns + SEEK_SETTLE_AFTER_NS;
        if (type == PIPELINE_EVENT_FRAMEREADY && !p->through_media_server && (!p->status.seeking || settles_seek)) {
            p->clock_frame_pts_ns = num;
            p->clock_frame_mono_ms = mono_ms();
            p->status.seeking = false;
        }
        if (!p->first_frame_seen) {
            p->first_frame_seen = true;
            p->status.first_frame_ms = mono_ms() - p->t0_ms;
            LOGI(TAG, "first frame after %lld ms (event 0x%x, %lld)", (long long)p->status.first_frame_ms, type,
                 (long long)num);
        }
        pthread_mutex_unlock(&p->lock);
        notify(p);
        break;
    case PIPELINE_EVENT_CURRENT_TIME:
        if (!p->through_media_server) break;
        pthread_mutex_lock(&p->lock);
        /* one still on its way from before a seek counts from the old base */
        bool after_seek = num <= mono_ms() - p->media_server_seek_mono_ms + REPORT_DELAY_MAX_MS;
        if (!p->status.seeking || after_seek) {
            int64_t shown_pts_ns = p->start_pts_ns + p->media_server_report_base_ns + num * 1000000;
            p->clock_frame_pts_ns = shown_pts_ns;
            p->clock_frame_mono_ms = mono_ms();
            p->status.seeking = false;
        }
        pthread_mutex_unlock(&p->lock);
        notify(p);
        break;
    case PIPELINE_EVENT_ENDOFSTREAM:
        pthread_mutex_lock(&p->lock);
        /* a seek to the very end gets no position report before this */
        if (p->through_media_server) p->status.seeking = false;
        if (p->status.state == PLAYER_PLAYING) p->status.state = PLAYER_ENDED;
        pthread_mutex_unlock(&p->lock);
        notify(p);
        break;
    case PIPELINE_EVENT_INT_ERROR:
    case PIPELINE_EVENT_STR_ERROR:
        fail(p, "The TV's decoder reported error %lld%s%s", (long long)num, str && *str ? ": " : "", str ? str : "");
        break;
    default: break;
    }
}

/* ---- opening */

static AVStream *best_stream(AVFormatContext *fmt, enum AVMediaType type, int related) {
    int index = av_find_best_stream(fmt, type, -1, related, NULL, 0);
    /* a song's embedded cover is a one-picture "video" stream (MJPEG, PNG): not the video to play */
    if (index >= 0 && type == AVMEDIA_TYPE_VIDEO && (fmt->streams[index]->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
        index = -1;
        for (unsigned i = 0; i < fmt->nb_streams && index < 0; i++)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(fmt->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC))
                index = (int)i;
    }
    return index >= 0 ? fmt->streams[index] : NULL;
}

/* Matroska and MP4 headers carry everything the pipeline and the decoders need; probing would
   software-decode the first frames (hundreds of ms for HEVC on this CPU). */
static bool stream_params_known(const AVStream *st) {
    const AVCodecParameters *par = st->codecpar;
    if (par->codec_id == AV_CODEC_ID_NONE) return false;
    if (par->codec_type == AVMEDIA_TYPE_VIDEO) return par->width > 0 && par->height > 0;
    if (par->codec_type == AVMEDIA_TYPE_AUDIO) return par->sample_rate > 0 && par->ch_layout.nb_channels > 0;
    return true;
}

static bool all_stream_params_known(const AVFormatContext *fmt) {
    bool has_video = false;
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        const AVStream *st = fmt->streams[i];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(st->disposition & AV_DISPOSITION_ATTACHED_PIC))
            has_video = true;
        if ((st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO || st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) &&
            !stream_params_known(st))
            return false;
    }
    return has_video;
}

/* A media server can stall a new connection for a few seconds (Plex's DLNA server did, right after
   a previous stream was cut off), so network opens are tried a few times. */
#define OPEN_ATTEMPTS 3

static int open_once(Player *p) {
    p->format = avformat_alloc_context();
    p->format->interrupt_callback = (AVIOInterruptCB){interrupt_callback, p};
    AVDictionary *options = NULL;
    av_dict_set(&options, "user_agent", "Outplay", 0);
    av_dict_set(&options, "rw_timeout", "15000000", 0);
    av_dict_set(&options, "reconnect", "1", 0);
    int err = media_open(&p->format, p->url, &options); /* frees the context on failure */
    av_dict_free(&options);
    return err;
}

static bool open_input(Player *p) {
    bool network = strstr(p->url, "://") != NULL;
    int err = AVERROR_EXIT; /* stays so when stopped before the first attempt */
    for (int attempt = 1; attempt <= OPEN_ATTEMPTS && !p->stop; attempt++) {
        err = open_once(p);
        if (err >= 0 || !network || err == AVERROR_HTTP_NOT_FOUND || err == AVERROR_HTTP_FORBIDDEN) break;
        char reason[128];
        av_strerror(err, reason, sizeof reason);
        LOGI(TAG, "open attempt %d failed (%s)%s", attempt, reason, attempt < OPEN_ATTEMPTS ? "; trying again" : "");
        if (attempt < OPEN_ATTEMPTS) wait_for_request(p, 700 * attempt);
    }
    if (err < 0) {
        char reason[128];
        av_strerror(err, reason, sizeof reason);
        if (!p->stop) fail(p, "Couldn't open the file (%s)", reason);
        return false;
    }
    const char *format_name = p->format->iformat->name;
    bool skip_probe = (strstr(format_name, "matroska") || strstr(format_name, "mov")) && all_stream_params_known(p->format);
    if (!skip_probe && avformat_find_stream_info(p->format, NULL) < 0) {
        if (!p->stop) fail(p, "Couldn't read the file's streams");
        return false;
    }
    LOGI(TAG, "opened %s (%s%s) in %lld ms", p->url, format_name, skip_probe ? ", header only" : "",
         (long long)(mono_ms() - p->t0_ms));
    return true;
}

static bool open_annexb_filter(Player *p) {
    enum AVCodecID codec = p->video->codecpar->codec_id;
    const char *filter_name = codec == AV_CODEC_ID_H264 ? "h264_mp4toannexb" : codec == AV_CODEC_ID_HEVC ? "hevc_mp4toannexb" : NULL;
    if (!filter_name) return true;
    const AVBitStreamFilter *filter = av_bsf_get_by_name(filter_name);
    if (!filter || av_bsf_alloc(filter, &p->annexb) < 0) return false;
    avcodec_parameters_copy(p->annexb->par_in, p->video->codecpar);
    p->annexb->time_base_in = p->video->time_base;
    return av_bsf_init(p->annexb) >= 0;
}

static AVCodecContext *new_ac3_encoder(int sample_rate) {
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AC3);
    if (!codec) return NULL;
    AVCodecContext *encoder = avcodec_alloc_context3(codec);
    encoder->sample_rate = sample_rate;
    av_channel_layout_copy(&encoder->ch_layout, &(AVChannelLayout)AV_CHANNEL_LAYOUT_5POINT1);
    encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
    encoder->bit_rate = REENCODE_BIT_RATE;
    encoder->time_base = (AVRational){1, sample_rate};
    if (avcodec_open2(encoder, codec, NULL) < 0) avcodec_free_context(&encoder);
    return encoder;
}

static bool open_ac3_encoder(SoftwareAudio *sa) {
    AVCodecContext *encoder = new_ac3_encoder(sa->out_rate);
    if (!encoder) return false;
    sa->encoder = encoder;
    sa->out_channels = 6;
    sa->fifo = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, 6, encoder->frame_size * 4);
    sa->encoder_frame = av_frame_alloc();
    sa->encoder_frame->nb_samples = encoder->frame_size;
    sa->encoder_frame->format = AV_SAMPLE_FMT_FLTP;
    av_channel_layout_copy(&sa->encoder_frame->ch_layout, &(AVChannelLayout)AV_CHANNEL_LAYOUT_5POINT1);
    sa->encoder_frame->sample_rate = sa->out_rate;
    av_frame_get_buffer(sa->encoder_frame, 0);
    sa->encoded = av_packet_alloc();
    sa->base_pts_ns = NO_PTS;
    return true;
}

/* After a seek: the encoder holds back the last samples it was given, which belong before the seek,
   so it starts over, and so does the timeline of the frames sent to it. */
static void restart_ac3_encoder(SoftwareAudio *sa) {
    AVCodecContext *encoder = new_ac3_encoder(sa->out_rate);
    if (encoder) avcodec_free_context(&sa->encoder), sa->encoder = encoder;
    av_audio_fifo_reset(sa->fifo);
    sa->base_pts_ns = NO_PTS;
}

/* surround: keep more than two channels, re-encoded to AC3 for the TV's decoder; otherwise (and for
   music, which plays through SDL) the sound becomes stereo PCM. */
static int64_t sound_frame_pts_ns(SoftwareAudio *sa, const AVFrame *frame, const AVPacket *pkt, const AVStream *stream) {
    int64_t pts = to_ns(frame->best_effort_timestamp, stream->time_base);
    if (pts == NO_PTS) pts = sa->next_pts_ns;
    if (pts == NO_PTS && pkt) pts = packet_pts_ns(pkt, stream); /* WMA Pro's first frame of all has no time either */
    if (pts != NO_PTS && frame->sample_rate > 0) sa->next_pts_ns = pts + (int64_t)frame->nb_samples * NS_PER_SEC / frame->sample_rate;
    return pts;
}

static void flush_software_audio(SoftwareAudio *sa) {
    if (sa->decoder) avcodec_flush_buffers(sa->decoder);
    sa->next_pts_ns = NO_PTS;
}

static bool open_software_audio(Player *p, bool surround) {
    SoftwareAudio *sa = &p->soft_audio;
    const AVCodec *codec = avcodec_find_decoder(p->audio->codecpar->codec_id);
    if (!codec) return false;
    sa->decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(sa->decoder, p->audio->codecpar);
    sa->decoder->pkt_timebase = p->audio->time_base;
    if (avcodec_open2(sa->decoder, codec, NULL) < 0) return false;
    int in_rate = sa->decoder->sample_rate;
    sa->out_rate = in_rate == 44100 || in_rate == 48000 ? in_rate : 48000;
    sa->out_channels = 2;
    sa->next_pts_ns = NO_PTS;
    if (surround && sa->decoder->ch_layout.nb_channels > 2 && !open_ac3_encoder(sa))
        LOGI(TAG, "no AC3 encoder: %d-channel sound goes out as stereo", sa->decoder->ch_layout.nb_channels);
    return true;
}

/* The resampler is created on the first decoded frame: some decoders only report their channel
   layout and sample format then. Joined files and broadcasts also change them part-way. */
static bool ensure_resampler(SoftwareAudio *sa, const AVFrame *frame) {
    /* a layout the decoder left unspecified (only a channel count): the usual one for that count */
    AVChannelLayout in_layout = {0};
    if (frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&in_layout, frame->ch_layout.nb_channels);
    else if (av_channel_layout_copy(&in_layout, &frame->ch_layout) < 0) return false;
    if (sa->resampler) {
        if (sa->resampler_format == frame->format && sa->resampler_rate == frame->sample_rate &&
            av_channel_layout_compare(&sa->resampler_layout, &in_layout) == 0) {
            av_channel_layout_uninit(&in_layout);
            return true;
        }
        LOGI(TAG, "the sound changes to %d channels at %d Hz", in_layout.nb_channels, frame->sample_rate);
        swr_free(&sa->resampler);
    }
    AVChannelLayout out_layout = sa->encoder ? (AVChannelLayout)AV_CHANNEL_LAYOUT_5POINT1 : (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
    enum AVSampleFormat out_format = sa->encoder ? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_S16;
    int allocated = swr_alloc_set_opts2(&sa->resampler, &out_layout, out_format, sa->out_rate, &in_layout,
                                        (enum AVSampleFormat)frame->format, frame->sample_rate, 0, NULL);
    av_channel_layout_uninit(&sa->resampler_layout);
    sa->resampler_layout = in_layout;
    sa->resampler_format = frame->format, sa->resampler_rate = frame->sample_rate;
    if (allocated < 0 || !sa->resampler || swr_init(sa->resampler) < 0) {
        swr_free(&sa->resampler);
        return false;
    }
    return true;
}

static void close_software_audio(SoftwareAudio *sa) {
    avcodec_free_context(&sa->decoder);
    swr_free(&sa->resampler);
    av_channel_layout_uninit(&sa->resampler_layout);
    free(sa->pcm);
    avcodec_free_context(&sa->encoder);
    if (sa->fifo) av_audio_fifo_free(sa->fifo);
    av_frame_free(&sa->encoder_frame);
    av_packet_free(&sa->encoded);
    if (sa->planes) av_freep(&sa->planes[0]);
    av_freep(&sa->planes);
    memset(sa, 0, sizeof *sa);
}

static void open_subtitle_decoder(Player *p) {
    avcodec_free_context(&p->subtitle_decoder);
    if (!p->subtitle) return;
    const AVCodec *codec = avcodec_find_decoder(p->subtitle->codecpar->codec_id);
    if (!codec) {
        LOGI(TAG, "no decoder for subtitle codec %s", avcodec_get_name(p->subtitle->codecpar->codec_id));
        return;
    }
    p->subtitle_decoder = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(p->subtitle_decoder, p->subtitle->codecpar);
    p->subtitle_decoder->pkt_timebase = p->subtitle->time_base;
    if (avcodec_open2(p->subtitle_decoder, codec, NULL) < 0) avcodec_free_context(&p->subtitle_decoder);
}

static void queue_sidecar(Player *p);

static void select_subtitle(Player *p, int track) {
    if (p->subtitle) p->subtitle->discard = AVDISCARD_ALL;
    int stream_index = track >= 0 ? p->status.subtitle_tracks[track].stream_index : -1;
    bool sidecar = stream_index >= SIDECAR_STREAM_BASE;
    p->subtitle = stream_index >= 0 && !sidecar ? p->format->streams[stream_index] : NULL;
    p->sidecar_current = sidecar ? stream_index - SIDECAR_STREAM_BASE : -1;
    if (p->subtitle) p->subtitle->discard = AVDISCARD_DEFAULT;
    open_subtitle_decoder(p);
    subtitle_queue_reset(&p->subtitles);
    queue_sidecar(p);
    pthread_mutex_lock(&p->lock);
    p->status.subtitle_track_current = track;
    pthread_mutex_unlock(&p->lock);
    notify(p);
}

static void add_track(PlayerTrack *tracks, int *count, AVStream *st) {
    if (*count >= PLAYER_MAX_TRACKS) return;
    PlayerTrack *track = &tracks[(*count)++];
    track->stream_index = st->index;
    describe_track(st, track->label, sizeof track->label);
}

static int track_of_stream(const PlayerTrack *tracks, int count, int stream_index) {
    for (int i = 0; i < count; i++)
        if (tracks[i].stream_index == stream_index) return i;
    return -1;
}

static const char *two_letter_language(const char *code);

/* A stream's language tag in any form ("eng", "ENG", "en", both forms of "fre"/"fra") as the name it
   shares with the others; an unknown tag as itself, in lower case. */
static void tag_language_name(const char *tag, char *out, size_t size) {
    char lower[16];
    size_t length = 0;
    for (; tag[length] && length < sizeof lower - 1; length++) lower[length] = (char)tolower((unsigned char)tag[length]);
    lower[length] = 0;
    const char *name = length == 2 ? two_letter_language(lower) : language_name(lower);
    snprintf(out, size, "%s", name ? name : lower);
}

static bool same_language(const AVStream *st, const char *wanted) {
    const AVDictionaryEntry *tag = av_dict_get(st->metadata, "language", NULL, 0);
    if (!tag || !wanted[0]) return false;
    char name[48];
    tag_language_name(tag->value, name, sizeof name);
    return strcmp(name, language_name(wanted)) == 0;
}

static bool is_forced_subtitle(const Player *p, int track) {
    const PlayerTrack *subtitle = &p->status.subtitle_tracks[track];
    return subtitle->stream_index < SIDECAR_STREAM_BASE
               ? (p->format->streams[subtitle->stream_index]->disposition & AV_DISPOSITION_FORCED) != 0
               : strstr(subtitle->label, "forced") != NULL;
}

/* A subtitle track in this language: a stream tagged with it, or a subtitle file whose label starts
   with its name ("English · SRT · file"). Forced tracks only cover foreign lines: last resort. */
static int subtitle_track_in(const Player *p, const char *wanted) {
    const PlayerStatus *s = &p->status;
    const char *name = language_name(wanted);
    int forced = -1;
    for (int i = 0; i < s->subtitle_track_count; i++) {
        int stream = s->subtitle_tracks[i].stream_index;
        bool matches = stream < SIDECAR_STREAM_BASE ? same_language(p->format->streams[stream], wanted)
                                                    : strncmp(s->subtitle_tracks[i].label, name, strlen(name)) == 0 &&
                                                          s->subtitle_tracks[i].label[strlen(name)] == ' ';
        if (!matches) continue;
        if (!is_forced_subtitle(p, i)) return i;
        if (forced < 0) forced = i;
    }
    return forced;
}

/* The name of a stream's language, "" when the file doesn't say. */
static void stream_language(const AVStream *st, char *out, size_t size) {
    const AVDictionaryEntry *tag = st ? av_dict_get(st->metadata, "language", NULL, 0) : NULL;
    out[0] = 0;
    if (tag && strcmp(tag->value, "und") != 0) tag_language_name(tag->value, out, size);
}

/* Discs and streaming releases carry a forced track per dub: only the one in the language being heard
   is meant to be read. A track or sound without a language gets the benefit of the doubt. */
static bool is_forced_for_another_language(const Player *p, int track) {
    int stream = p->status.subtitle_tracks[track].stream_index;
    if (stream >= SIDECAR_STREAM_BASE || !is_forced_subtitle(p, track)) return false;
    char subtitle_language[48], sound_language[48];
    stream_language(p->format->streams[stream], subtitle_language, sizeof subtitle_language);
    stream_language(p->audio, sound_language, sizeof sound_language);
    return subtitle_language[0] && sound_language[0] && strcmp(subtitle_language, sound_language) != 0;
}

/* The subtitles to show when nobody chose any, -1 for none. Subtitle tracks in a file are usually
   there to be read: the first one shows unless another is flagged default or forced. Subtitle files
   come after the file's own tracks. */
static int default_subtitle_track(const Player *p) {
    const PlayerStatus *s = &p->status;
    bool skipped_forced = false;
    for (int i = 0; i < s->subtitle_track_count; i++) {
        int stream = s->subtitle_tracks[i].stream_index;
        if (stream >= SIDECAR_STREAM_BASE) break;
        if (is_forced_for_another_language(p, i)) skipped_forced = true;
        else if (p->format->streams[stream]->disposition & (AV_DISPOSITION_DEFAULT | AV_DISPOSITION_FORCED)) return i;
    }
    if (skipped_forced) {
        /* such files list many languages, so the first full track is as arbitrary as the first forced one */
        char sound_language[48];
        stream_language(p->audio, sound_language, sizeof sound_language);
        int track = subtitle_track_in(p, sound_language);
        if (track >= 0) return track;
    }
    for (int i = 0; i < s->subtitle_track_count; i++)
        if (!is_forced_subtitle(p, i)) return i;
    for (int i = 0; i < s->subtitle_track_count; i++)
        if (!is_forced_for_another_language(p, i)) return i;
    return -1;
}

static void choose_streams(Player *p) {
    AVFormatContext *fmt = p->format;
    PlayerStatus *s = &p->status;
    p->video = best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1);
    p->audio = best_stream(fmt, AVMEDIA_TYPE_AUDIO, p->video ? p->video->index : -1);
    int requested_audio = p->options.audio_stream;
    if (requested_audio >= 0 && requested_audio < (int)fmt->nb_streams &&
        fmt->streams[requested_audio]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
        p->audio = fmt->streams[requested_audio];
    else if (requested_audio == PLAYER_TRACK_DEFAULT && p->options.audio_language[0] && p->audio &&
             !same_language(p->audio, p->options.audio_language))
        for (unsigned i = 0; i < fmt->nb_streams; i++)
            if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && same_language(fmt->streams[i], p->options.audio_language)) {
                p->audio = fmt->streams[i];
                break;
            }
    pthread_mutex_lock(&p->lock); /* the UI copies the track lists while they are filled */
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        AVStream *st = fmt->streams[i];
        st->discard = st == p->video || st == p->audio ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
        if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) add_track(s->audio_tracks, &s->audio_track_count, st);
        if (st->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
        add_track(s->subtitle_tracks, &s->subtitle_track_count, st);
    }
    s->audio_track_current = p->audio ? track_of_stream(s->audio_tracks, s->audio_track_count, p->audio->index) : -1;
    for (int i = 0; i < p->sidecar_count && s->subtitle_track_count < PLAYER_MAX_TRACKS; i++) {
        PlayerTrack *track = &s->subtitle_tracks[s->subtitle_track_count++];
        track->stream_index = SIDECAR_STREAM_BASE + i;
        snprintf(track->label, sizeof track->label, "%s", p->sidecars[i].label);
    }
    int default_subtitle = default_subtitle_track(p);
    int requested_subtitle = p->options.subtitle_stream;
    if (requested_subtitle == PLAYER_TRACK_DEFAULT && strcmp(p->options.subtitle_language, PLAYER_SUBTITLES_FORCED_ONLY) == 0) {
        /* subtitles off, but lines in another language still need reading */
        default_subtitle = -1;
        for (int i = 0; default_subtitle < 0 && i < s->subtitle_track_count; i++)
            if (is_forced_subtitle(p, i) && !is_forced_for_another_language(p, i)) default_subtitle = i;
    } else if (requested_subtitle == PLAYER_TRACK_DEFAULT && p->options.subtitle_language[0]) {
        int preferred = subtitle_track_in(p, p->options.subtitle_language);
        if (preferred >= 0) default_subtitle = preferred;
    }
    if (requested_subtitle == PLAYER_TRACK_OFF) default_subtitle = -1;
    else if (requested_subtitle >= 0) {
        int track = track_of_stream(s->subtitle_tracks, s->subtitle_track_count, requested_subtitle);
        if (track >= 0) default_subtitle = track;
    }
    s->subtitle_track_current = -1;
    pthread_mutex_unlock(&p->lock);
    if (default_subtitle >= 0) select_subtitle(p, default_subtitle);
}

/* Bit depth from the codec header when the container didn't say (header-only opening skips
   FFmpeg's probing): hvcC byte 21 holds bitDepthLumaMinus8; avcC's profile 110 is High 10. */
static int video_bit_depth(const AVCodecParameters *par) {
    if (par->bits_per_raw_sample > 0) return par->bits_per_raw_sample;
    if (par->format == AV_PIX_FMT_YUV420P10LE) return 10;
    const uint8_t *header = par->extradata;
    if (par->codec_id == AV_CODEC_ID_HEVC && par->extradata_size > 22 && header[0] == 1) return 8 + (header[21] & 7);
    if (par->codec_id == AV_CODEC_ID_H264 && par->extradata_size > 1 && header[0] == 1 && header[1] == 110) return 10;
    if (par->codec_id == AV_CODEC_ID_VC1) return 8; /* its Advanced Profile has VP9_3's number */
    if (par->profile == PROFILE_HEVC_MAIN_10 || par->profile == PROFILE_VP9_2 || par->profile == PROFILE_VP9_3) return 10;
    return 8;
}

static void read_chapters(Player *p) {
    PlayerStatus *s = &p->status;
    s->chapter_count = 0;
    for (unsigned i = 0; i < p->format->nb_chapters && s->chapter_count < PLAYER_MAX_CHAPTERS; i++) {
        const AVChapter *chapter = p->format->chapters[i];
        int64_t start = to_ns(chapter->start, chapter->time_base) - p->start_pts_ns;
        if (start < 0) start = 0;
        s->chapter_starts_ns[s->chapter_count++] = start;
    }
}

static void describe_video(Player *p) {
    const AVCodecParameters *v = p->video->codecpar;
    const char *profile = avcodec_profile_name(v->codec_id, v->profile);
    int bit_depth = video_bit_depth(v);
    const char *depth = bit_depth >= 10 ? " 10-bit" : "";
    PlayerStatus *s = &p->status;
    s->video_width = v->width, s->video_height = v->height;
    AVRational sar = av_guess_sample_aspect_ratio(p->format, p->video, NULL);
    s->video_aspect = v->height > 0 ? (double)v->width / v->height * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0) : 16.0 / 9;
    static const struct {
        enum AVCodecID codec;
        const char *name;
    } VIDEO_FORMATS[] = {{AV_CODEC_ID_HEVC, "HEVC"}, {AV_CODEC_ID_H264, "H.264"}, {AV_CODEC_ID_VP9, "VP9"},
                         {AV_CODEC_ID_AV1, "AV1"}, {AV_CODEC_ID_VP8, "VP8"},
                         {AV_CODEC_ID_MPEG4, "MPEG-4"}, {AV_CODEC_ID_MPEG2VIDEO, "MPEG-2"},
                         {AV_CODEC_ID_MPEG1VIDEO, "MPEG-1"}, {AV_CODEC_ID_MJPEG, "MJPEG"},
                         {AV_CODEC_ID_MSMPEG4V1, "DivX 3"}, {AV_CODEC_ID_MSMPEG4V2, "DivX 3"},
                         {AV_CODEC_ID_MSMPEG4V3, "DivX 3"},
                         {AV_CODEC_ID_WMV1, "WMV"}, {AV_CODEC_ID_WMV2, "WMV"}, {AV_CODEC_ID_WMV3, "WMV"},
                         {AV_CODEC_ID_VC1, "VC-1"}, {AV_CODEC_ID_FLV1, "H.263"}, {AV_CODEC_ID_H263, "H.263"}};
    snprintf(s->video_format, sizeof s->video_format, "%s", avcodec_get_name(v->codec_id));
    for (size_t i = 0; i < ARRAY_LEN(VIDEO_FORMATS); i++)
        if (VIDEO_FORMATS[i].codec == v->codec_id) snprintf(s->video_format, sizeof s->video_format, "%s", VIDEO_FORMATS[i].name);
    s->video_bit_depth = bit_depth;
    snprintf(s->video_desc, sizeof s->video_desc, "%s%s%s%s · %dx%d", avcodec_get_name(v->codec_id), profile ? " " : "",
             profile ? profile : "", depth, v->width, v->height);
}

static void describe_streams(Player *p) {
    pthread_mutex_lock(&p->lock);
    PlayerStatus *s = &p->status;
    if (p->video) describe_video(p);
    if (p->audio) {
        const AVCodecParameters *a = p->audio->codecpar;
        snprintf(s->audio_desc, sizeof s->audio_desc, "%s %s · %s", format_name(a->codec_id), channel_desc(a->ch_layout.nb_channels),
                 p->soft_audio.encoder ? "decoded by Outplay, sent as Dolby Digital 5.1"
                 : p->audio_in_software ? "decoded by Outplay" : "TV decoder");
        const char *channels = channel_desc(a->ch_layout.nb_channels);
        snprintf(s->audio_format, sizeof s->audio_format, "%s%s%s", format_name(a->codec_id), *channels ? " " : "", channels);
        s->audio_in_software = p->audio_in_software;
        s->audio_reencoded = p->soft_audio.encoder != NULL;
    } else {
        snprintf(s->audio_desc, sizeof s->audio_desc, "no audio");
    }
    s->duration_ns = p->format->duration > 0 ? p->format->duration * 1000 : 0;
    s->start_pts_ns = p->start_pts_ns;
    if (p->audio) {
        /* tags: the container's, or (Ogg, Opus) the audio stream's */
        static const struct {
            const char *key;
            size_t offset, size;
        } TAGS[] = {{"title", offsetof(PlayerStatus, meta_title), sizeof s->meta_title},
                    {"artist", offsetof(PlayerStatus, meta_artist), sizeof s->meta_artist},
                    {"album", offsetof(PlayerStatus, meta_album), sizeof s->meta_album},
                    {"date", offsetof(PlayerStatus, meta_year), sizeof s->meta_year}};
        for (size_t i = 0; i < ARRAY_LEN(TAGS); i++) {
            const AVDictionaryEntry *tag = av_dict_get(p->format->metadata, TAGS[i].key, NULL, 0);
            if (!tag) tag = av_dict_get(p->audio->metadata, TAGS[i].key, NULL, 0);
            if (!tag && strcmp(TAGS[i].key, "artist") == 0) tag = av_dict_get(p->format->metadata, "album_artist", NULL, 0);
            snprintf((char *)s + TAGS[i].offset, TAGS[i].size, "%s", tag ? tag->value : "");
        }
        if (strlen(s->meta_year) > 4) s->meta_year[4] = 0; /* "2019-05-03" shows as 2019 */
        s->sample_rate = p->audio->codecpar->sample_rate;
    }
    read_chapters(p);
    pthread_mutex_unlock(&p->lock);
}

/* ---- feeding */

/* A decoder that neither shows a picture nor reports an error would leave a black screen for good. */
static void watch_first_picture(Player *p) {
    pthread_mutex_lock(&p->lock);
    bool silent = p->loaded_mono_ms && !p->first_frame_seen && !p->paused && p->status.state == PLAYER_PLAYING &&
                  mono_ms() - p->loaded_mono_ms > FIRST_PICTURE_TIMEOUT_MS;
    pthread_mutex_unlock(&p->lock);
    if (silent) fail(p, "The TV's decoder showed no picture for %s", p->status.video_desc);
}

static void apply_subtitle_request(Player *p);

/* Feeds one access unit, waiting while the pipeline's buffer is full. False when a seek or stop
   interrupted the wait (the unit is dropped). */
static bool feed(Player *p, const void *data, size_t size, int64_t pts_ns, int es) {
    for (int attempt = 0;; attempt++) {
        pthread_mutex_lock(&p->pipeline_lock);
        PipelineFeedResult result = pipeline_feed(p->pipeline, data, size, pts_ns, es);
        pthread_mutex_unlock(&p->pipeline_lock);
        if (result == PIPELINE_FED) {
            p->fed_units[es]++;
            p->last_fed_pts_ns[es] = pts_ns;
            if (es == PIPELINE_ES_VIDEO) {
                pthread_mutex_lock(&p->lock);
                p->status.buffered_pts_ns = pts_ns;
                pthread_mutex_unlock(&p->lock);
            }
            return true;
        }
        if (result == PIPELINE_REJECTED) {
            if (attempt == 0) LOGI(TAG, "%s unit at %lld ms rejected", es == PIPELINE_ES_VIDEO ? "video" : "audio",
                                   (long long)(pts_ns / 1000000));
            return true;
        }
        if (attempt == 0) p->full_waits[es]++;
        apply_subtitle_request(p); /* here, as this wait lasts as long as a pause does */
        if (interrupted(p) || p->status.state == PLAYER_FAILED) return false;
        log_stats(p);
        watch_first_picture(p);
        /* a full buffer drains at the playback rate, and not at all while paused: polling it every
           5 ms only burns CPU; the wait ends early for a request */
        wait_for_request(p, p->paused ? PAUSED_FEED_RETRY_MS : attempt < 4 ? 5 : 25);
    }
}

static bool feed_video_packet(Player *p, AVPacket *pkt) {
    if (!p->annexb) {
        int64_t pts = packet_pts_ns(pkt, p->video);
        return pts == NO_PTS || feed(p, pkt->data, (size_t)pkt->size, pts, PIPELINE_ES_VIDEO);
    }
    if (av_bsf_send_packet(p->annexb, pkt) < 0) return true;
    bool ok = true;
    while (av_bsf_receive_packet(p->annexb, p->filtered) == 0) {
        int64_t pts = packet_pts_ns(p->filtered, p->video);
        if (ok && pts != NO_PTS) {
            if (p->pending_seek_check_ns != NO_PTS) {
                if (pts > p->pending_seek_check_ns + SEEK_LATE_KEYFRAME_NS) {
                    LOGI(TAG, "seek landed late: keyframe at %lld ms", (long long)(pts / 1000000));
                    pthread_mutex_lock(&p->pipeline_lock);
                    pipeline_seek_ms(p->pipeline, pts / 1000000);
                    pthread_mutex_unlock(&p->pipeline_lock);
                    pthread_mutex_lock(&p->lock);
                    if (!p->seek_pending) p->seek_clock_target_ns = pts; /* or no frame would settle the seek */
                    pthread_mutex_unlock(&p->lock);
                }
                p->pending_seek_check_ns = NO_PTS;
            }
            ok = feed(p, p->filtered->data, (size_t)p->filtered->size, pts, PIPELINE_ES_VIDEO);
        }
        av_packet_unref(p->filtered);
    }
    return ok;
}

/* Re-encodes decoded sound to AC3: whole AC3 frames go to the TV, the rest waits in the fifo. */
static bool feed_reencoded_audio(Player *p, const AVFrame *frame, int64_t pts) {
    SoftwareAudio *sa = &p->soft_audio;
    int max_samples = swr_get_out_samples(sa->resampler, frame->nb_samples);
    if (max_samples > sa->planes_capacity) {
        if (sa->planes) av_freep(&sa->planes[0]);
        av_freep(&sa->planes);
        if (av_samples_alloc_array_and_samples(&sa->planes, NULL, 6, max_samples, AV_SAMPLE_FMT_FLTP, 0) < 0) return true;
        sa->planes_capacity = max_samples;
    }
    int samples = swr_convert(sa->resampler, sa->planes, max_samples, (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (samples <= 0) return true;
    if (sa->base_pts_ns != NO_PTS) {
        /* a gap or overlap in the source (a broadcast dropout, a skipped bad frame) restarts the
           timeline here; otherwise everything after it would play early or late */
        int64_t queued = sa->encoded_samples + av_audio_fifo_size(sa->fifo);
        int64_t expected_ns = sa->base_pts_ns + av_rescale(queued, NS_PER_SEC, sa->out_rate);
        if (llabs(pts - expected_ns) > REENCODE_RESYNC_NS) {
            av_audio_fifo_reset(sa->fifo);
            sa->base_pts_ns = NO_PTS;
        }
    }
    if (sa->base_pts_ns == NO_PTS) sa->base_pts_ns = pts, sa->encoded_samples = 0;
    if (av_audio_fifo_write(sa->fifo, (void **)sa->planes, samples) < samples) return true;
    int frame_size = sa->encoder->frame_size;
    bool ok = true;
    while (ok && av_audio_fifo_size(sa->fifo) >= frame_size) {
        av_frame_make_writable(sa->encoder_frame);
        av_audio_fifo_read(sa->fifo, (void **)sa->encoder_frame->data, frame_size);
        sa->encoder_frame->pts = sa->encoded_samples;
        sa->encoded_samples += frame_size;
        if (avcodec_send_frame(sa->encoder, sa->encoder_frame) < 0) continue;
        while (ok && avcodec_receive_packet(sa->encoder, sa->encoded) == 0) {
            /* the encoder's own pts: its first packets start initial_padding samples early, as the
               decoder's priming output does */
            int64_t packet_pts = sa->base_pts_ns + av_rescale(sa->encoded->pts, NS_PER_SEC, sa->out_rate);
            ok = feed(p, sa->encoded->data, (size_t)sa->encoded->size, packet_pts, PIPELINE_ES_AUDIO);
            av_packet_unref(sa->encoded);
        }
    }
    return ok;
}

static bool feed_software_audio(Player *p, AVPacket *pkt) {
    SoftwareAudio *sa = &p->soft_audio;
    if (avcodec_send_packet(sa->decoder, pkt) < 0) return true;
    AVFrame *frame = av_frame_alloc();
    bool ok = true;
    while (ok && avcodec_receive_frame(sa->decoder, frame) == 0) {
        int64_t pts = sound_frame_pts_ns(sa, frame, pkt, p->audio);
        if (pts != NO_PTS && pts >= p->audio_floor_pts_ns && ensure_resampler(sa, frame) && sa->encoder) {
            ok = feed_reencoded_audio(p, frame, pts);
        } else if (pts != NO_PTS && pts >= p->audio_floor_pts_ns && ensure_resampler(sa, frame)) {
            int max_samples = swr_get_out_samples(sa->resampler, frame->nb_samples);
            int needed = max_samples * sa->out_channels * 2;
            if (needed > sa->pcm_capacity) {
                free(sa->pcm);
                sa->pcm = malloc((size_t)needed);
                sa->pcm_capacity = needed;
            }
            uint8_t *out[1] = {sa->pcm};
            int samples = swr_convert(sa->resampler, out, max_samples, (const uint8_t **)frame->extended_data, frame->nb_samples);
            if (samples > 0) ok = feed(p, sa->pcm, (size_t)samples * sa->out_channels * 2, pts, PIPELINE_ES_AUDIO);
        }
        av_frame_unref(frame);
    }
    av_frame_free(&frame);
    return ok;
}

static bool feed_audio_packet(Player *p, AVPacket *pkt) {
    if (p->audio_in_software) return feed_software_audio(p, pkt);
    int64_t pts = packet_pts_ns(pkt, p->audio);
    if (pts == NO_PTS || pts < p->audio_floor_pts_ns) return true;
    return feed(p, pkt->data, (size_t)pkt->size, pts, PIPELINE_ES_AUDIO);
}

/* One decoded subtitle packet as an item, or NULL. default_w/h: the canvas when the decoder gives none. */
static SubtitleItem *subtitle_from_packet(AVCodecContext *decoder, const AVStream *stream, AVPacket *pkt, int default_w,
                                          int default_h) {
    AVSubtitle sub;
    int got = 0;
    int64_t pkt_pts = packet_pts_ns(pkt, stream);
    if (avcodec_decode_subtitle2(decoder, &sub, &got, pkt) < 0 || !got) return NULL;
    if (pkt_pts == NO_PTS) pkt_pts = sub.pts != AV_NOPTS_VALUE ? sub.pts * 1000 : NO_PTS;
    if (pkt_pts == NO_PTS) {
        avsubtitle_free(&sub);
        return NULL;
    }
    SubtitleItem *item = calloc(1, sizeof *item);
    item->start_ns = pkt_pts + (int64_t)sub.start_display_time * 1000000;
    if (pkt->duration > 0) item->end_ns = pkt_pts + to_ns(pkt->duration, stream->time_base);
    else if (sub.end_display_time > 0 && sub.end_display_time != UINT32_MAX)
        item->end_ns = pkt_pts + (int64_t)sub.end_display_time * 1000000;
    else item->end_ns = SUBTITLE_OPEN_END;
    item->canvas_w = decoder->width > 0 ? decoder->width : default_w;
    item->canvas_h = decoder->height > 0 ? decoder->height : default_h;
    Buf text = {0};
    for (unsigned i = 0; i < sub.num_rects; i++) {
        const AVSubtitleRect *rect = sub.rects[i];
        if (rect->type == SUBTITLE_BITMAP && rect->w > 0 && rect->h > 0 && item->image_count < SUBTITLE_MAX_IMAGES) {
            SubtitleImage *image = &item->images[item->image_count++];
            image->x = rect->x, image->y = rect->y, image->w = rect->w, image->h = rect->h;
            image->rgba = malloc((size_t)rect->w * rect->h * 4);
            subtitle_palette_to_rgba(rect->data[0], rect->linesize[0], rect->w, rect->h, (const uint32_t *)rect->data[1],
                                     image->rgba);
        } else if (rect->type == SUBTITLE_ASS && rect->ass) {
            char *plain = subtitle_ass_to_plain(rect->ass);
            if (text.len) buf_puts(&text, "\n");
            buf_puts(&text, plain);
            free(plain);
        } else if (rect->type == SUBTITLE_TEXT && rect->text) {
            if (text.len) buf_puts(&text, "\n");
            buf_puts(&text, rect->text);
        }
    }
    if (text.len) item->text = buf_cstr(&text);
    else buf_free(&text);
    avsubtitle_free(&sub);
    return item;
}

static void decode_subtitle_packet(Player *p, AVPacket *pkt) {
    if (!p->subtitle_decoder) return;
    SubtitleItem *item = subtitle_from_packet(p->subtitle_decoder, p->subtitle, pkt, p->status.video_width, p->status.video_height);
    if (!item) return;
    subtitle_queue_push(&p->subtitles, item);
    notify(p);
}

/* ---- subtitle files next to the video */

static const char *const SIDECAR_EXTENSIONS[] = {".srt", ".ass", ".ssa", ".vtt"};

static const char *two_letter_language(const char *code) {
    static const struct { const char *code, *name; } LANGUAGES[] = {
        {"en", "English"}, {"fr", "French"},  {"de", "German"},  {"es", "Spanish"},   {"it", "Italian"},
        {"nl", "Dutch"},   {"pt", "Portuguese"}, {"sv", "Swedish"}, {"da", "Danish"}, {"fi", "Finnish"},
        {"no", "Norwegian"}, {"nb", "Norwegian"}, {"pl", "Polish"}, {"ru", "Russian"}, {"ja", "Japanese"},
        {"ko", "Korean"},  {"zh", "Chinese"}, {"ar", "Arabic"},  {"hi", "Hindi"},     {"si", "Sinhala"},
        {"ta", "Tamil"},   {"tr", "Turkish"}, {"cs", "Czech"},   {"el", "Greek"},     {"he", "Hebrew"},
        {"hu", "Hungarian"}, {"ro", "Romanian"}, {"uk", "Ukrainian"}, {"id", "Indonesian"}, {"vi", "Vietnamese"}};
    for (size_t i = 0; i < ARRAY_LEN(LANGUAGES); i++)
        if (strcasecmp(code, LANGUAGES[i].code) == 0) return LANGUAGES[i].name;
    return NULL;
}

/* The label for Film.<tags>.srt: tags such as "en", "eng", "English" or "en.forced". */
static void sidecar_label(const char *tags, const char *extension, char *out, size_t size) {
    char language[48] = "", extra[48] = "";
    char copy[96];
    snprintf(copy, sizeof copy, "%s", tags);
    char *rest = NULL;
    for (char *tag = strtok_r(copy, ". _-", &rest); tag; tag = strtok_r(NULL, ". _-", &rest)) {
        char lower[16];
        snprintf(lower, sizeof lower, "%s", tag);
        for (char *c = lower; *c; c++) *c = (char)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
        const char *name = strlen(lower) == 2 ? two_letter_language(lower) : strlen(lower) == 3 ? language_name(lower) : NULL;
        if (name && name != (const char *)lower && strcmp(name, lower) != 0 && !language[0]) snprintf(language, sizeof language, "%s", name);
        else if (!strcmp(lower, "forced") || !strcmp(lower, "sdh") || !strcmp(lower, "cc")) snprintf(extra, sizeof extra, "%s", !strcmp(lower, "forced") ? "forced" : "SDH");
        else if (!language[0] && strlen(tag) > 3) snprintf(language, sizeof language, "%c%s", tag[0] >= 'a' && tag[0] <= 'z' ? tag[0] - 32 : tag[0], tag + 1);
    }
    const char *format = !strcasecmp(extension, ".srt") ? "SRT" : !strcasecmp(extension, ".vtt") ? "WebVTT" : "ASS";
    snprintf(out, size, "%s · %s · file%s%s", language[0] ? language : "Unknown language", format, extra[0] ? " · " : "", extra);
}

static bool valid_utf8(const unsigned char *text, size_t length) {
    for (size_t i = 0; i < length;) {
        int extra = text[i] < 0x80 ? 0 : (text[i] & 0xE0) == 0xC0 ? 1 : (text[i] & 0xF0) == 0xE0 ? 2 : (text[i] & 0xF8) == 0xF0 ? 3 : -1;
        if (extra < 0 || i + (size_t)extra >= length + (extra ? 0 : 1)) return false;
        for (int k = 1; k <= extra; k++)
            if ((text[i + k] & 0xC0) != 0x80) return false;
        i += (size_t)extra + 1;
    }
    return true;
}

/* Windows-1252 to UTF-8: older subtitle files are mostly in it, and FFmpeg drops text that isn't UTF-8. */
static char *cp1252_to_utf8(const unsigned char *text, size_t length, size_t *out_length) {
    static const uint16_t HIGH[32] = {0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                      0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                      0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
    char *out = malloc(length * 3 + 1), *o = out;
    if (!out) return NULL;
    for (size_t i = 0; i < length; i++) {
        unsigned code = text[i] >= 0x80 && text[i] < 0xA0 ? HIGH[text[i] - 0x80] : text[i];
        if (code < 0x80) *o++ = (char)code;
        else if (code < 0x800) *o++ = (char)(0xC0 | code >> 6), *o++ = (char)(0x80 | (code & 0x3F));
        else *o++ = (char)(0xE0 | code >> 12), *o++ = (char)(0x80 | (code >> 6 & 0x3F)), *o++ = (char)(0x80 | (code & 0x3F));
    }
    *o = 0;
    *out_length = (size_t)(o - out);
    return out;
}

typedef struct {
    const uint8_t *data;
    size_t length, position;
} MemoryReader;

static int read_memory(void *opaque, uint8_t *buffer, int size) {
    MemoryReader *reader = opaque;
    size_t left = reader->length - reader->position;
    if (!left) return AVERROR_EOF;
    size_t count = (size_t)size < left ? (size_t)size : left;
    memcpy(buffer, reader->data + reader->position, count);
    reader->position += count;
    return (int)count;
}

/* Decodes a whole subtitle file into items, in content time. */
static SubtitleItem *read_sidecar(const char *location, int canvas_w, int canvas_h) {
    size_t length = 0;
    char *text = any_file_read(location, &length);
    if (!text) return NULL;
    /* UTF-16 files start with a byte order mark; FFmpeg's subtitle readers convert those themselves */
    bool utf16 = length >= 2 && (memcmp(text, "\xFF\xFE", 2) == 0 || memcmp(text, "\xFE\xFF", 2) == 0);
    if (!utf16 && !valid_utf8((const unsigned char *)text, length)) {
        size_t converted_length = 0;
        char *converted = cp1252_to_utf8((const unsigned char *)text, length, &converted_length);
        free(text);
        if (!converted) return NULL;
        text = converted, length = converted_length;
    }
    MemoryReader reader = {(const uint8_t *)text, length, 0};
    unsigned char *io_buffer = av_malloc(4096);
    AVIOContext *io = io_buffer ? avio_alloc_context(io_buffer, 4096, 0, &reader, read_memory, NULL, NULL) : NULL;
    AVFormatContext *format = io ? avformat_alloc_context() : NULL;
    if (format) format->pb = io;
    const char *dot = strrchr(location, '.');
    const AVInputFormat *input = av_find_input_format(dot && !strcasecmp(dot, ".vtt") ? "webvtt" : dot && !strcasecmp(dot, ".srt") ? "srt" : "ass");
    if (!format || avformat_open_input(&format, NULL, input, NULL) < 0) {
        if (io) av_freep(&io->buffer), avio_context_free(&io);
        else av_free(io_buffer);
        free(text);
        return NULL;
    }
    SubtitleItem *head = NULL, **tail = &head;
    int index = av_find_best_stream(format, AVMEDIA_TYPE_SUBTITLE, -1, -1, NULL, 0);
    const AVCodec *codec = index >= 0 ? avcodec_find_decoder(format->streams[index]->codecpar->codec_id) : NULL;
    AVCodecContext *decoder = codec ? avcodec_alloc_context3(codec) : NULL;
    if (decoder) {
        AVStream *stream = format->streams[index];
        avcodec_parameters_to_context(decoder, stream->codecpar);
        decoder->pkt_timebase = stream->time_base;
        if (avcodec_open2(decoder, codec, NULL) == 0) {
            AVPacket *packet = av_packet_alloc();
            while (packet && av_read_frame(format, packet) >= 0) {
                SubtitleItem *item = packet->stream_index == index ? subtitle_from_packet(decoder, stream, packet, canvas_w, canvas_h) : NULL;
                if (item) *tail = item, tail = &item->next;
                av_packet_unref(packet);
            }
            av_packet_free(&packet);
        }
        avcodec_free_context(&decoder);
    }
    avformat_close_input(&format);
    av_freep(&io->buffer);
    avio_context_free(&io);
    free(text);
    return head;
}

static int compare_names(const void *a, const void *b) {
    const char *left = *(const char *const *)a, *right = *(const char *const *)b;
    return !left ? (right ? 1 : 0) : !right ? -1 : strcasecmp(left, right);
}

/* Lists the video's folder for Film.srt, Film.en.srt, ... (not for streams over HTTP). */
static void find_sidecars(Player *p) {
    if (!p->video || (strstr(p->url, "://") && !vfs_is_remote(p->url))) return;
    const char *slash = strrchr(p->url, '/');
    if (!slash) return;
    char *folder = strndup(p->url, (size_t)(slash - p->url));
    const char *name = slash + 1, *dot = strrchr(name, '.');
    size_t base_length = dot ? (size_t)(dot - name) : strlen(name);
    char **names = NULL;
    int name_count = 0;
    if (vfs_is_remote(p->url)) {
        VfsEntry *entries = NULL;
        char error[160];
        if (vfs_list(folder, &entries, &name_count, error, sizeof error)) {
            names = calloc((size_t)name_count + 1, sizeof *names);
            for (int i = 0; i < name_count; i++) names[i] = entries[i].is_folder ? NULL : strdup(entries[i].name);
            vfs_entries_free(entries, name_count);
        } else {
            name_count = 0;
        }
    } else {
        DIR *dir = opendir(folder);
        for (struct dirent *entry; dir && (entry = readdir(dir));) {
            names = realloc(names, sizeof *names * (size_t)(name_count + 1));
            names[name_count++] = strdup(entry->d_name);
        }
        if (dir) closedir(dir);
    }
    /* sorted: the order is the tracks' order, which a saved track choice refers to */
    if (names) qsort(names, (size_t)name_count, sizeof *names, compare_names);
    int64_t start_ns = p->format->start_time != AV_NOPTS_VALUE ? p->format->start_time * 1000 : 0;
    for (int i = 0; i < name_count && p->sidecar_count < PLAYER_MAX_SIDECARS; i++) {
        const char *candidate = names[i];
        if (!candidate || strncmp(candidate, name, base_length) != 0) continue;
        const char *extension = strrchr(candidate, '.');
        bool subtitle_file = false;
        for (size_t e = 0; extension && e < ARRAY_LEN(SIDECAR_EXTENSIONS); e++) subtitle_file |= !strcasecmp(extension, SIDECAR_EXTENSIONS[e]);
        const char *tags = candidate + base_length;
        if (!subtitle_file || (tags != extension && *tags != '.')) continue; /* Film2.srt is not Film's */
        char *location = str_printf("%s/%s", folder, candidate);
        SubtitleItem *items = read_sidecar(location, p->video->codecpar->width, p->video->codecpar->height);
        free(location);
        if (!items) continue;
        for (SubtitleItem *item = items; item; item = item->next) {
            item->start_ns += start_ns;
            if (item->end_ns != SUBTITLE_OPEN_END) item->end_ns += start_ns;
        }
        char tag_text[96];
        snprintf(tag_text, sizeof tag_text, "%.*s", (int)(extension - tags), tags);
        sidecar_label(tag_text, extension, p->sidecars[p->sidecar_count].label, sizeof p->sidecars[0].label);
        p->sidecars[p->sidecar_count++].items = items;
        LOGI(TAG, "subtitle file %s", candidate);
    }
    for (int i = 0; i < name_count; i++) free(names[i]);
    free(names);
    free(folder);
}

static SubtitleItem *copy_subtitle(const SubtitleItem *source) {
    SubtitleItem *copy = malloc(sizeof *copy);
    if (!copy) return NULL;
    *copy = *source;
    copy->next = NULL;
    copy->text = source->text ? strdup(source->text) : NULL;
    for (int i = 0; i < source->image_count; i++) {
        size_t bytes = (size_t)source->images[i].w * source->images[i].h * 4;
        copy->images[i].rgba = malloc(bytes);
        memcpy(copy->images[i].rgba, source->images[i].rgba, bytes);
    }
    return copy;
}

/* The shown file's lines go to the UI again: after choosing it, and after each seek (which drops them). */
static void queue_sidecar(Player *p) {
    if (p->sidecar_current < 0) return;
    for (const SubtitleItem *item = p->sidecars[p->sidecar_current].items; item; item = item->next) {
        SubtitleItem *copy = copy_subtitle(item);
        if (copy) subtitle_queue_push(&p->subtitles, copy);
    }
    notify(p);
}

/* ---- loading the pipeline */

static bool wait_loaded(Player *p) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += LOAD_TIMEOUT_MS / 1000;
    pthread_mutex_lock(&p->lock);
    while (!p->loaded && !p->stop && p->status.state != PLAYER_FAILED &&
           pthread_cond_timedwait(&p->wakeup, &p->lock, &until) == 0) {
    }
    bool loaded = p->loaded;
    pthread_mutex_unlock(&p->lock);
    return loaded;
}

/* False too when the player was closed meanwhile: a read that was stuck may return long after the next
   file has taken the TV's decoder. */
static bool start_pipeline(Player *p, const char *payload) {
    pthread_mutex_lock(&p->pipeline_lock);
    bool ok = !p->stop;
    if (ok) {
        p->pipeline = pipeline_create();
        ok = pipeline_load(p->pipeline, payload, on_pipeline_event, p);
    }
    pthread_mutex_unlock(&p->pipeline_lock);
    return ok && wait_loaded(p);
}

/* The TV's answer comes at startup; a file opened at launch can get here first. */
static bool tv_plays_dolby_vision(const Player *p) {
    for (int waited = 0; capability_dolby_vision() < 0 && !p->stop; waited += 10) {
        if (waited >= 1500) {
            capability_dolby_vision_give_up();
            break;
        }
        sleep_ms(10);
    }
    return capability_dolby_vision() == 1;
}

static int dolby_vision_profile(const Player *p) {
    const AVCodecParameters *v = p->video->codecpar;
    const AVPacketSideData *conf = av_packet_side_data_get(v->coded_side_data, v->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);
    if (!conf || conf->size < sizeof(AVDOVIDecoderConfigurationRecord)) return 0;
    const AVDOVIDecoderConfigurationRecord *dovi = (const AVDOVIDecoderConfigurationRecord *)conf->data;
    int declared = dolby_vision_profile_to_declare(v->codec_id, dovi->dv_profile, dovi->el_present_flag, true);
    if (declared && !tv_plays_dolby_vision(p)) declared = 0;
    const char *how = declared ? "played as Dolby Vision"
                      : dovi->dv_profile == 5 ? "no Dolby Vision here, and profile 5 has no HDR10 picture: colours will be wrong"
                                              : "played as its base layer";
    LOGI(TAG, "Dolby Vision profile %d%s: %s", dovi->dv_profile, dovi->el_present_flag ? " with enhancement layer" : "", how);
    return declared;
}

static bool load_pipeline(Player *p, int64_t first_pts_ns) {
    const AVCodecParameters *v = p->video->codecpar;
    LoadParams params = {
        .app_id = p->app_id,
        .window_id = p->window_id,
        .video_codec = hw_video_codec_name(v->codec_id),
        .width = v->width,
        .height = v->height,
        .fps_num = p->video->avg_frame_rate.num,
        .fps_den = p->video->avg_frame_rate.den,
        .first_pts_ns = first_pts_ns,
        .dolby_vision_profile = dolby_vision_profile(p),
    };
    if (p->audio) {
        const AVCodecParameters *a = p->audio->codecpar;
        params.audio_codec_id = a->codec_id;
        if (p->audio_in_software && p->soft_audio.encoder) {
            params.audio_codec_id = AV_CODEC_ID_AC3;
            params.audio_codec = hw_audio_codec_name(AV_CODEC_ID_AC3);
            params.audio_channels = p->soft_audio.out_channels;
            params.audio_sample_rate = p->soft_audio.out_rate;
        } else if (p->audio_in_software) {
            params.audio_codec = "PCM";
            params.audio_channels = p->soft_audio.out_channels;
            params.audio_sample_rate = p->soft_audio.out_rate;
        } else {
            params.audio_codec = hw_audio_codec_name(a->codec_id);
            params.audio_channels = a->ch_layout.nb_channels;
            params.audio_sample_rate = a->sample_rate;
            params.audio_profile = a->profile;
            params.audio_extradata = a->extradata;
            params.audio_extradata_size = a->extradata_size;
        }
    }
    char *payload = build_load_payload(&params);
    LOGI(TAG, "load: %s", payload);
    bool started = start_pipeline(p, payload);
    free(payload);
    if (!started) {
        if (!p->stop) fail(p, "The TV's decoder didn't start");
        return false;
    }
    pthread_mutex_lock(&p->pipeline_lock);
    if (!p->paused) pipeline_play(p->pipeline);
    pthread_mutex_unlock(&p->pipeline_lock);
    if (p->audio_in_software && !p->soft_audio.encoder) {
        /* The pipeline waits for audio before it starts its clock (ss4s feeds the same silent frame).
           Not when re-encoding: this is PCM, and real AC3 frames follow at once. */
        static const int16_t SILENCE[2] = {0, 0};
        feed(p, SILENCE, sizeof SILENCE, first_pts_ns, PIPELINE_ES_AUDIO);
    }
    LOGI(TAG, "pipeline loaded after %lld ms", (long long)(mono_ms() - p->t0_ms));
    pthread_mutex_lock(&p->lock);
    p->loaded_mono_ms = mono_ms();
    pthread_mutex_unlock(&p->lock);
    return true;
}

/* ---- seeking */

static void seek_software_video(Player *p);

static void do_seek(Player *p) {
    if (p->soft_video.decoder) {
        seek_software_video(p);
        return;
    }
    pthread_mutex_lock(&p->lock);
    int64_t target = p->seek_target_ns;
    p->seek_pending = 0;
    pthread_mutex_unlock(&p->lock);
    int64_t duration = p->status.duration_ns;
    if (duration > 0 && target > duration - NS_PER_SEC) target = duration - NS_PER_SEC;
    if (target < 0) target = 0;
    int64_t target_pts = p->start_pts_ns + target;
    LOGI(TAG, "seek to %lld ms", (long long)(target / 1000000));
    if (p->through_media_server) {
        subtitle_queue_reset(&p->subtitles);
        queue_sidecar(p);
        pthread_mutex_lock(&p->lock);
        int64_t previous_base_ns = p->media_server_report_base_ns;
        p->media_server_report_base_ns = target;
        p->media_server_seek_mono_ms = mono_ms();
        pthread_mutex_unlock(&p->lock);
        pthread_mutex_lock(&p->pipeline_lock);
        bool accepted = pipeline_seek_ms(p->pipeline, target / 1000000);
        pthread_mutex_unlock(&p->pipeline_lock);
        pthread_mutex_lock(&p->lock);
        if (!accepted) {
            LOGI(TAG, "seek refused");
            p->media_server_report_base_ns = previous_base_ns;
            p->status.seeking = false;
        } else if (p->status.state == PLAYER_ENDED) {
            p->status.state = PLAYER_PLAYING;
        }
        pthread_mutex_unlock(&p->lock);
        notify(p);
        return;
    }

    int64_t target_us = av_rescale_q(target_pts, NS_TIME_BASE, AV_TIME_BASE_Q);
    if (av_seek_frame(p->format, -1, target_us, AVSEEK_FLAG_BACKWARD) < 0) LOGI(TAG, "seek failed");
    if (p->format->pb) p->format->pb->error = 0; /* an interrupted read leaves its error behind */
    if (p->annexb) av_bsf_flush(p->annexb);
    flush_software_audio(&p->soft_audio);
    if (p->soft_audio.resampler) swr_init(p->soft_audio.resampler);
    if (p->soft_audio.encoder) restart_ac3_encoder(&p->soft_audio);
    if (p->subtitle_decoder) avcodec_flush_buffers(p->subtitle_decoder);
    subtitle_queue_reset(&p->subtitles);
    queue_sidecar(p);

    pthread_mutex_lock(&p->pipeline_lock);
    if (!pipeline_seek_ms(p->pipeline, target_pts / 1000000)) {
        LOGI(TAG, "pipeline seek refused; flushing and setting the decode time");
        pipeline_flush(p->pipeline);
        pipeline_set_time_to_decode(p->pipeline, target_pts);
    }
    pthread_mutex_unlock(&p->pipeline_lock);
    p->audio_floor_pts_ns = target_pts;
    p->pending_seek_check_ns = target_pts;
    p->eos_pushed = false;
    pthread_mutex_lock(&p->lock);
    if (p->status.state == PLAYER_ENDED) p->status.state = PLAYER_PLAYING;
    pthread_mutex_unlock(&p->lock);
}

static void apply_subtitle_request(Player *p) {
    pthread_mutex_lock(&p->lock);
    int subtitle_request = p->subtitle_request;
    p->subtitle_request = 0;
    pthread_mutex_unlock(&p->lock);
    if (subtitle_request) {
        int track = subtitle_request > 0 ? subtitle_request - 1 : -1;
        if (track >= p->status.subtitle_track_count) track = -1; /* the list shrank (media server route) */
        select_subtitle(p, track);
        /* Already-demuxed packets of the new track are behind us: a seek to the current position
           brings its current subtitle back. A subtitle file is queued whole, so it needs none. */
        if (track >= 0 && p->sidecar_current < 0 && !p->soft_video.decoder) {
            int64_t position = player_position_pts_ns(p);
            pthread_mutex_lock(&p->lock);
            if (!p->seek_pending && position >= 0) {
                p->seek_target_ns = position - p->start_pts_ns;
                p->seek_pending = 1;
                p->status.seeking = true;
                p->seek_clock_target_ns = position;
            }
            pthread_mutex_unlock(&p->lock);
        }
    }
}

static void handle_requests(Player *p) {
    apply_subtitle_request(p);
    if (p->seek_pending) do_seek(p);
}

/* ---- the player thread */

#define READ_RETRIES 20 /* about 20 s of failed reads before giving up */
#define READ_RETRY_MS 1000
#define DAMAGE_RETRY_MS 20 /* damaged data doesn't get better by waiting, but the next read can be past it */

/* Whether a failed read is the end of the file. avio reports a failed read of the underlying file
   (EIO from a share that went away) as end of file too, with the error kept in pb->error; and an
   end far before the known duration is treated as a failed read. */
static bool really_ended(const Player *p, int err) {
    if (err != AVERROR_EOF) return false;
    const AVIOContext *pb = p->format->pb;
    if (pb && pb->error < 0 && pb->error != AVERROR_EOF) return false;
    int64_t duration = p->status.duration_ns;
    if (duration > 0 && p->last_read_pts_ns != NO_PTS && p->last_read_pts_ns - p->start_pts_ns < duration - 90 * NS_PER_SEC)
        return false;
    return true;
}

/* Waits before a failed read is tried again: a dropped connection or a share that went away is not the
   end of the file, which would clear its resume point and start Up Next. */
static void wait_to_retry_read(Player *p, int err, int attempt) {
    char reason[128];
    av_strerror(err, reason, sizeof reason);
    LOGI(TAG, "read failed (%s), retry %d", reason, attempt);
    if (p->format->pb) p->format->pb->error = 0, p->format->pb->eof_reached = 0;
    wait_for_request(p, err == AVERROR_INVALIDDATA ? DAMAGE_RETRY_MS : READ_RETRY_MS);
}

static void fail_read(Player *p, int err) {
    fail(p, err == AVERROR_INVALIDDATA ? "The file is damaged from here on" : "Lost the connection to the file");
}

/* Reads up to the first video packet; earlier audio/subtitle packets are kept to be fed after the
   pipeline is loaded (it needs the first video timestamp). */
static bool read_until_first_video(Player *p, AVPacket **held, int *held_count, int held_max) {
    while (!p->stop) {
        if (av_read_frame(p->format, p->packet) < 0) return false;
        if (p->packet->stream_index == p->video->index) return !p->stop;
        if (*held_count < held_max) {
            held[*held_count] = av_packet_clone(p->packet);
            (*held_count)++;
        }
        av_packet_unref(p->packet);
    }
    return false;
}

static bool route_packet(Player *p, AVPacket *pkt) {
    int index = pkt->stream_index;
    bool ok = true;
    if (index == p->video->index) ok = feed_video_packet(p, pkt);
    else if (p->audio && index == p->audio->index) ok = feed_audio_packet(p, pkt);
    else if (p->subtitle && index == p->subtitle->index) decode_subtitle_packet(p, pkt);
    av_packet_unref(pkt);
    return ok;
}

/* ---- music: audio-only files, decoded here and played through SDL audio (the TV's pipeline is set
   up for video) */

/* Sound queued this far ahead; more only adds latency to pause and seek. */
#define MUSIC_AHEAD_MS 700
/* The clock is corrected when it is this far from the sound (a few device chunks). */
#define MUSIC_DRIFT_NS (150 * 1000000LL)

static void music_set_clock(Player *p, int64_t pts_ns) {
    pthread_mutex_lock(&p->lock);
    p->clock_frame_pts_ns = pts_ns;
    p->clock_frame_mono_ms = mono_ms();
    pthread_mutex_unlock(&p->lock);
}

static void music_seek(Player *p, SDL_AudioDeviceID device, int64_t *queued_end_ns) {
    pthread_mutex_lock(&p->lock);
    int64_t target = p->seek_target_ns;
    p->seek_pending = 0;
    pthread_mutex_unlock(&p->lock);
    int64_t duration = p->status.duration_ns;
    if (duration > 0 && target > duration - NS_PER_SEC) target = duration - NS_PER_SEC;
    if (target < 0) target = 0;
    int64_t target_pts = p->start_pts_ns + target;
    if (av_seek_frame(p->format, -1, av_rescale_q(target_pts, NS_TIME_BASE, AV_TIME_BASE_Q), AVSEEK_FLAG_BACKWARD) < 0)
        LOGI(TAG, "seek failed");
    if (p->format->pb) p->format->pb->error = 0;
    flush_software_audio(&p->soft_audio);
    if (p->soft_audio.resampler) swr_init(p->soft_audio.resampler);
    SDL_ClearQueuedAudio(device);
    pthread_mutex_lock(&p->lock);
    p->spectrum_count = 0; /* levels of sound that won't be heard now */
    pthread_mutex_unlock(&p->lock);
    p->spectrum_fill = 0;
    p->audio_floor_pts_ns = target_pts; /* the decoded sound before the target is skipped */
    *queued_end_ns = target_pts;
    music_set_clock(p, target_pts);
    pthread_mutex_lock(&p->lock);
    p->status.seeking = false;
    if (p->status.state == PLAYER_ENDED) p->status.state = PLAYER_PLAYING;
    pthread_mutex_unlock(&p->lock);
    notify(p);
}

/* Feeds the visualizer: every SPECTRUM_SAMPLES samples become one set of band levels, kept with the
   time they will be heard at (the sound is queued ahead of it). */
static void music_analyse(Player *p, const int16_t *stereo, int samples, int64_t start_ns) {
    int rate = p->soft_audio.out_rate;
    for (int i = 0; i < samples; i++) {
        if (p->spectrum_fill == 0) p->spectrum_start_ns = start_ns + (int64_t)i * NS_PER_SEC / rate;
        p->spectrum_samples[p->spectrum_fill++] = (stereo[i * 2] + stereo[i * 2 + 1]) / 65536.0f;
        if (p->spectrum_fill < SPECTRUM_SAMPLES) continue;
        uint8_t bands[SPECTRUM_BANDS];
        spectrum_bands(p->spectrum_samples, rate, bands);
        pthread_mutex_lock(&p->lock);
        int slot = p->spectrum_head;
        p->spectrum[slot].pts_ns = p->spectrum_start_ns + (int64_t)SPECTRUM_SAMPLES / 2 * NS_PER_SEC / rate;
        memcpy(p->spectrum[slot].bands, bands, sizeof bands);
        p->spectrum_head = (slot + 1) % (int)ARRAY_LEN(p->spectrum);
        if (p->spectrum_count < (int)ARRAY_LEN(p->spectrum)) p->spectrum_count++;
        pthread_mutex_unlock(&p->lock);
        p->spectrum_fill = 0;
    }
}

/* Decodes a packet and queues its sound; *queued_end_ns: where the queued sound ends. */
static void music_queue_packet(Player *p, SDL_AudioDeviceID device, AVPacket *pkt, int64_t *queued_end_ns) {
    SoftwareAudio *sa = &p->soft_audio;
    if (avcodec_send_packet(sa->decoder, pkt) < 0) return;
    AVFrame *frame = av_frame_alloc();
    while (avcodec_receive_frame(sa->decoder, frame) == 0) {
        int64_t pts = sound_frame_pts_ns(sa, frame, pkt, p->audio);
        if ((pts == NO_PTS || pts >= p->audio_floor_pts_ns) && ensure_resampler(sa, frame)) {
            int max_samples = swr_get_out_samples(sa->resampler, frame->nb_samples);
            int needed = max_samples * sa->out_channels * 2;
            if (needed > sa->pcm_capacity) {
                free(sa->pcm);
                sa->pcm = malloc((size_t)needed);
                sa->pcm_capacity = needed;
            }
            uint8_t *out[1] = {sa->pcm};
            int samples = swr_convert(sa->resampler, out, max_samples, (const uint8_t **)frame->extended_data, frame->nb_samples);
            if (samples > 0) {
                SDL_QueueAudio(device, sa->pcm, (Uint32)(samples * sa->out_channels * 2));
                int64_t start = pts != NO_PTS ? pts : *queued_end_ns;
                if (!p->soft_video.decoder) music_analyse(p, (const int16_t *)sa->pcm, samples, start);
                *queued_end_ns = start + (int64_t)samples * NS_PER_SEC / sa->out_rate;
            }
        }
        av_frame_unref(frame);
    }
    av_frame_free(&frame);
}

typedef struct {
    SDL_AudioSpec want, have;
    SDL_AudioDeviceID device; /* 0: failed */
    char error[128];
} SoundDeviceOpening;

static int open_sound_device_thread(void *arg) {
    SoundDeviceOpening *opening = arg;
    if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO) == 0)
        opening->device = SDL_OpenAudioDevice(NULL, 0, &opening->want, &opening->have, 0);
    if (!opening->device) snprintf(opening->error, sizeof opening->error, "%s", SDL_GetError());
    return 0;
}

/* In a thread of SDL's: opening makes SDL allocate per-thread memory, which it only frees in threads it
   started (SDL_TLSCleanup, for others, is missing from the TV's SDL 2.0.14). */
static SoundDeviceOpening open_sound_device(Player *p) {
    SoundDeviceOpening opening = {.want = {.freq = p->soft_audio.out_rate, .format = AUDIO_S16SYS, .channels = 2, .samples = 2048}};
    SDL_Thread *thread = SDL_CreateThread(open_sound_device_thread, "sound device", &opening);
    if (thread) SDL_WaitThread(thread, NULL);
    else snprintf(opening.error, sizeof opening.error, "no thread for it");
    if (opening.device) p->soft_audio.out_rate = opening.have.freq;
    return opening;
}

static void *play_music(Player *p) {
    p->audio_in_software = true;
    if (!open_software_audio(p, false)) return fail(p, "%s audio can't be decoded", avcodec_get_name(p->audio->codecpar->codec_id)), NULL;
    SoundDeviceOpening opening = open_sound_device(p);
    if (!opening.device) return fail(p, "No sound output (%s)", opening.error), NULL;
    SDL_AudioDeviceID device = opening.device;
    SDL_PauseAudioDevice(device, 0); /* SDL opens it paused */
    p->start_pts_ns = p->format->start_time != AV_NOPTS_VALUE ? p->format->start_time * 1000 : 0;
    describe_streams(p);
    int64_t queued_end_ns = p->start_pts_ns;
    p->audio_floor_pts_ns = p->start_pts_ns;
    if (p->options.start_ms > 0) { /* resuming */
        p->seek_target_ns = p->options.start_ms * 1000000;
        p->seek_pending = 1;
    }
    music_set_clock(p, p->start_pts_ns);
    pthread_mutex_lock(&p->lock);
    p->status.state = PLAYER_PLAYING;
    p->status.opened_ms = mono_ms() - p->t0_ms;
    pthread_mutex_unlock(&p->lock);
    p->seeks_allowed = 1;
    p->loaded = true;
    notify(p);
    LOGI(TAG, "playing music: %s at %d Hz", p->status.audio_desc, opening.have.freq);
    const int64_t bytes_per_second = (int64_t)opening.have.freq * 4;
    bool ended = false, paused_now = false;
    int read_errors = 0;
    while (!p->stop) {
        if (p->seek_pending) music_seek(p, device, &queued_end_ns), ended = false;
        if (p->paused != paused_now) paused_now = p->paused, SDL_PauseAudioDevice(device, paused_now);
        int64_t queued_ns = (int64_t)SDL_GetQueuedAudioSize(device) * NS_PER_SEC / bytes_per_second;
        if (!paused_now) {
            /* What is heard: the queue drains in device-sized chunks (~46 ms), so it steps. The clock runs
               on from its last setting and is only pulled in when it drifts, or the time would jitter. */
            int64_t heard = queued_end_ns - queued_ns, running = player_position_pts_ns(p);
            if (running < 0 || llabs(running - heard) > MUSIC_DRIFT_NS) music_set_clock(p, heard);
            else music_set_clock(p, running);
        }
        log_stats(p);
        if (ended) {
            if (queued_ns == 0 && p->status.state != PLAYER_ENDED) {
                pthread_mutex_lock(&p->lock);
                p->status.state = PLAYER_ENDED;
                pthread_mutex_unlock(&p->lock);
                LOGI(TAG, "end of music");
                notify(p);
            }
            wait_for_request(p, 100);
            continue;
        }
        if (paused_now || queued_ns > MUSIC_AHEAD_MS * 1000000LL) {
            wait_for_request(p, 40);
            continue;
        }
        int err = av_read_frame(p->format, p->packet);
        if (err < 0) {
            if (p->stop || p->seek_pending) continue;
            if (!really_ended(p, err) && ++read_errors <= READ_RETRIES) {
                wait_to_retry_read(p, err, read_errors);
                continue;
            }
            if (!really_ended(p, err) && err != AVERROR_EOF) {
                fail_read(p, err);
                break;
            }
            music_queue_packet(p, device, NULL, &queued_end_ns); /* the decoder's last frames */
            ended = true;
            continue;
        }
        read_errors = 0;
        if (p->packet->stream_index == p->audio->index) {
            p->last_read_pts_ns = packet_pts_ns(p->packet, p->audio);
            music_queue_packet(p, device, p->packet, &queued_end_ns);
        }
        av_packet_unref(p->packet);
    }
    SDL_CloseAudioDevice(device);
    return NULL;
}

/* ---- video decoded here: 10-bit H.264, which LG's video decoders can't play, MPEG-4 (DivX, XviD) that
   isn't a local file (media_server_plays), and WMV, VC-1 and H.263 */

/* Up to 1080p: with three threads, a 43UR7550 decodes 1080p High 10 at 6-9 Mbit/s at about 1.9x real
   time in the 64-bit helper, 1.3x in this process. */
#define SOFTWARE_VIDEO_MAX_PIXELS (1920 * 1088)
#define SOFTWARE_VIDEO_THREADS 3
/* Packets read ahead for the decoder (about four seconds at 24 fps). */
#define VIDEO_PACKETS_AHEAD 96
/* This far behind the clock the decoder is falling behind, not just a moment late (the UI already
   skips a picture once a newer one is due): pictures are skipped so it catches up, though one is still
   shown this often (a scene too busy to decode in time moves slowly rather than freezing), and
   pictures nothing refers to aren't decoded until it is back on time. */
#define LATE_PICTURE_NS (200 * 1000000LL)
#define LATE_PICTURE_INTERVAL_MS 250
/* The sound waits this long at most for the first pictures after a seek; longer when they are decoded
   from a keyframe well before the target. */
#define SOUND_HOLD_MAX_MS 5000
#define SOUND_HOLD_TO_TARGET_MAX_MS 20000

static bool convertible_format(int format) {
    return format == AV_PIX_FMT_YUV420P10LE || format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P;
}

/* 4:2:0 only (the NV12 conversion); a header-only open may not know the pixel format yet. */
static bool plays_in_software(const AVStream *video) {
    const AVCodecParameters *par = video->codecpar;
    if (par->format != AV_PIX_FMT_NONE && !convertible_format(par->format)) return false;
    switch (par->codec_id) {
    case AV_CODEC_ID_H264: return video_bit_depth(par) >= 10;
    case AV_CODEC_ID_MPEG4:
    case AV_CODEC_ID_MSMPEG4V1:
    case AV_CODEC_ID_MSMPEG4V2:
    case AV_CODEC_ID_MSMPEG4V3:
    case AV_CODEC_ID_WMV1:
    case AV_CODEC_ID_WMV2:
    case AV_CODEC_ID_WMV3:
    case AV_CODEC_ID_VC1:
    case AV_CODEC_ID_FLV1:
    case AV_CODEC_ID_H263: return true;
    default: return false;
    }
}

/* Untagged video is taken to be in the colours of its size: BT.601 for SD, BT.709 above. */
static bool has_sd_colours(const AVCodecParameters *par) {
    switch (par->color_space) {
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M: return true;
    case AVCOL_SPC_UNSPECIFIED: return par->width <= 1024 && par->height <= 576;
    default: return false;
    }
}

static void video_packets_clear(Player *p) {
    SoftwareVideo *sv = &p->soft_video;
    for (int i = 0; i < sv->packet_count; i++) av_packet_free(&sv->packets[(sv->packet_head + i) % VIDEO_PACKET_CAPACITY]);
    sv->packet_head = sv->packet_count = 0;
}

/* Called with the player lock held. */
static bool video_packets_push(Player *p, AVPacket *pkt) {
    SoftwareVideo *sv = &p->soft_video;
    if (sv->packet_count == VIDEO_PACKET_CAPACITY) return false;
    sv->packets[(sv->packet_head + sv->packet_count++) % VIDEO_PACKET_CAPACITY] = pkt;
    pthread_cond_signal(&sv->packets_changed);
    return true;
}

static void *decode_video(void *arg) {
    Player *p = arg;
    SoftwareVideo *sv = &p->soft_video;
    int generation = 0;
    /* decoding moved here mid-stream: packets are dropped until the seek it asked for lands */
    bool awaiting_keyframe_seek = false;
    int64_t last_published_ms = 0, last_pts_ns = NO_PTS;
    bool reported_bad_frame = false, was_far_from_target = false;
    AVRational frame_rate = p->video->avg_frame_rate;
    int64_t frame_duration_ns = frame_rate.num > 0 && frame_rate.den > 0 ? (int64_t)frame_rate.den * NS_PER_SEC / frame_rate.num : 41708333;
    while (!p->stop) {
        pthread_mutex_lock(&p->lock);
        while (!p->stop && sv->packet_count == 0) pthread_cond_wait(&sv->packets_changed, &p->lock);
        if (p->stop) {
            pthread_mutex_unlock(&p->lock);
            break;
        }
        AVPacket *pkt = sv->packets[sv->packet_head];
        sv->packet_head = (sv->packet_head + 1) % VIDEO_PACKET_CAPACITY;
        sv->packet_count--;
        bool flush = sv->generation != generation;
        generation = sv->generation;
        int64_t show_from_pts_ns = sv->show_from_pts_ns;
        pthread_mutex_unlock(&p->lock);
        if (awaiting_keyframe_seek && !flush) {
            av_packet_free(&pkt); /* from the middle of a GOP: the new decoder can't use it */
            continue;
        }
        awaiting_keyframe_seek = false;
        if (flush) video_decoder_flush(sv->decoder);
        /* well before the target, only the pictures others are built from are needed */
        int64_t packet_ns = pkt ? packet_pts_ns(pkt, p->video) : NO_PTS;
        bool far_from_target = show_from_pts_ns != INT64_MIN && packet_ns != NO_PTS && packet_ns < show_from_pts_ns - NS_PER_SEC;
        if (far_from_target || was_far_from_target)
            video_decoder_discard(sv->decoder, video_decoder_skips_loop_filter(sv->decoder), far_from_target);
        was_far_from_target = far_from_target;
        video_decoder_send(sv->decoder, pkt); /* NULL: the end, the decoder gives up its last pictures */
        bool end_of_file = !pkt;
        av_packet_free(&pkt);
        VideoPicture picture;
        while (video_decoder_next(sv->decoder, &picture)) {
            int64_t pts_ns = to_ns(picture.timestamp, p->video->time_base);
            if (pts_ns == NO_PTS && last_pts_ns != NO_PTS) pts_ns = last_pts_ns + frame_duration_ns;
            if (pts_ns != NO_PTS) last_pts_ns = pts_ns;
            if (pts_ns != NO_PTS && pts_ns + frame_duration_ns / 2 < show_from_pts_ns) {
                video_decoder_skip(sv->decoder);
                continue;
            }
            /* a stream can change size or format part-way: only what fits the frames is converted */
            if (picture.format == VIDEO_PICTURE_OTHER || picture.width < sv->frames.width || picture.height < sv->frames.height) {
                if (!reported_bad_frame) {
                    LOGI(TAG, "skipping %dx%d pictures not in 4:2:0 or smaller (playing %dx%d)", picture.width,
                         picture.height, sv->frames.width, sv->frames.height);
                    reported_bad_frame = true;
                }
                video_frames_count_dropped(&sv->frames);
                video_decoder_skip(sv->decoder);
                continue;
            }
            /* Falling behind (a scene too busy to decode in time): see LATE_PICTURE_NS. From the first
               time on, pictures nothing refers to aren't deblocked (about 9% faster; errors can't spread
               from them). */
            int64_t clock_ns = player_position_pts_ns(p);
            pthread_mutex_lock(&p->lock);
            bool seeking = p->status.seeking;
            pthread_mutex_unlock(&p->lock);
            bool late = pts_ns != NO_PTS && clock_ns >= 0 && !seeking && pts_ns < clock_ns - LATE_PICTURE_NS;
            bool skip_loop_filter = video_decoder_skips_loop_filter(sv->decoder) || late;
            if (late && !video_decoder_skips_loop_filter(sv->decoder))
                LOGI(TAG, "decoding falls behind: deblocking only pictures others refer to");
            int64_t behind_ns = pts_ns != NO_PTS && clock_ns >= 0 && !seeking ? clock_ns - pts_ns : 0;
            bool skip_frames = late || (video_decoder_skips_frames(sv->decoder) && behind_ns > 0);
            video_decoder_discard(sv->decoder, skip_loop_filter, skip_frames);
            if (late && mono_ms() - last_published_ms < LATE_PICTURE_INTERVAL_MS) {
                video_frames_count_dropped(&sv->frames);
                video_decoder_skip(sv->decoder);
                continue;
            }
            VideoFrame *slot = video_frames_acquire(&sv->frames, &p->stop);
            if (!slot) {
                video_decoder_skip(sv->decoder);
                continue;
            }
            if (!video_decoder_take(sv->decoder, slot)) {
                video_frames_release(&sv->frames, slot);
                continue;
            }
            {
                pthread_mutex_lock(&p->lock);
                if (sv->generation == generation) {
                    /* a seek after this was decoded makes it stale */
                    if (pts_ns == NO_PTS) pts_ns = p->start_pts_ns; /* none yet: the first picture of the file */
                    if (sv->landed_pts_ns == NO_PTS) sv->landed_pts_ns = pts_ns, sv->landed_ms = mono_ms();
                    video_frames_publish(&sv->frames, slot, pts_ns);
                    last_published_ms = mono_ms();
                    p->status.buffered_pts_ns = pts_ns;
                    if (!p->first_frame_seen) {
                        p->first_frame_seen = true;
                        p->status.first_frame_ms = mono_ms() - p->t0_ms;
                        LOGI(TAG, "first picture after %lld ms", (long long)p->status.first_frame_ms);
                    }
                    slot = NULL;
                }
                pthread_mutex_unlock(&p->lock);
                if (slot) video_frames_release(&sv->frames, slot);
                notify(p);
            }
        }
        if (video_decoder_take_lost(sv->decoder)) {
            if (video_decoder_broken(sv->decoder)) {
                fail(p, "The video decoder stopped, and couldn't be restarted");
                break;
            }
            /* decoding moved into this process mid-stream: it needs a keyframe, so playback seeks to
               where it is (the main loop carries it out) */
            awaiting_keyframe_seek = true;
            int64_t position = player_position_pts_ns(p);
            pthread_mutex_lock(&p->lock);
            if (!p->seek_pending) {
                p->seek_target_ns = position >= 0 ? position - p->start_pts_ns : 0;
                p->seek_pending = 1;
            }
            pthread_mutex_unlock(&p->lock);
            notify(p);
        }
        if (end_of_file) {
            pthread_mutex_lock(&p->lock);
            if (sv->generation == generation) sv->decoder_done = true;
            pthread_mutex_unlock(&p->lock);
        }
    }
    return NULL;
}

/* The sound waits for the first pictures, so the two start together. */
static void hold_sound(Player *p) {
    SoftwareVideo *sv = &p->soft_video;
    sv->sound_held = true;
    sv->held_since_ms = mono_ms();
    if (sv->device) SDL_PauseAudioDevice(sv->device, 1);
}

static void seek_software_video(Player *p) {
    SoftwareVideo *sv = &p->soft_video;
    pthread_mutex_lock(&p->lock);
    int64_t target = p->seek_target_ns;
    p->seek_pending = 0;
    pthread_mutex_unlock(&p->lock);
    int64_t duration = p->status.duration_ns;
    if (duration > 0 && target > duration - NS_PER_SEC) target = duration - NS_PER_SEC;
    if (target < 0) target = 0;
    int64_t target_pts = p->start_pts_ns + target;
    LOGI(TAG, "seek to %lld ms", (long long)(target / 1000000));
    if (av_seek_frame(p->format, -1, av_rescale_q(target_pts, NS_TIME_BASE, AV_TIME_BASE_Q), AVSEEK_FLAG_BACKWARD) < 0)
        LOGI(TAG, "seek failed");
    if (p->format->pb) p->format->pb->error = 0;
    flush_software_audio(&p->soft_audio);
    if (p->soft_audio.resampler) swr_init(p->soft_audio.resampler);
    if (sv->device) SDL_ClearQueuedAudio(sv->device);
    if (p->subtitle_decoder) avcodec_flush_buffers(p->subtitle_decoder);
    subtitle_queue_reset(&p->subtitles);
    queue_sidecar(p);
    /* 10-bit H.264 plays from the keyframe at or before the target: decoding up to the target from there
       would take seconds. MPEG-4 decodes many times faster, and its keyframes are often further apart
       than one skip forward, which would then land behind where it started. */
    bool decode_to_target = target > 0 && p->video->codecpar->codec_id != AV_CODEC_ID_H264;
    int64_t show_from_pts_ns = decode_to_target ? target_pts : INT64_MIN;
    pthread_mutex_lock(&p->lock);
    video_packets_clear(p);
    sv->generation++;
    sv->show_from_pts_ns = show_from_pts_ns;
    sv->landed_pts_ns = NO_PTS;
    sv->decoder_done = false;
    video_frames_drop_waiting(&sv->frames);
    p->status.seeking = true;
    if (p->status.state == PLAYER_ENDED) p->status.state = PLAYER_PLAYING;
    pthread_mutex_unlock(&p->lock);
    p->eos_pushed = false;
    p->audio_floor_pts_ns = show_from_pts_ns; /* the sound from the first picture on: the clock follows it */
    sv->queued_end_ns = target_pts;
    sv->wall_base_pts_ns = target_pts, sv->wall_base_ms = mono_ms();
    music_set_clock(p, target_pts);
    hold_sound(p);
    notify(p);
}

/* The clock pictures are shown by: the sound being heard, or the wall clock without sound (and once
   the sound has run out before the pictures). */
static void advance_software_clock(Player *p, bool paused, int64_t queued_ns) {
    SoftwareVideo *sv = &p->soft_video;
    if (paused || sv->sound_held) {
        if (sv->sound_held) {
            pthread_mutex_lock(&p->lock);
            int64_t landed = sv->landed_pts_ns;
            pthread_mutex_unlock(&p->lock);
            if (landed != NO_PTS) music_set_clock(p, landed);
        }
        sv->wall_base_pts_ns = player_position_pts_ns(p), sv->wall_base_ms = mono_ms();
        return;
    }
    if (sv->device && queued_ns > 0) {
        int64_t heard = sv->queued_end_ns - queued_ns, running = player_position_pts_ns(p);
        if (running < 0 || llabs(running - heard) > MUSIC_DRIFT_NS) music_set_clock(p, heard);
        else music_set_clock(p, running);
        sv->wall_base_pts_ns = player_position_pts_ns(p), sv->wall_base_ms = mono_ms();
    } else {
        music_set_clock(p, sv->wall_base_pts_ns + (mono_ms() - sv->wall_base_ms) * 1000000);
    }
}

/* outplay-vdec next to the executable, unless OUTPLAY_VIDEO_HELPER names another ("none": decode in
   this process). NULL when there is none. */
static char *video_helper_path(void) {
    const char *chosen = getenv("OUTPLAY_VIDEO_HELPER");
    if (chosen) return strcmp(chosen, "none") == 0 ? NULL : strdup(chosen);
    char executable[1024];
    ssize_t length = readlink("/proc/self/exe", executable, sizeof executable - 1);
    if (length <= 0) return NULL;
    executable[length] = '\0';
    char *slash = strrchr(executable, '/');
    if (!slash) return NULL;
    *slash = '\0';
    char *path = str_printf("%s/outplay-vdec", executable);
    if (access(path, X_OK) != 0) {
        free(path);
        return NULL;
    }
    return path;
}

static bool open_software_video(Player *p) {
    SoftwareVideo *sv = &p->soft_video;
    /* the helper only has the H.264 decoder; MPEG-4 is light enough for this process */
    char *helper = p->video->codecpar->codec_id == AV_CODEC_ID_H264 ? video_helper_path() : NULL;
    sv->decoder = video_decoder_open(p->video->codecpar, p->video->time_base, SOFTWARE_VIDEO_THREADS, helper,
                                     p->options.frames_in_gpu_memory, &sv->frames, &p->stop);
    free(helper);
    if (!sv->decoder) return false;
    pthread_cond_init(&sv->packets_changed, NULL);
    sv->thread_started = pthread_create(&sv->thread, NULL, decode_video, p) == 0;
    if (!sv->thread_started) pthread_cond_destroy(&sv->packets_changed);
    return sv->thread_started;
}

static void close_software_video(Player *p) {
    SoftwareVideo *sv = &p->soft_video;
    if (sv->thread_started) {
        pthread_mutex_lock(&p->lock);
        p->stop = 1;
        pthread_cond_broadcast(&sv->packets_changed);
        pthread_mutex_unlock(&p->lock);
        pthread_join(sv->thread, NULL);
        pthread_mutex_lock(&p->lock); /* player_close may be signalling it */
        sv->thread_started = false;
        pthread_mutex_unlock(&p->lock);
        pthread_cond_destroy(&sv->packets_changed);
    }
    pthread_mutex_lock(&p->lock);
    video_packets_clear(p);
    pthread_mutex_unlock(&p->lock);
    if (sv->device) SDL_CloseAudioDevice(sv->device), sv->device = 0;
    /* the frames stay until player_close: the UI may still be drawing one */
    video_decoder_stop(sv->decoder);
}

static void *play_software_video(Player *p) {
    SoftwareVideo *sv = &p->soft_video;
    const AVCodecParameters *par = p->video->codecpar;
    if ((int64_t)par->width * par->height > SOFTWARE_VIDEO_MAX_PIXELS)
        return fail(p, "This is %s at %dx%d: LG TVs' video decoders can't play it, and it is too large to decode here",
                    par->codec_id == AV_CODEC_ID_H264 ? "10-bit H.264" : format_name(par->codec_id), par->width, par->height), NULL;
    if (!open_software_video(p)) {
        close_software_video(p);
        return fail(p, "Couldn't start decoding this video"), NULL;
    }
    if (p->audio) {
        p->audio_in_software = true;
        if (open_software_audio(p, false)) sv->device = open_sound_device(p).device;
        if (!sv->device) {
            LOGI(TAG, "no sound for %s audio: playing without it", avcodec_get_name(p->audio->codecpar->codec_id));
            p->audio->discard = AVDISCARD_ALL;
            p->audio = NULL;
            p->audio_in_software = false;
        }
    }
    p->start_pts_ns = p->format->start_time != AV_NOPTS_VALUE ? p->format->start_time * 1000 : 0;
    describe_streams(p);
    pthread_mutex_lock(&p->lock);
    p->status.software_video = true;
    p->status.sd_colours = has_sd_colours(par);
    p->status.interlaced = p->interlaced;
    size_t used = strlen(p->status.video_desc);
    snprintf(p->status.video_desc + used, sizeof p->status.video_desc - used, " · decoded by Outplay");
    p->status.state = PLAYER_PLAYING;
    p->status.opened_ms = mono_ms() - p->t0_ms;
    p->seek_target_ns = p->options.start_ms > 0 ? p->options.start_ms * 1000000 : 0;
    pthread_mutex_unlock(&p->lock);
    LOGI(TAG, "playing %s; sound: %s", p->status.video_desc, p->status.audio_desc);
    p->loaded = true;
    seek_software_video(p); /* to the start, or the resume point: the sound waits for the first picture */
    p->seeks_allowed = 1;
    bool paused_now = false, ended = false;
    int read_errors = 0;
    int64_t stats_ms = mono_ms();
    long shown_at_stats = 0, dropped_at_stats = 0;
    while (!p->stop && p->status.state != PLAYER_FAILED) {
        handle_requests(p);
        ended = p->eos_pushed; /* a seek starts reading again */
        bool paused = p->paused;
        if (sv->sound_held) {
            /* the first picture is on screen and the other frames are filled: a head start */
            pthread_mutex_lock(&p->lock);
            bool landed = sv->landed_pts_ns != NO_PTS, decoder_done = sv->decoder_done;
            pthread_mutex_unlock(&p->lock);
            bool reached = landed && video_frames_full(&sv->frames);
            int hold_max_ms = !landed && sv->show_from_pts_ns != INT64_MIN ? SOUND_HOLD_TO_TARGET_MAX_MS : SOUND_HOLD_MAX_MS;
            if (reached || decoder_done || mono_ms() - sv->held_since_ms > hold_max_ms) {
                sv->sound_held = false;
                pthread_mutex_lock(&p->lock);
                int64_t landed_ms = sv->landed_pts_ns != NO_PTS ? sv->landed_ms - sv->held_since_ms : -1;
                pthread_mutex_unlock(&p->lock);
                LOGI(TAG, "seek done: first picture after %lld ms, playing after %lld ms", (long long)landed_ms,
                     (long long)(mono_ms() - sv->held_since_ms));
                if (sv->device && !paused) SDL_PauseAudioDevice(sv->device, 0);
                pthread_mutex_lock(&p->lock);
                p->status.seeking = false;
                pthread_mutex_unlock(&p->lock);
                notify(p);
            }
        }
        if (paused != paused_now && !sv->sound_held) {
            paused_now = paused;
            if (sv->device) SDL_PauseAudioDevice(sv->device, paused_now);
        }
        int64_t queued_ns = sv->device ? (int64_t)SDL_GetQueuedAudioSize(sv->device) * NS_PER_SEC / ((int64_t)p->soft_audio.out_rate * 4) : 0;
        advance_software_clock(p, paused, queued_ns);
        if (mono_ms() - stats_ms >= 10000) {
            pthread_mutex_lock(&sv->frames.lock);
            long shown = sv->frames.shown, dropped = sv->frames.dropped;
            pthread_mutex_unlock(&sv->frames.lock);
            LOGI(TAG, "software video: %ld pictures shown, %ld late and skipped in %lld s", shown - shown_at_stats,
                 dropped - dropped_at_stats, (long long)(mono_ms() - stats_ms) / 1000);
            shown_at_stats = shown, dropped_at_stats = dropped, stats_ms = mono_ms();
        }
        pthread_mutex_lock(&p->lock);
        int packets_waiting = sv->packet_count;
        bool decoder_done = sv->decoder_done;
        pthread_mutex_unlock(&p->lock);
        if (ended) {
            if (p->status.state == PLAYER_PLAYING && decoder_done && queued_ns == 0 && video_frames_waiting(&sv->frames) == 0 &&
                !sv->sound_held) {
                pthread_mutex_lock(&p->lock);
                p->status.state = PLAYER_ENDED;
                pthread_mutex_unlock(&p->lock);
                LOGI(TAG, "end of file");
                notify(p);
            }
            wait_for_request(p, p->status.state == PLAYER_ENDED ? 100 : 10);
            continue;
        }
        bool sound_full = !sv->device || queued_ns > MUSIC_AHEAD_MS * 1000000LL;
        if ((sound_full && packets_waiting >= VIDEO_PACKETS_AHEAD) || packets_waiting == VIDEO_PACKET_CAPACITY) {
            wait_for_request(p, 10);
            continue;
        }
        int err = av_read_frame(p->format, p->packet);
        if (err < 0) {
            if (p->stop || p->seek_pending) continue;
            if (!really_ended(p, err) && ++read_errors <= READ_RETRIES) {
                wait_to_retry_read(p, err, read_errors);
                continue;
            }
            if (!really_ended(p, err) && err != AVERROR_EOF) {
                fail_read(p, err);
                break;
            }
            if (p->audio) music_queue_packet(p, sv->device, NULL, &sv->queued_end_ns); /* the sound decoder's last frames */
            pthread_mutex_lock(&p->lock);
            bool queued = video_packets_push(p, NULL);
            pthread_mutex_unlock(&p->lock);
            if (queued) p->eos_pushed = ended = true;
            continue;
        }
        read_errors = 0;
        int index = p->packet->stream_index;
        p->last_read_pts_ns = packet_pts_ns(p->packet, p->format->streams[index]);
        if (index == p->video->index) {
            AVPacket *copy = av_packet_clone(p->packet);
            pthread_mutex_lock(&p->lock);
            if (copy && !video_packets_push(p, copy)) av_packet_free(&copy);
            pthread_mutex_unlock(&p->lock);
        } else if (p->audio && index == p->audio->index) {
            music_queue_packet(p, sv->device, p->packet, &sv->queued_end_ns);
        } else if (p->subtitle && index == p->subtitle->index) {
            decode_subtitle_packet(p, p->packet);
        }
        av_packet_unref(p->packet);
    }
    close_software_video(p);
    return NULL;
}

bool player_video_frame_due(Player *p) {
    if (!p || !p->soft_video.decoder) return false;
    return video_frames_due(&p->soft_video.frames, player_position_pts_ns(p));
}

bool player_video_frame(Player *p, const uint8_t **luma, const uint8_t **chroma, int *width, int *height, bool *is_new) {
    if (!p || !p->soft_video.decoder) return false;
    const VideoFrame *frame = video_frames_pick(&p->soft_video.frames, player_position_pts_ns(p), is_new);
    if (!frame) return false;
    *luma = frame->luma, *chroma = frame->chroma;
    *width = p->soft_video.frames.width, *height = p->soft_video.frames.height;
    return true;
}

bool player_video_frame_buffer(Player *p, int *fd, size_t *luma_offset, size_t *chroma_offset) {
    if (!p || !p->soft_video.decoder) return false;
    return video_frames_shown_buffer(&p->soft_video.frames, fd, luma_offset, chroma_offset);
}

/* ---- older formats, played by the TV's media server from the file */

#define FIRST_POSITION_TIMEOUT_MS 3000

static AVStream *first_stream(AVFormatContext *fmt, enum AVMediaType type) {
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == type) return fmt->streams[i];
    return NULL;
}

/* The media server plays the file's first audio track and shows none of its subtitles, so only that
   track and the subtitle files beside it are offered. */
static void offer_media_server_tracks(Player *p) {
    PlayerStatus *s = &p->status;
    pthread_mutex_lock(&p->lock);
    s->audio_track_count = 0;
    s->audio_track_current = -1;
    if (p->audio) {
        add_track(s->audio_tracks, &s->audio_track_count, p->audio);
        s->audio_track_current = 0;
    }
    int current_stream = s->subtitle_track_current >= 0 ? s->subtitle_tracks[s->subtitle_track_current].stream_index : -1;
    int kept = 0, current = -1;
    for (int i = 0; i < s->subtitle_track_count; i++) {
        if (s->subtitle_tracks[i].stream_index < SIDECAR_STREAM_BASE) continue;
        if (s->subtitle_tracks[i].stream_index == current_stream) current = kept;
        s->subtitle_tracks[kept++] = s->subtitle_tracks[i];
    }
    s->subtitle_track_count = kept;
    /* the default was a track in the file: the first subtitle file stands in, as choose_streams would pick */
    if (current < 0 && current_stream >= 0)
        for (int i = 0; current < 0 && i < kept; i++)
            if (!strstr(s->subtitle_tracks[i].label, "forced")) current = i;
    pthread_mutex_unlock(&p->lock);
    select_subtitle(p, current);
}

static bool media_server_refuses(const AVStream *audio) {
    const AVCodecParameters *par = audio->codecpar;
    return media_server_refuses_audio(par->codec_id, par->ch_layout.nb_channels, par->bit_rate);
}

/* MPEG-4 from the network is decoded here instead: every sound track and the subtitles in the file can
   then be chosen, which the media server doesn't offer. */
static bool media_server_plays(Player *p) {
    bool local = p->url[0] == '/', network = strncmp(p->url, "http://", 7) == 0 || vfs_is_remote(p->url);
    /* 1080i VC-1 is almost too slow to decode here, which still beats no sound. SD isn't, and the media server
       leaves its lines combed. */
    if (p->interlaced && p->video->codecpar->height > 576) {
        const AVStream *sound = first_stream(p->format, AVMEDIA_TYPE_AUDIO);
        return (local || network) && !(sound && (!media_server_plays_audio(sound->codecpar->codec_id) || media_server_refuses(sound)));
    }
    if (!media_server_video_codec(p->video->codecpar->codec_id)) return false;
    if (!plays_in_software(p->video)) return local || network;
    AVStream *audio = first_stream(p->format, AVMEDIA_TYPE_AUDIO);
    return local && !(audio && media_server_refuses(audio));
}

/* The address the media server opens the file at. malloc'd; NULL when it can't be offered. */
static char *media_server_uri(Player *p) {
    if (p->url[0] == '/') return file_uri(p->url);
    if (!vfs_is_remote(p->url)) return http_uri(p->url);
    char address[160];
    p->relay = share_relay_start(p->url, address, sizeof address);
    return p->relay ? strdup(address) : NULL;
}

static void *play_through_media_server(Player *p) {
    p->audio = first_stream(p->format, AVMEDIA_TYPE_AUDIO);
    if (p->audio && media_server_refuses(p->audio))
        return fail(p, "The TV can't play %s video with mono %s sound above 192 kbit/s", format_name(p->video->codecpar->codec_id),
                    format_name(p->audio->codecpar->codec_id)), NULL;
    p->through_media_server = true;
    offer_media_server_tracks(p);
    p->start_pts_ns = p->format->start_time != AV_NOPTS_VALUE ? p->format->start_time * 1000 : 0;
    describe_streams(p);
    pthread_mutex_lock(&p->lock);
    p->status.opened_ms = mono_ms() - p->t0_ms;
    pthread_mutex_unlock(&p->lock);
    notify(p);

    char *uri = media_server_uri(p);
    if (!uri) return fail(p, "Couldn't pass this file on to the TV's player"), NULL;
    char *payload = build_file_load_payload(uri, p->app_id, p->window_id);
    free(uri);
    LOGI(TAG, "load through the media server: %s", payload);
    bool started = start_pipeline(p, payload);
    free(payload);
    if (!started) {
        if (!p->stop) fail(p, "The TV's player couldn't open this %s file", format_name(p->video->codecpar->codec_id));
        return NULL;
    }
    pthread_mutex_lock(&p->pipeline_lock);
    pipeline_play(p->pipeline);
    pthread_mutex_unlock(&p->pipeline_lock);
    bool reported = false;
    if (p->options.start_ms > 0) {
        /* a seek before play is ignored: it goes in once the first position report says it plays */
        int64_t give_up_ms = mono_ms() + FIRST_POSITION_TIMEOUT_MS;
        while (!reported && !p->stop && mono_ms() < give_up_ms) {
            pthread_mutex_lock(&p->lock);
            reported = p->clock_frame_mono_ms != 0;
            pthread_mutex_unlock(&p->lock);
            if (!reported) sleep_ms(50);
        }
        if (!reported) LOGI(TAG, "no position report: starting from the beginning");
    }
    if (reported && !p->stop) {
        pthread_mutex_lock(&p->lock);
        p->seek_target_ns = p->options.start_ms * 1000000;
        p->seek_clock_target_ns = p->start_pts_ns + p->seek_target_ns;
        p->status.seeking = true;
        p->seek_pending = 1;
        pthread_mutex_unlock(&p->lock);
        do_seek(p);
    }
    /* The picture's arrival (first_frame_seen, which clears the UI to show the video) comes from the
       video info event: this route sends no FRAMEREADY. */
    if (p->paused) {
        pthread_mutex_lock(&p->pipeline_lock);
        pipeline_pause(p->pipeline);
        pthread_mutex_unlock(&p->pipeline_lock);
    }
    LOGI(TAG, "media server loaded after %lld ms", (long long)(mono_ms() - p->t0_ms));
    pthread_mutex_lock(&p->lock);
    p->loaded_mono_ms = mono_ms();
    p->status.state = PLAYER_PLAYING;
    pthread_mutex_unlock(&p->lock);
    notify(p);
    p->seeks_allowed = 1;
    while (!p->stop && p->status.state != PLAYER_FAILED) {
        handle_requests(p);
        watch_first_picture(p);
        wait_for_request(p, 500);
    }
    return NULL;
}

/* Whether the first pictures are interlaced; VC-1's header only says they may be. Reads from the start of
   the file: whoever plays it seeks. */
#define INTERLACE_PROBE_PICTURES 8
#define INTERLACE_PROBE_PACKETS 400
static bool first_pictures_interlaced(Player *p) {
    const AVCodec *codec = avcodec_find_decoder(p->video->codecpar->codec_id);
    AVCodecContext *decoder = codec ? avcodec_alloc_context3(codec) : NULL;
    AVFrame *picture = av_frame_alloc();
    bool interlaced = false;
    if (decoder && picture && avcodec_parameters_to_context(decoder, p->video->codecpar) >= 0 && avcodec_open2(decoder, codec, NULL) >= 0) {
        int pictures = 0;
        for (int i = 0; i < INTERLACE_PROBE_PACKETS && pictures < INTERLACE_PROBE_PICTURES && !interlaced && !p->stop; i++) {
            if (av_read_frame(p->format, p->packet) < 0) break;
            if (p->packet->stream_index == p->video->index) avcodec_send_packet(decoder, p->packet);
            av_packet_unref(p->packet);
            while (avcodec_receive_frame(decoder, picture) == 0) {
                pictures++;
                interlaced |= frame_is_interlaced(picture);
                av_frame_unref(picture);
            }
        }
    }
    av_frame_free(&picture);
    avcodec_free_context(&decoder);
    return interlaced;
}

/* Windows Media with DRM, which FFmpeg opens but can only decode to noise. */
static bool copy_protected(const AVFormatContext *format) {
    return strcmp(format->iformat->name, "asf") == 0 && (av_dict_get(format->metadata, "ASF_Protection_Type", NULL, 0) ||
                                                         av_dict_get(format->metadata, "encryption", NULL, 0));
}

static void *player_main(void *arg) {
    Player *p = arg;
    if (!open_input(p)) return NULL;
    if (copy_protected(p->format)) return fail(p, "This file is copy-protected (Windows Media DRM), so it can't be played"), NULL;
    p->sidecar_current = -1;
    p->video = best_stream(p->format, AVMEDIA_TYPE_VIDEO, -1);
    find_sidecars(p);
    choose_streams(p);
    if (!p->video && p->audio) return play_music(p);
    if (!p->video) return fail(p, "This file has no video or sound"), NULL;
    enum AVCodecID video_codec = p->video->codecpar->codec_id;
    if (video_codec == AV_CODEC_ID_VC1 && vc1_may_be_interlaced(p->video->codecpar->extradata, p->video->codecpar->extradata_size)) {
        p->interlaced = first_pictures_interlaced(p);
        LOGI(TAG, "VC-1 with %s pictures", p->interlaced ? "interlaced" : "whole");
    }
    if (!hw_video_codec_name(video_codec) && media_server_plays(p)) return play_through_media_server(p);
    if (plays_in_software(p->video)) return play_software_video(p);
    if (!hw_video_codec_name(video_codec))
        return fail(p, "%s video isn't supported yet", format_name(p->video->codecpar->codec_id)), NULL;
    if (!open_annexb_filter(p)) return fail(p, "Couldn't prepare the video stream"), NULL;
    if (p->audio) {
        const char *audio_mode = getenv("OUTPLAY_AUDIO");
        if (audio_mode && strcmp(audio_mode, "none") == 0) {
            p->audio->discard = AVDISCARD_ALL;
            p->audio = NULL;
        }
    }
    if (p->audio) {
        const AVCodecParameters *a = p->audio->codecpar;
        const char *audio_mode = getenv("OUTPLAY_AUDIO");
        bool force_software = audio_mode && strcmp(audio_mode, "software") == 0;
        p->audio_in_software = force_software || !hw_audio_codec_name(a->codec_id);
        if (p->audio_in_software && !open_software_audio(p, true)) {
            LOGI(TAG, "no decoder for %s audio: playing without sound", avcodec_get_name(a->codec_id));
            p->audio->discard = AVDISCARD_ALL;
            p->audio = NULL;
            p->audio_in_software = false;
        }
    }
    p->start_pts_ns = p->format->start_time != AV_NOPTS_VALUE ? p->format->start_time * 1000 : 0;
    p->audio_floor_pts_ns = INT64_MIN;
    p->pending_seek_check_ns = NO_PTS;
    describe_streams(p);
    pthread_mutex_lock(&p->lock);
    p->status.opened_ms = mono_ms() - p->t0_ms;
    pthread_mutex_unlock(&p->lock);
    notify(p);

    /* Starting part-way: demux from the keyframe before the start; the pipeline decodes from it but
       shows pictures only from ptsToDecode on. */
    int64_t show_from_pts_ns = NO_PTS;
    if (p->options.start_ms > 0) {
        show_from_pts_ns = p->start_pts_ns + p->options.start_ms * 1000000;
        if (av_seek_frame(p->format, -1, av_rescale_q(show_from_pts_ns, NS_TIME_BASE, AV_TIME_BASE_Q), AVSEEK_FLAG_BACKWARD) < 0)
            LOGI(TAG, "couldn't start at %lld ms", (long long)p->options.start_ms);
        p->audio_floor_pts_ns = show_from_pts_ns;
    }

    enum { HELD_MAX = 256 };
    AVPacket *held[HELD_MAX];
    int held_count = 0;
    int64_t first_video_pts_ns = NO_PTS;
    if (read_until_first_video(p, held, &held_count, HELD_MAX)) {
        first_video_pts_ns = packet_pts_ns(p->packet, p->video);
        if (show_from_pts_ns > first_video_pts_ns) first_video_pts_ns = show_from_pts_ns;
    }
    if (first_video_pts_ns == NO_PTS) {
        if (!p->stop) fail(p, "The file ended before its first picture");
    } else if (load_pipeline(p, first_video_pts_ns)) {
        pthread_mutex_lock(&p->lock);
        p->status.state = PLAYER_PLAYING;
        pthread_mutex_unlock(&p->lock);
        notify(p);
        p->seeks_allowed = 1; /* PLAYING: the UI may seek from here, and the main loop below carries it out */
        for (int i = 0; i < held_count && !p->stop; i++) route_packet(p, held[i]);
        route_packet(p, p->packet);

        int read_errors = 0;
        while (!p->stop && p->status.state != PLAYER_FAILED) {
            handle_requests(p);
            log_stats(p);
            watch_first_picture(p);
            int err = av_read_frame(p->format, p->packet);
            if (err < 0) {
                if (p->stop || p->seek_pending) continue;
                bool ended = really_ended(p, err);
                if (!p->eos_pushed && !ended && ++read_errors <= READ_RETRIES) {
                    wait_to_retry_read(p, err, read_errors);
                    continue;
                }
                const AVIOContext *pb = p->format->pb;
                if (!p->eos_pushed && !ended && (err != AVERROR_EOF || (pb && pb->error < 0 && pb->error != AVERROR_EOF))) {
                    fail_read(p, err);
                    break;
                }
                /* a plain end of file, even if earlier than the duration said, once retrying didn't help */
                if (!p->eos_pushed) {
                    LOGI(TAG, "end of file (%d)", err);
                    pthread_mutex_lock(&p->pipeline_lock);
                    pipeline_push_eos(p->pipeline);
                    pthread_mutex_unlock(&p->pipeline_lock);
                    p->eos_pushed = true;
                }
                wait_for_request(p, 200);
                continue;
            }
            read_errors = 0;
            if (p->packet->stream_index == p->video->index) p->last_read_pts_ns = packet_pts_ns(p->packet, p->video);
            route_packet(p, p->packet);
        }
    }
    for (int i = 0; i < held_count; i++) av_packet_free(&held[i]);
    return NULL;
}

/* ---- public API */

Player *player_open(const char *url, const PlayerOptions *options, const char *app_id, const char *window_id,
                    void (*wake)(void)) {
    Player *p = calloc(1, sizeof *p);
    p->options = *options;
    pthread_mutex_init(&p->lock, NULL);
    pthread_mutex_init(&p->pipeline_lock, NULL);
    pthread_cond_init(&p->wakeup, NULL);
    subtitle_queue_init(&p->subtitles);
    p->url = strdup(url);
    p->last_read_pts_ns = NO_PTS;
    p->app_id = strdup(app_id);
    p->window_id = strdup(window_id ? window_id : "");
    p->wake = wake;
    p->t0_ms = mono_ms();
    p->packet = av_packet_alloc();
    p->filtered = av_packet_alloc();
    p->status.state = PLAYER_OPENING;
    p->status.subtitle_track_current = -1;
    p->thread_started = pthread_create(&p->thread, NULL, player_main, p) == 0;
    if (!p->thread_started) fail(p, "Couldn't start the player");
    return p;
}

void player_status(Player *p, PlayerStatus *out) {
    pthread_mutex_lock(&p->lock);
    *out = p->status;
    out->paused = p->paused;
    pthread_mutex_unlock(&p->lock);
}

#define CLOCK_MAX_EXTRAPOLATION_MS 500

int64_t player_position_pts_ns(Player *p) {
    pthread_mutex_lock(&p->lock);
    int64_t position = -1;
    if (p->clock_frame_mono_ms) {
        int64_t elapsed_ms = p->paused || p->status.seeking ? 0 : mono_ms() - p->clock_frame_mono_ms;
        if (elapsed_ms > CLOCK_MAX_EXTRAPOLATION_MS) elapsed_ms = CLOCK_MAX_EXTRAPOLATION_MS;
        position = p->clock_frame_pts_ns + elapsed_ms * 1000000;
    }
    /* the pipeline's last reports after the end are no position: the clock stops at the end (only
       then: a duration from the header can be short of the real end) */
    int64_t end = p->status.duration_ns > 0 ? p->start_pts_ns + p->status.duration_ns : -1;
    if (end > 0 && p->status.state == PLAYER_ENDED) position = end;
    pthread_mutex_unlock(&p->lock);
    return position;
}

int64_t player_frame_age_ms(Player *p) {
    pthread_mutex_lock(&p->lock);
    int64_t age = p->clock_frame_mono_ms ? mono_ms() - p->clock_frame_mono_ms : -1;
    pthread_mutex_unlock(&p->lock);
    return age;
}

void player_toggle_pause(Player *p) {
    int64_t position = player_position_pts_ns(p);
    pthread_mutex_lock(&p->lock);
    if (position >= 0) p->clock_frame_pts_ns = position, p->clock_frame_mono_ms = mono_ms();
    p->paused = !p->paused;
    bool paused = p->paused;
    pthread_cond_broadcast(&p->wakeup);
    pthread_mutex_unlock(&p->lock);
    if (!p->loaded) return;
    pthread_mutex_lock(&p->pipeline_lock);
    if (paused) pipeline_pause(p->pipeline);
    else pipeline_play(p->pipeline);
    pthread_mutex_unlock(&p->pipeline_lock);
    notify(p);
}

/* Content time being shown, or where a pending seek is going. -1 before the first picture. */
static int64_t current_content_ns(Player *p) {
    pthread_mutex_lock(&p->lock);
    bool pending = p->seek_pending;
    int64_t target = p->seek_target_ns;
    pthread_mutex_unlock(&p->lock);
    if (pending) return target;
    int64_t position = player_position_pts_ns(p);
    return position >= 0 ? position - p->start_pts_ns : -1;
}

void player_seek_to(Player *p, int64_t content_ns) {
    pthread_mutex_lock(&p->lock);
    if (p->status.state == PLAYER_OPENING || p->status.state == PLAYER_FAILED) { /* nothing to seek in yet */
        pthread_mutex_unlock(&p->lock);
        return;
    }
    if (content_ns < 0) content_ns = 0;
    if (p->status.duration_ns > 0 && content_ns > p->status.duration_ns) content_ns = p->status.duration_ns;
    p->seek_target_ns = content_ns;
    p->seek_pending = 1;
    p->status.seeking = true;
    p->seek_clock_target_ns = p->clock_frame_pts_ns = p->start_pts_ns + content_ns;
    p->clock_frame_mono_ms = mono_ms();
    pthread_cond_broadcast(&p->wakeup);
    pthread_mutex_unlock(&p->lock);
    notify(p);
}

void player_seek_relative(Player *p, int64_t delta_ns) {
    int64_t content = current_content_ns(p);
    player_seek_to(p, (content >= 0 ? content : 0) + delta_ns);
}

bool player_seek_chapter(Player *p, int direction) {
    int64_t content = current_content_ns(p);
    if (content < 0) return false;
    /* back goes to the start of this chapter, or the previous one when this one has just begun */
    const int64_t just_started_ns = 3 * NS_PER_SEC;
    int64_t target = -1;
    pthread_mutex_lock(&p->lock);
    for (int i = 0; i < p->status.chapter_count; i++) {
        int64_t start = p->status.chapter_starts_ns[i];
        if (direction > 0 && start > content + NS_PER_SEC) {
            target = start;
            break;
        }
        if (direction < 0 && start < content - just_started_ns) target = start;
    }
    pthread_mutex_unlock(&p->lock);
    if (target < 0) return false;
    player_seek_to(p, target);
    return true;
}

bool player_spectrum(Player *p, uint8_t *bands) {
    int64_t heard = player_position_pts_ns(p);
    pthread_mutex_lock(&p->lock);
    int best = -1;
    int64_t best_pts = 0;
    for (int i = 0; i < p->spectrum_count; i++) {
        int slot = (p->spectrum_head - 1 - i + (int)ARRAY_LEN(p->spectrum)) % (int)ARRAY_LEN(p->spectrum);
        int64_t pts = p->spectrum[slot].pts_ns;
        if (pts <= heard && (best < 0 || pts > best_pts)) best = slot, best_pts = pts;
    }
    if (best >= 0) memcpy(bands, p->spectrum[best].bands, SPECTRUM_BANDS);
    pthread_mutex_unlock(&p->lock);
    return best >= 0;
}

void player_select_subtitle(Player *p, int track) {
    pthread_mutex_lock(&p->lock);
    if (track < p->status.subtitle_track_count) p->subtitle_request = track >= 0 ? track + 1 : -1;
    pthread_cond_broadcast(&p->wakeup);
    pthread_mutex_unlock(&p->lock);
}

SubtitleQueue *player_subtitles(Player *p) { return &p->subtitles; }

static void release_pipeline(Player *p) {
    pthread_mutex_lock(&p->pipeline_lock);
    if (p->pipeline) {
        pipeline_unload(p->pipeline);
        pipeline_destroy(p->pipeline);
        p->pipeline = NULL;
    }
    pthread_mutex_unlock(&p->pipeline_lock);
}

static void free_player(Player *p);

/* Waits out a player thread stuck in a read (a share that went away) off the UI thread. */
static void *reap_player(void *arg) {
    Player *p = arg;
    pthread_join(p->thread, NULL);
    free_player(p);
    return NULL;
}

#define CLOSE_WAIT_MS 1500

void player_close(Player *p) {
    if (!p) return;
    p->stop = 1;
    pthread_mutex_lock(&p->lock);
    pthread_cond_broadcast(&p->wakeup);
    pthread_mutex_unlock(&p->lock);
    if (p->thread_started) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += CLOSE_WAIT_MS / 1000;
        until.tv_nsec += (long)(CLOSE_WAIT_MS % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) until.tv_sec++, until.tv_nsec -= 1000000000L;
        if (pthread_timedjoin_np(p->thread, NULL, &until) != 0) {
            /* the thread is blocked in the kernel; the decoder is freed now so the next file can play */
            LOGI(TAG, "player thread still busy after %d ms; finishing in the background", CLOSE_WAIT_MS);
            release_pipeline(p);
            /* the software video decoder thread stops now; its memory goes when the player thread ends
               (it is that thread's to free, once its read gives up) */
            pthread_mutex_lock(&p->lock);
            if (p->soft_video.thread_started) pthread_cond_broadcast(&p->soft_video.packets_changed);
            pthread_mutex_unlock(&p->lock);
            pthread_t reaper;
            if (pthread_create(&reaper, NULL, reap_player, p) == 0) pthread_detach(reaper);
            return; /* leaked if no thread could be made: better than freeing what the stuck thread uses */
        }
    }
    free_player(p);
}

static void free_player(Player *p) {
    release_pipeline(p);
    share_relay_stop(p->relay);
    av_bsf_free(&p->annexb);
    close_software_audio(&p->soft_audio);
    avcodec_free_context(&p->subtitle_decoder);
    av_packet_free(&p->packet);
    av_packet_free(&p->filtered);
    media_close(&p->format);
    video_decoder_close(p->soft_video.decoder);
    subtitle_queue_destroy(&p->subtitles);
    for (int i = 0; i < p->sidecar_count; i++) subtitle_list_free(p->sidecars[i].items);
    pthread_mutex_destroy(&p->lock);
    pthread_mutex_destroy(&p->pipeline_lock);
    pthread_cond_destroy(&p->wakeup);
    free(p->url), free(p->app_id), free(p->window_id);
    free(p);
}
