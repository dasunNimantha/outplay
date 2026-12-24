#include "slideshow_music.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../core/util.h"
#include "../library/entries.h"
#include "../library/hidden.h"
#include "../library/local.h"
#include "../library/upnp.h"
#include "../player/player.h"
#include "settings.h"

#define TAG "slideshow"
/* A share may still be connecting just after Outplay starts. */
#define LIST_ATTEMPTS 6
#define LIST_RETRY_S 3
#define STATUS_CHECK_MS 250

typedef struct {
    unsigned serial;
    char *folder, *server; /* server: a DLNA control URL, or "" */
    EntryList songs;
    void (*wake)(void);
} SongSearch;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_serial;       /* of the slideshow wanting music now; under g_lock */
static SongSearch *g_found;     /* waiting for the UI thread; under g_lock */

static struct {
    bool started, paused;
    bool gave_up; /* the folder couldn't be listed, or none of its songs play */
    void (*wake)(void);
    EntryList songs;
    int index;
    int failures; /* songs in a row that wouldn't play */
    Player *player;
    int64_t last_check_ms;
} m;

static void search_free(SongSearch *search) {
    if (!search) return;
    entry_list_free(&search->songs);
    free(search->folder), free(search->server);
    free(search);
}

static bool still_wanted(const SongSearch *search) {
    pthread_mutex_lock(&g_lock);
    bool wanted = search->serial == g_serial;
    pthread_mutex_unlock(&g_lock);
    return wanted;
}

static void *search_thread(void *arg) {
    SongSearch *search = arg;
    char error[160] = "";
    bool listed = false;
    for (int attempt = 0; attempt < LIST_ATTEMPTS && !listed && still_wanted(search); attempt++) {
        if (attempt) sleep(LIST_RETRY_S);
        const volatile int cancel = 0;
        if (search->server[0]) {
            listed = upnp_browse(search->server, search->folder, &search->songs, &cancel, error, sizeof error);
        } else {
            char *folder = folder_from_id(search->folder, LOCAL_USB_ROOT);
            listed = folder && local_list(folder, &search->songs, error, sizeof error);
            free(folder);
        }
        if (!listed) entry_list_free(&search->songs);
    }
    for (int i = search->songs.count - 1; i >= 0; i--)
        if (search->songs.items[i].kind != ENTRY_AUDIO) entry_list_remove(&search->songs, i);
    LOGI(TAG, "music: %d songs in %s%s%s", search->songs.count, search->folder, listed ? "" : ": ", listed ? "" : error);
    void (*wake)(void) = search->wake;
    pthread_mutex_lock(&g_lock);
    bool wanted = search->serial == g_serial;
    if (wanted) g_found = search;
    pthread_mutex_unlock(&g_lock);
    if (!wanted) search_free(search);
    else if (wake) wake();
    return NULL;
}

static void play_song(int index) {
    player_close(m.player);
    m.index = index;
    PlayerOptions options = {.audio_stream = PLAYER_TRACK_DEFAULT, .subtitle_stream = PLAYER_TRACK_OFF};
    m.player = player_open(m.songs.items[index].location, &options, "", "", m.wake);
    if (m.paused) player_toggle_pause(m.player);
}

void slideshow_music_play(void (*wake)(void)) {
    const Settings *prefs = settings();
    if (!prefs->slideshow_music_on || !prefs->slideshow_music[0]) return;
    if (m.gave_up) slideshow_music_stop(); /* tried again from the start: its share or drive may be back */
    if (m.started) {
        if (m.paused && m.player) player_toggle_pause(m.player);
        m.paused = false;
        return;
    }
    m.started = true, m.paused = false, m.wake = wake;
    SongSearch *search = calloc(1, sizeof *search);
    search->folder = strdup(prefs->slideshow_music);
    search->server = strdup(prefs->slideshow_music_server);
    search->wake = wake;
    pthread_mutex_lock(&g_lock);
    search->serial = ++g_serial;
    pthread_mutex_unlock(&g_lock);
    pthread_t thread;
    if (pthread_create(&thread, NULL, search_thread, search) == 0) pthread_detach(thread);
    else search_free(search), m.gave_up = true;
}

void slideshow_music_pause(void) {
    if (!m.started || m.paused) return;
    m.paused = true;
    if (m.player) player_toggle_pause(m.player);
}

void slideshow_music_stop(void) {
    pthread_mutex_lock(&g_lock);
    g_serial++;
    SongSearch *found = g_found;
    g_found = NULL;
    pthread_mutex_unlock(&g_lock);
    search_free(found);
    player_close(m.player);
    entry_list_free(&m.songs);
    memset(&m, 0, sizeof m);
}

void slideshow_music_tick(void) {
    if (!m.started) return;
    pthread_mutex_lock(&g_lock);
    SongSearch *found = g_found;
    g_found = NULL;
    pthread_mutex_unlock(&g_lock);
    if (found) {
        m.songs = found->songs;
        found->songs = (EntryList){0};
        search_free(found);
        if (m.songs.count) play_song(0);
        else m.gave_up = true;
    }
    int64_t now = mono_ms();
    if (!m.player || now - m.last_check_ms < STATUS_CHECK_MS) return;
    m.last_check_ms = now;
    PlayerStatus status;
    player_status(m.player, &status);
    if (status.state == PLAYER_PLAYING) m.failures = 0;
    if (status.state != PLAYER_ENDED && status.state != PLAYER_FAILED) return;
    if (status.state == PLAYER_FAILED && ++m.failures >= m.songs.count) {
        LOGI(TAG, "music: none of the songs play (%s)", status.error);
        player_close(m.player);
        m.player = NULL;
        m.gave_up = true;
        return;
    }
    play_song((m.index + 1) % m.songs.count);
}

const char *slideshow_music_title(void) { return m.player ? m.songs.items[m.index].name : NULL; }
