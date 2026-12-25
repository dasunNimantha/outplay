#include "slideshow_music.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
/* Folders in the chosen one are searched too. A server's top folder can hold everything it has, listed
   several ways: the search stops at these. */
#define FOLDER_DEPTH_MAX 6
#define FOLDERS_MAX 400
#define SONGS_MAX 2000

typedef struct {
    unsigned serial;
    char *folder, *server; /* server: a DLNA control URL, or "" */
    int folder_count;
    struct {
        dev_t device;
        ino_t inode;
    } searched[FOLDERS_MAX]; /* local folders: a link can lead back up */
    int searched_count;
    EntryList found; /* every song so far: servers list the same one under artist, album and genre */
    void (*wake)(void);
} SongSearch;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
/* under g_lock */
static unsigned g_serial;      /* of the slideshow wanting music now */
static EntryList g_new_songs;  /* waiting for the UI thread */
static bool g_search_finished;

static struct {
    bool started, paused;
    bool searching;
    bool gave_up; /* the folder couldn't be listed, or none of its songs play */
    void (*wake)(void);
    EntryList songs;
    int index;
    int failures; /* songs in a row that wouldn't play */
    Player *player;
    int64_t last_check_ms;
} m;

static void search_free(SongSearch *search) {
    entry_list_free(&search->found);
    free(search->folder), free(search->server);
    free(search);
}

static bool still_wanted(const SongSearch *search) {
    pthread_mutex_lock(&g_lock);
    bool wanted = search->serial == g_serial;
    pthread_mutex_unlock(&g_lock);
    return wanted;
}

static bool already_found(const SongSearch *search, const char *location) {
    for (int i = 0; i < search->found.count; i++)
        if (strcmp(search->found.items[i].location, location) == 0) return true;
    return false;
}

/* False when this local folder was searched before, under this name or through a link. */
static bool first_visit(SongSearch *search, const char *folder) {
    struct stat st;
    if (stat(folder, &st) != 0) return true; /* on a share Outplay reads itself: those have no links */
    for (int i = 0; i < search->searched_count; i++)
        if (search->searched[i].device == st.st_dev && search->searched[i].inode == st.st_ino) return false;
    if (search->searched_count < FOLDERS_MAX) {
        search->searched[search->searched_count].device = st.st_dev;
        search->searched[search->searched_count++].inode = st.st_ino;
    }
    return true;
}

/* Hands the folder's own songs over at once: the music starts while the folders in it are searched. */
static void hand_over_songs(SongSearch *search, const EntryList *entries) {
    int first_new = search->found.count;
    for (int i = 0; i < entries->count && search->found.count < SONGS_MAX; i++) {
        const Entry *entry = &entries->items[i];
        if (entry->kind == ENTRY_AUDIO && !already_found(search, entry->location))
            entry_list_add(&search->found, ENTRY_AUDIO, entry->name, entry->location);
    }
    if (search->found.count == first_new) return;
    pthread_mutex_lock(&g_lock);
    if (search->serial == g_serial)
        for (int i = first_new; i < search->found.count; i++)
            entry_list_add(&g_new_songs, ENTRY_AUDIO, search->found.items[i].name, search->found.items[i].location);
    pthread_mutex_unlock(&g_lock);
    if (search->wake) search->wake();
}

static bool search_folder(SongSearch *search, const char *folder, int depth, char *error, size_t error_size) {
    const volatile int cancel = 0;
    EntryList entries = {0};
    search->folder_count++;
    bool listed = search->server[0] ? upnp_browse(search->server, folder, &entries, &cancel, error, error_size)
                                    : local_list(folder, &entries, error, error_size);
    if (listed) hand_over_songs(search, &entries);
    for (int i = 0; listed && i < entries.count && depth < FOLDER_DEPTH_MAX; i++) {
        const Entry *entry = &entries.items[i];
        if (search->folder_count >= FOLDERS_MAX || search->found.count >= SONGS_MAX || !still_wanted(search)) break;
        if (entry->kind != ENTRY_FOLDER) continue;
        if (!search->server[0] && (hidden_has(entry->location) || !first_visit(search, entry->location))) continue;
        char ignored[160];
        search_folder(search, entry->location, depth + 1, ignored, sizeof ignored);
    }
    entry_list_free(&entries);
    return listed;
}

static void *search_thread(void *arg) {
    SongSearch *search = arg;
    char error[160] = "";
    bool listed = false;
    for (int attempt = 0; attempt < LIST_ATTEMPTS && !listed && still_wanted(search); attempt++) {
        if (attempt) sleep(LIST_RETRY_S);
        char *folder = search->server[0] ? strdup(search->folder) : folder_from_id(search->folder, LOCAL_USB_ROOT);
        search->searched_count = 0;
        if (folder && !search->server[0]) first_visit(search, folder);
        listed = folder && search_folder(search, folder, 0, error, sizeof error);
        free(folder);
    }
    LOGI(TAG, "music: %d songs in %d folders from %s%s%s", search->found.count, search->folder_count, search->folder,
         listed ? "" : ": ", listed ? "" : error);
    pthread_mutex_lock(&g_lock);
    if (search->serial == g_serial) g_search_finished = true;
    pthread_mutex_unlock(&g_lock);
    if (search->wake) search->wake();
    search_free(search);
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
    m.started = true, m.paused = false, m.searching = true, m.wake = wake;
    SongSearch *search = calloc(1, sizeof *search);
    search->folder = strdup(prefs->slideshow_music);
    search->server = strdup(prefs->slideshow_music_server);
    search->wake = wake;
    pthread_mutex_lock(&g_lock);
    search->serial = ++g_serial;
    pthread_mutex_unlock(&g_lock);
    pthread_t thread;
    if (pthread_create(&thread, NULL, search_thread, search) == 0) pthread_detach(thread);
    else search_free(search), m.searching = false, m.gave_up = true;
}

void slideshow_music_pause(void) {
    if (!m.started || m.paused) return;
    m.paused = true;
    if (m.player) player_toggle_pause(m.player);
}

void slideshow_music_stop(void) {
    pthread_mutex_lock(&g_lock);
    g_serial++;
    entry_list_free(&g_new_songs);
    g_search_finished = false;
    pthread_mutex_unlock(&g_lock);
    player_close(m.player);
    entry_list_free(&m.songs);
    memset(&m, 0, sizeof m);
}

void slideshow_music_tick(void) {
    if (!m.started) return;
    pthread_mutex_lock(&g_lock);
    EntryList new_songs = g_new_songs;
    g_new_songs = (EntryList){0};
    if (g_search_finished) m.searching = false;
    pthread_mutex_unlock(&g_lock);
    int first_new = m.songs.count;
    for (int i = 0; i < new_songs.count; i++)
        entry_list_add(&m.songs, ENTRY_AUDIO, new_songs.items[i].name, new_songs.items[i].location);
    entry_list_free(&new_songs);
    if (!m.player && m.songs.count > first_new) play_song(first_new);
    if (!m.player && !m.searching) m.gave_up = true;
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
        m.player = NULL; /* a song still to be found may play */
        return;
    }
    play_song((m.index + 1) % m.songs.count);
}

const char *slideshow_music_title(void) { return m.player ? m.songs.items[m.index].name : NULL; }

bool slideshow_music_failed(void) { return m.gave_up; }
