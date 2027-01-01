#define _GNU_SOURCE
#include "../app.h"
#include "browser.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "../../third_party/cJSON.h"
#include "../core/resume.h"
#include "../core/util.h"
#include "../library/entries.h"
#include "../library/hidden.h"
#include "../library/local.h"
#include "../library/sources.h"
#include "../library/upnp.h"
#include "../library/vfs.h"
#include "../capabilities.h"
#include "../net_share.h"
#include "../usb_access.h"
#include "artwork.h"
#include "font.h"
#include "gfx.h"
#include "icons.h"
#include "images.h"
#include "motion.h"
#include "source_form.h"
#include "settings.h"
#include "settings_pages.h"
#include "theme.h"

#define TAG "browser"
#define MAX_DEPTH 32
#define DISCOVERY_MS 2000
/* Drives are rescanned this often on the home screen (USB drives come and go). */
#define DRIVE_RESCAN_MS 3000
#define RECENT_MAX 24
/* Unplugged drives stay on the home screen this long after they were last seen. */
#define FORGET_DRIVE_MS (24LL * 3600 * 1000)
#define MAX_ITEMS 256 /* animated items per screen */
#define MAX_SHARES 32
/* visible_cards: the "add a network source" card */
#define ADD_CARD (-1)
/* Settings' theme chooser shows one card per theme; the cards list holds them as THEME_CARD(index). */
#define THEME_CARD(index) (-2 - (index))
#define IS_THEME_CARD(card) ((card) <= -2)
#define THEME_OF_CARD(card) (-2 - (card))

/* ---- layout (virtual 1920x1080) */

#define RAIL_W 440.0f
#define MAIN_X 500.0f
#define MAIN_R 80.0f /* right margin */
#define MAIN_TOP 160.0f
#define CARD_COLUMNS 3
#define CARD_GAP 26.0f
#define CARD_H 250.0f
#define RECENT_COLUMNS 3
#define RECENT_H 144.0f
#define SECTION_GAP 64.0f
#define FOCUS_ZOOM 1.04f

/* the panel in the rail's place while a music folder is chosen */
#define PANEL_X 72.0f
#define PANEL_W 340.0f
#define CANCEL_Y 560.0f
#define CANCEL_W 190.0f
#define CANCEL_H 72.0f

#define GRID_X 80.0f
#define GRID_TOP 176.0f
#define ITEM_PAD 14.0f

/* How a folder shows its items; one choice for all folders, kept in prefs.json. */
typedef enum { VIEW_GRID, VIEW_COMPACT, VIEW_LIST, VIEW_COUNT } FolderView;
static const char *const VIEW_NAMES[VIEW_COUNT] = {"Grid", "Compact", "List"};
static const char *const VIEW_KEYS[VIEW_COUNT] = {"grid", "compact", "list"};
/* place->focus on the header row (back button, the path's crumbs, the view button); which one is
   g.header_item */
#define FOCUS_HEADER (-1)

typedef enum { PLACE_HOME, PLACE_FOLDER, PLACE_UPNP } PlaceKind;
typedef enum { RAIL_ALL, RAIL_DRIVES, RAIL_NETWORK, RAIL_RECENT, RAIL_SETTINGS, RAIL_COUNT } RailItem;
typedef enum { ZONE_RAIL, ZONE_CARDS, ZONE_RECENT, ZONE_SETTINGS } Zone; /* ZONE_SETTINGS: the Settings list */

typedef struct {
    PlaceKind kind;
    char *title;
    char *location;    /* folder path, or UPnP object id */
    char *control_url; /* UPnP */
    char *share_id;    /* a share still being mounted: location is set once it is */
    int source_index;  /* the top of a network source the owner added: which (servers.json), else -1 */
    EntryList entries;
    bool has_songs;
    int focus;
    bool loading;
    char error[224]; /* room for the listing's error and the sentence around it */
    Motion scroll_y;
    Motion zoom[MAX_ITEMS];
} Place;

/* A listing running on a worker thread. */
typedef struct {
    pthread_t thread;
    int depth;       /* the place it lists */
    unsigned serial; /* stale results (the user went back) are dropped */
    PlaceKind kind;
    char *location, *control_url;
    volatile int cancel;
    EntryList result;
    bool ok;
    char error[160];
} Listing;

/* An SMB/NFS mount this session, by source id. */
typedef struct {
    char id[48], path[160], error[192];
    bool mounted, mounting;
} ShareState;

typedef struct ServerCheck {
    unsigned form_serial;
    char *address, *location;
    bool ok;
    char error[160];
} ServerCheck;

static struct {
    Place stack[MAX_DEPTH];
    int depth; /* index of the current place */
    void (*wake)(void);
    bool dirty;
    pthread_mutex_t lock;
    Listing *finished; /* finished listing waiting to be taken by the UI thread */
    Listing *running;  /* the newest listing still running: cancelled when the user moves on */
    unsigned listing_serial;
    char *drives_path; /* drives.json: drives seen before, shown as unplugged */
    /* network sources the owner added (servers.json) */
    char *sources_path;
    NetSourceList net_sources;
    ShareState shares[MAX_SHARES];
    int share_count;
    /* the add/edit form: which source (-1 new), and the check running for it */
    int form_index;
    unsigned form_serial;
    NetSource form_candidate;
    struct ServerCheck *checked; /* finished DLNA check waiting for the UI thread */
    /* media servers: discovered on the LAN plus added by address */
    EntryList servers; /* ENTRY_SERVER; location = control URL; unavailable when it didn't answer */
    bool discovery_running;
    int64_t last_drive_scan_ms;
    /* USB drives in the jail (usb_access.h) */
    char usb_seen[512];        /* the drive folders at the last sync: a change triggers another */
    int64_t last_usb_sync_ms;
    int usb_sync_attempts;     /* for drives still waiting after syncing */
    bool usb_synced;           /* a sync answered: a folder on a drive checks it's still there */

    /* home */
    EntryList sources, recent;
    RailItem rail;
    bool choosing_music; /* a folder is being chosen for Settings' slideshow music */
    bool theme_chooser; /* Settings shows the theme cards instead of its list */
    Zone zone;
    int card_focus, recent_focus;
    Motion card_zoom[MAX_ITEMS], recent_zoom[RECENT_MAX], rail_highlight, home_scroll;
    /* the rail item under the pointer (-1 none): only highlighted, a click chooses it */
    int rail_hover, rail_hover_shown;
    Motion rail_hover_glow;

    FolderView view;
    int header_item; /* 0 back, 1..n the crumbs of the folders above, then header_actions, then the view button */
    char *prefs_path;
    char toast[240];
    int64_t toast_until_ms;
    int64_t last_tick_ms;
    char clock[8];
    float spinner_phase;
    /* A file chosen on a share still connecting (Outplay just started): it plays once the share is
       ready, without being chosen again. */
    struct {
        BrowserChoice choice; /* choice.count == 0: none */
        int slot;             /* g.shares */
        bool ready;
        int64_t since_ms;
    } pending;
} g;

static Place *current(void) { return &g.stack[g.depth]; }

/* A webOS 9+ TV whose root probe said no: USB drives in the jail and kernel mounts can't work. */
static bool unrooted(void) { return usb_access_jailed() && capabilities_known() && !capability_root(); }

static void place_free(Place *place) {
    free(place->title), free(place->location), free(place->control_url), free(place->share_id);
    entry_list_free(&place->entries);
    memset(place, 0, sizeof *place);
}

static void notify(void) {
    if (g.wake) g.wake();
}

static void show_toast(const char *text) {
    snprintf(g.toast, sizeof g.toast, "%s", text);
    g.toast_until_ms = mono_ms() + 3500;
    g.dirty = true;
}

static bool playable(const Entry *entry) { return entry->kind == ENTRY_VIDEO || entry->kind == ENTRY_AUDIO; }
/* A file rather than a place: played, viewed or read. */
static bool is_file(const Entry *entry) { return playable(entry) || entry->kind == ENTRY_PHOTO || entry->kind == ENTRY_DOCUMENT; }

static void fill_resume_points(EntryList *list) {
    for (int i = 0; i < list->count; i++)
        list->items[i].resume_ms = playable(&list->items[i]) ? resume_get(list->items[i].location) : 0;
}

/* ---- media servers */

/* "Plex Media Server: plex" reads as "Plex"; another server name after the colon is kept. */
static char *server_display_name(const char *name) {
    static const char PLEX_PREFIX[] = "Plex Media Server: ";
    if (strncmp(name, PLEX_PREFIX, sizeof PLEX_PREFIX - 1) != 0) return strdup(name);
    const char *server = name + sizeof PLEX_PREFIX - 1;
    return strcasecmp(server, "plex") == 0 || !*server ? strdup("Plex") : str_printf("Plex · %s", server);
}

/* "192.168.1.20" from "http://192.168.1.20:32469/...". */
static void url_host(const char *url, char *out, size_t size) {
    const char *start = strstr(url, "://");
    start = start ? start + 3 : url;
    size_t length = strcspn(start, ":/");
    snprintf(out, size, "%.*s", (int)length, start);
}

/* The saved source with this id, or -1. Under g.lock: the list changes on the UI thread. */
static int find_source(const char *source_id) {
    for (int i = 0; i < g.net_sources.count; i++) {
        char id[48];
        net_source_id(&g.net_sources.items[i], id, sizeof id);
        if (strcmp(id, source_id) == 0) return i;
    }
    return -1;
}

/* source_id: the saved source it came from (looked up now: sources can be added or removed while a
   server is being asked), or NULL for one found on the LAN; label: the owner's name for it, or NULL. */
static void add_server(const char *name, const char *label, const char *control_url, bool answered, const char *source_id) {
    pthread_mutex_lock(&g.lock);
    int source_index = source_id ? find_source(source_id) : -1;
    if (source_id && source_index < 0) { /* removed or changed meanwhile */
        pthread_mutex_unlock(&g.lock);
        return;
    }
    bool known = false;
    for (int i = 0; i < g.servers.count; i++) {
        Entry *server = &g.servers.items[i];
        if (strcmp(server->location, control_url) != 0) continue;
        known = true;
        if (server->source_index < 0 && source_index >= 0) { /* found on the LAN, now also saved */
            server->source_index = source_index;
            if (label) str_set(&server->name, label);
        }
    }
    if (!known) {
        char *display = label ? strdup(label) : server_display_name(name);
        Entry *entry = entry_list_add(&g.servers, ENTRY_SERVER, display, control_url);
        free(display);
        entry->control_url = strdup(control_url);
        entry->unavailable = !answered;
        entry->source_index = source_index;
    }
    pthread_mutex_unlock(&g.lock);
    g.dirty = true;
    notify();
}

/* A saved DLNA source, copied for a worker thread. */
typedef struct {
    char *location, *label;
    char id[48];
} SavedServer;

static void describe_and_add(const char *location, const char *label, const char *source_id) {
    UpnpServer server;
    char error[160];
    if (upnp_describe(location, &server, NULL, error, sizeof error)) {
        LOGI(TAG, "media server %s at %s", server.name, server.control_url);
        add_server(server.name, label, server.control_url, true, source_id);
        upnp_server_free(&server);
        return;
    }
    LOGI(TAG, "media server %s: %s", location, error);
    if (source_id) { /* added by address but not answering: shown as offline */
        char host[96];
        url_host(location, host, sizeof host);
        add_server(host, label, location, false, source_id);
    }
}

typedef struct {
    SavedServer *saved;
    int count;
} DiscoveryJob;

static DiscoveryJob saved_servers(int only_index) {
    DiscoveryJob job = {0};
    for (int i = 0; i < g.net_sources.count; i++) {
        const NetSource *source = &g.net_sources.items[i];
        if (source->protocol != SOURCE_DLNA || (only_index >= 0 && i != only_index)) continue;
        job.saved = realloc(job.saved, sizeof *job.saved * (size_t)(job.count + 1));
        SavedServer *saved = &job.saved[job.count++];
        *saved = (SavedServer){strdup(source->host), xstrdup(source->name), ""};
        net_source_id(source, saved->id, sizeof saved->id);
    }
    return job;
}

static void free_discovery_job(DiscoveryJob *job) {
    for (int i = 0; i < job->count; i++) free(job->saved[i].location), free(job->saved[i].label);
    free(job->saved);
    free(job);
}

/* Describes one newly saved server (no LAN search). */
static void *saved_server_thread(void *arg) {
    DiscoveryJob *job = arg;
    for (int i = 0; i < job->count; i++) describe_and_add(job->saved[i].location, job->saved[i].label, job->saved[i].id);
    free_discovery_job(job);
    g.dirty = true;
    g.last_drive_scan_ms = 0;
    notify();
    return NULL;
}

static void *discovery_thread(void *arg) {
    DiscoveryJob *job = arg;
    for (int i = 0; i < job->count; i++) describe_and_add(job->saved[i].location, job->saved[i].label, job->saved[i].id);
    free_discovery_job(job);
    char **locations;
    int found = upnp_discover(DISCOVERY_MS, &locations);
    for (int i = 0; i < found; i++) {
        describe_and_add(locations[i], NULL, NULL);
        free(locations[i]);
    }
    free(locations);
    pthread_mutex_lock(&g.lock);
    g.discovery_running = false;
    pthread_mutex_unlock(&g.lock);
    g.dirty = true;
    notify();
    return NULL;
}

static void start_discovery(void) {
    pthread_mutex_lock(&g.lock);
    bool start = !g.discovery_running;
    g.discovery_running = true;
    pthread_mutex_unlock(&g.lock);
    if (!start) return;
    DiscoveryJob *job = malloc(sizeof *job);
    *job = saved_servers(-1);
    pthread_t thread;
    if (pthread_create(&thread, NULL, discovery_thread, job) == 0) {
        pthread_detach(thread);
    } else {
        g.discovery_running = false;
        free_discovery_job(job);
    }
}

static void describe_saved_server(int source_index) {
    DiscoveryJob *job = malloc(sizeof *job);
    *job = saved_servers(source_index);
    pthread_t thread;
    if (pthread_create(&thread, NULL, saved_server_thread, job) == 0) pthread_detach(thread);
    else free_discovery_job(job);
}

static void load_prefs(void);
static void save_prefs(void);

/* ---- SMB shares and NFS exports */

static void start_listing(Place *place);

static int share_slot(const NetSource *source) {
    char id[48];
    net_source_id(source, id, sizeof id);
    for (int i = 0; i < g.share_count; i++)
        if (strcmp(g.shares[i].id, id) == 0) return i;
    int slot = g.share_count < MAX_SHARES ? g.share_count++ : -1;
    /* full: take back a slot of a share the form tried and didn't keep (nothing mounted there) */
    for (int i = 0; slot < 0 && i < g.share_count; i++) {
        bool saved = false;
        for (int j = 0; j < g.net_sources.count && !saved; j++) {
            char saved_id[48];
            net_source_id(&g.net_sources.items[j], saved_id, sizeof saved_id);
            saved = strcmp(saved_id, g.shares[i].id) == 0;
        }
        if (!saved && !g.shares[i].mounted && !g.shares[i].mounting) slot = i;
    }
    if (slot < 0) return -1;
    memset(&g.shares[slot], 0, sizeof g.shares[slot]);
    snprintf(g.shares[slot].id, sizeof g.shares[slot].id, "%s", id);
    return slot;
}

typedef struct {
    int slot;
    unsigned form_serial; /* nonzero: the form's check */
} MountRequest;

static void commit_form_source(void);

/* What a folder's top row offers besides going back and the view. */
typedef enum { HEADER_EDIT, HEADER_HIDE, HEADER_MUSIC, HEADER_ACTION_COUNT, HEADER_VIEW, HEADER_CRUMB } HeaderAction;
static HeaderAction focused_header_action(void);
static void focus_header_action(HeaderAction action);
static void reconnect_saved_share(int slot);

#define PENDING_PLAY_MAX_MS 20000

static void drop_pending_play(void) {
    browser_choice_free(&g.pending.choice);
    memset(&g.pending.choice, 0, sizeof g.pending.choice);
    g.pending.ready = false;
}

static void on_share_mounted(void *context, bool ok, const char *path, const char *error) {
    MountRequest *request = context;
    if (request->slot >= 0 && g.pending.choice.count && g.pending.slot == request->slot) {
        if (ok) {
            g.pending.ready = true;
        } else {
            char message[240];
            snprintf(message, sizeof message, "Couldn't connect to play it: %s", error);
            show_toast(message);
            drop_pending_play();
        }
    }
    if (request->slot >= 0) {
        ShareState *share = &g.shares[request->slot];
        share->mounting = false;
        share->mounted = ok;
        snprintf(share->path, sizeof share->path, "%s", path);
        snprintf(share->error, sizeof share->error, "%s", ok ? "" : error);
        if (ok) images_retry_under(path);
        Place *place = current();
        if (g.depth > 0 && str_eq(place->share_id, share->id) && !place->location) { /* the folder screen waits for it */
            if (ok) {
                place->location = strdup(path);
                start_listing(place);
            } else {
                place->loading = false;
                snprintf(place->error, sizeof place->error, "Couldn't open %s. %s", place->title, error);
                focus_header_action(HEADER_EDIT); /* the address or password may need changing */
            }
        }
    }
    if (request->form_serial && request->form_serial == g.form_serial && source_form_is_open()) {
        if (ok) commit_form_source();
        else source_form_set_status(false, error);
    }
    if (!ok && request->form_serial && !source_form_is_open()) reconnect_saved_share(request->slot);
    free(request);
    g.last_drive_scan_ms = 0; /* the cards' status changed */
    g.dirty = true;
    notify();
}

/* Without root, "mounting" a share is checking that Outplay's own client (vfs.h) can reach it; its
   files are then read at "smb://<id>/...". The check runs on a thread and its answer is handed to the
   UI thread like a mount's. */
typedef struct ShareCheck {
    MountRequest *request;
    NetSource source;
    bool ok;
    char path[160], error[192];
    struct ShareCheck *next;
} ShareCheck;

static ShareCheck *g_checked_shares; /* answered, waiting for the UI thread (under g.lock) */

static void *share_check_thread(void *arg) {
    ShareCheck *check = arg;
    char raw[192] = "";
    check->ok = vfs_check(&check->source, raw, sizeof raw);
    char *root = vfs_root(&check->source);
    snprintf(check->path, sizeof check->path, "%s", root);
    free(root);
    if (!check->ok) share_error_text(raw, check->source.protocol, check->source.host, check->error, sizeof check->error);
    if (!check->ok) LOGI(TAG, "share check: %s (%s)", check->error, raw);
    pthread_mutex_lock(&g.lock);
    check->next = g_checked_shares;
    g_checked_shares = check;
    pthread_mutex_unlock(&g.lock);
    g.dirty = true;
    notify();
    return NULL;
}

static void take_share_checks(void) {
    pthread_mutex_lock(&g.lock);
    ShareCheck *checks = g_checked_shares;
    g_checked_shares = NULL;
    pthread_mutex_unlock(&g.lock);
    while (checks) {
        ShareCheck *next = checks->next;
        on_share_mounted(checks->request, checks->ok, checks->path, checks->error);
        net_source_free(&checks->source);
        free(checks);
        checks = next;
    }
}

static void mount_share(const NetSource *source, unsigned form_serial) {
    int slot = share_slot(source);
    if (slot >= 0) g.shares[slot].mounting = true;
    MountRequest *request = malloc(sizeof *request);
    *request = (MountRequest){slot, form_serial};
    if (!unrooted()) {
        net_share_mount(source, on_share_mounted, request);
        return;
    }
    ShareCheck *check = calloc(1, sizeof *check);
    check->request = request;
    check->source = net_source_copy(source);
    pthread_t thread;
    if (pthread_create(&thread, NULL, share_check_thread, check) == 0) {
        pthread_detach(thread);
    } else {
        net_source_free(&check->source);
        free(check);
        on_share_mounted(request, false, "", "Couldn't start connecting");
    }
}

/* A check from the form that failed leaves the share marked as unreachable (and unmounted, when rooted),
   though the details saved for it may work: given up on, they are used again. */
static void reconnect_saved_share(int slot) {
    if (slot < 0 || g.shares[slot].mounted || g.shares[slot].mounting) return;
    for (int i = 0; i < g.net_sources.count; i++) {
        const NetSource *source = &g.net_sources.items[i];
        if (source->protocol != SOURCE_DLNA && share_slot(source) == slot) {
            mount_share(source, 0);
            return;
        }
    }
}

/* ---- drives seen before: kept in drives.json by name, so an unplugged one still shows */

/* A plugged drive's "last seen" is refreshed this often, not on every rescan: the file is then
   written only when something changed, instead of every few seconds (flash wear). */
#define SEEN_REFRESH_MS (10LL * 60 * 1000)

static void remember_drives(const EntryList *present, EntryList *sources) {
    char *text = file_read(g.drives_path, NULL);
    cJSON *known = text ? cJSON_Parse(text) : NULL;
    if (!cJSON_IsObject(known)) {
        cJSON_Delete(known);
        known = cJSON_CreateObject();
    }
    int64_t now = epoch_ms();
    for (int i = 0; i < present->count; i++) {
        const Entry *drive = &present->items[i];
        if (strcmp(drive->location, LOCAL_TEST_FOLDER) == 0) continue;
        bool same_name_before = false; /* two "New Volume"s: they'd overwrite each other's record every time */
        for (int j = 0; j < i; j++) same_name_before |= strcmp(present->items[j].name, drive->name) == 0;
        if (same_name_before) continue;
        const cJSON *old = cJSON_GetObjectItemCaseSensitive(known, drive->name);
        const cJSON *old_seen = cJSON_GetObjectItemCaseSensitive(old, "seen_ms");
        const cJSON *old_size = cJSON_GetObjectItemCaseSensitive(old, "size");
        if (cJSON_IsNumber(old_seen) && now - (int64_t)old_seen->valuedouble < SEEN_REFRESH_MS && cJSON_IsNumber(old_size) &&
            (int64_t)old_size->valuedouble == drive->size_bytes)
            continue;
        cJSON_DeleteItemFromObjectCaseSensitive(known, drive->name);
        cJSON *record = cJSON_AddObjectToObject(known, drive->name);
        cJSON_AddNumberToObject(record, "seen_ms", (double)now);
        cJSON_AddNumberToObject(record, "size", (double)drive->size_bytes);
    }
    for (cJSON *record = known->child; record;) {
        cJSON *next = record->next;
        const cJSON *seen = cJSON_GetObjectItemCaseSensitive(record, "seen_ms");
        int64_t seen_ms = cJSON_IsNumber(seen) ? (int64_t)seen->valuedouble : 0;
        bool plugged = false;
        for (int i = 0; i < present->count; i++) plugged |= strcmp(present->items[i].name, record->string) == 0;
        if (now - seen_ms > FORGET_DRIVE_MS) {
            cJSON_Delete(cJSON_DetachItemViaPointer(known, record));
        } else if (!plugged) {
            Entry *entry = entry_list_add(sources, ENTRY_DRIVE, record->string, record->string);
            const cJSON *size = cJSON_GetObjectItemCaseSensitive(record, "size");
            entry->size_bytes = cJSON_IsNumber(size) ? (int64_t)size->valuedouble : -1;
            entry->unavailable = true;
            entry->last_seen_ms = seen_ms;
        }
        record = next;
    }
    char *saved = cJSON_PrintUnformatted(known);
    if (saved && !str_eq(saved, text)) file_write_atomic(g.drives_path, saved, strlen(saved));
    free(saved);
    free(text);
    cJSON_Delete(known);
}

/* ---- home content */

static void rebuild_recent(void) {
    entry_list_free(&g.recent);
    ResumeItem recent[RECENT_MAX];
    int count = resume_recent(recent, RECENT_MAX);
    for (int i = 0; i < count; i++) {
        MediaType type = media_type_of(recent[i].title);
        Entry *entry = entry_list_add(&g.recent, type == MEDIA_AUDIO ? ENTRY_AUDIO : ENTRY_VIDEO, recent[i].title, recent[i].location);
        entry->art = xstrdup(recent[i].art);
        struct stat st;
        if (!entry->art && (str_starts(recent[i].location, NET_SHARE_ROOT "/") || vfs_is_remote(recent[i].location)))
            /* no stat on the UI thread: on a share that went away it blocks for tens of seconds */
            entry->art = str_printf("frame:%s|0|0", recent[i].location);
        else if (!entry->art && recent[i].location[0] == '/' && stat(recent[i].location, &st) == 0) /* a still from the file */
            entry->art = str_printf("frame:%s|%lld|%lld", recent[i].location, (long long)st.st_mtime, (long long)st.st_size);
        entry->duration_ms = recent[i].duration_ms;
        entry->resume_ms = recent[i].position_ms;
    }
    resume_items_free(recent, count);
}

#define USB_RETRY_MS 4000
/* An unplugged drive leaves Outplay's bind behind, still looking mounted from inside the jail, so
   only the TV side can tell it's gone: asked this often while a drive is bound. */
#define USB_RECHECK_MS 5000
/* With none bound, for a drive the TV mounted without making its folder in the jail. */
#define USB_IDLE_RECHECK_MS 15000
#define USB_SYNC_ATTEMPTS 3

static void on_usb_synced(void) {
    g.last_drive_scan_ms = 0; /* rescan on the next tick */
    g.usb_synced = true;
    g.dirty = true;
    notify();
}

/* Asks for the jail's drives to be brought in line when the drive folders changed (plugged or
   unplugged) or a drive is still waiting. */
static void sync_usb_if_needed(const EntryList *present) {
    char seen[sizeof g.usb_seen] = "";
    bool waiting = false;
    for (int i = 0; i < present->count; i++) {
        if (strncmp(present->items[i].location, LOCAL_USB_ROOT, strlen(LOCAL_USB_ROOT)) != 0) continue;
        size_t used = strlen(seen);
        snprintf(seen + used, sizeof seen - used, "%s;", present->items[i].location);
        waiting |= present->items[i].waiting;
    }
    bool changed = strcmp(seen, g.usb_seen) != 0;
    if (changed) g.usb_sync_attempts = 0;
    bool retry = waiting && g.usb_sync_attempts < USB_SYNC_ATTEMPTS && mono_ms() - g.last_usb_sync_ms > USB_RETRY_MS;
    bool recheck = mono_ms() - g.last_usb_sync_ms > (seen[0] ? USB_RECHECK_MS : USB_IDLE_RECHECK_MS);
    if ((!changed && !retry && !recheck) || usb_access_busy() || !usb_access_jailed() || unrooted()) return;
    snprintf(g.usb_seen, sizeof g.usb_seen, "%s", seen);
    g.last_usb_sync_ms = mono_ms();
    if (waiting) g.usb_sync_attempts++;
    usb_access_sync(on_usb_synced);
}

/* "sda/sda1" and "sda" from "/tmp/usb/sda/sda1". */
static void drive_keys(const char *location, char *partition, size_t partition_size, char *disk, size_t disk_size) {
    const char *rest = location + strlen(LOCAL_USB_ROOT) + 1;
    snprintf(partition, partition_size, "%s", rest);
    snprintf(disk, disk_size, "%.*s", (int)strcspn(rest, "/"), rest);
}

static int visible_cards(int *out);

/* The card of a source that was at `old`, after the list was rebuilt; -1 when it's gone. A drive's place
   changes when it is plugged in again, so its name counts too. */
static int find_card_of(const Entry *old) {
    int cards[MAX_ITEMS], by_name = -1;
    int count = visible_cards(cards);
    for (int i = 0; i < count; i++) {
        if (cards[i] < 0) continue;
        const Entry *entry = &g.sources.items[cards[i]];
        if (entry->kind != old->kind) continue;
        if (strcmp(entry->location, old->location) == 0) return i;
        if (by_name < 0 && strcmp(entry->name, old->name) == 0) by_name = i;
    }
    return by_name;
}

/* Puts the new source cards in place, with the focus staying on the card it was on: servers and drives
   appear and go at any time. */
static void replace_sources(EntryList *fresh) {
    int cards[MAX_ITEMS];
    int count = visible_cards(cards), focused = g.card_focus < count ? cards[g.card_focus] : THEME_CARD(0);
    EntryList old = g.sources;
    g.sources = *fresh;
    int card = -1;
    if (focused >= 0) card = find_card_of(&old.items[focused]);
    else if (focused == ADD_CARD) card = visible_cards(cards) - 1; /* the last one */
    if (card >= 0) g.card_focus = card;
    entry_list_free(&old);
}

/* Rebuilds the source cards; true when they changed. */
static bool rebuild_sources(void) {
    EntryList fresh = {0}, present = {0};
    local_add_drives(&present, LOCAL_USB_ROOT, "/sys/block", LOCAL_TEST_FOLDER);
    sync_usb_if_needed(&present);
    for (int i = 0; i < present.count; i++) {
        const Entry *drive = &present.items[i];
        char name[128];
        snprintf(name, sizeof name, "%s", drive->name);
        if (strncmp(drive->location, LOCAL_USB_ROOT, strlen(LOCAL_USB_ROOT)) == 0) {
            /* the jail hides /sys and labels: the names come from the TV side */
            char partition[96], disk[32], vendor[64] = "", model[96] = "";
            drive_keys(drive->location, partition, sizeof partition, disk, sizeof disk);
            const char *reported = usb_access_model(disk);
            if (reported) sscanf(reported, "%63[^\t]\t%95[^\n]", vendor, model);
            drive_card_name(usb_access_label(partition), vendor, model, drive->size_bytes, name, sizeof name);
        }
        Entry *entry = entry_list_add(&fresh, ENTRY_DRIVE, name, drive->location);
        entry->size_bytes = drive->size_bytes;
        entry->free_bytes = drive->free_bytes;
        entry->waiting = drive->waiting && usb_access_jailed();
    }
    /* drives are remembered under the names their cards show, once the TV has said what they are
       (before that a drive has a placeholder name, which would later look like a second drive) */
    EntryList named = {0};
    for (int i = 0; i < fresh.count; i++) {
        const Entry *drive = &fresh.items[i];
        if (drive->waiting) continue;
        if (strncmp(drive->location, LOCAL_USB_ROOT, strlen(LOCAL_USB_ROOT)) == 0) {
            char partition[96], disk[32];
            drive_keys(drive->location, partition, sizeof partition, disk, sizeof disk);
            if (!usb_access_label(partition)) continue;
        }
        Entry *copy = entry_list_add(&named, ENTRY_DRIVE, drive->name, drive->location);
        copy->size_bytes = drive->size_bytes;
    }
    remember_drives(&named, &fresh);
    entry_list_free(&named);
    entry_list_free(&present);
    pthread_mutex_lock(&g.lock);
    for (int i = 0; i < g.servers.count; i++) {
        const Entry *server = &g.servers.items[i];
        Entry *entry = entry_list_add(&fresh, ENTRY_SERVER, server->name, server->location);
        entry->control_url = xstrdup(server->control_url);
        entry->unavailable = server->unavailable;
        entry->source_index = server->source_index;
    }
    pthread_mutex_unlock(&g.lock);
    for (int i = 0; i < g.net_sources.count; i++) {
        const NetSource *source = &g.net_sources.items[i];
        if (source->protocol == SOURCE_DLNA) continue;
        char label[160];
        net_source_label(source, label, sizeof label);
        int slot = share_slot(source);
        Entry *entry = entry_list_add(&fresh, ENTRY_SHARE, label, slot >= 0 ? g.shares[slot].id : "");
        entry->source_index = i;
        entry->waiting = slot >= 0 && g.shares[slot].mounting;
        entry->unavailable = slot >= 0 && !g.shares[slot].mounted && g.shares[slot].error[0];
    }
    bool changed = fresh.count != g.sources.count;
    for (int i = 0; !changed && i < fresh.count; i++)
        changed = strcmp(fresh.items[i].location, g.sources.items[i].location) != 0 ||
                  strcmp(fresh.items[i].name, g.sources.items[i].name) != 0 ||
                  fresh.items[i].unavailable != g.sources.items[i].unavailable ||
                  fresh.items[i].waiting != g.sources.items[i].waiting ||
                  fresh.items[i].free_bytes != g.sources.items[i].free_bytes;
    replace_sources(&fresh);
    g.last_drive_scan_ms = mono_ms();
    return changed;
}

static bool is_network(const Entry *entry) { return entry->kind == ENTRY_SERVER || entry->kind == ENTRY_SHARE; }

/* The source cards the rail item shows: indices into g.sources. */
static int visible_cards(int *out) {
    if (g.rail == RAIL_RECENT) return 0;
    int count = 0;
    if (g.rail == RAIL_SETTINGS) {
        for (int i = 0; g.theme_chooser && i < theme_count() && count < MAX_ITEMS; i++) out[count++] = THEME_CARD(i);
        return count;
    }
    for (int i = 0; i < g.sources.count && count < MAX_ITEMS; i++) {
        bool network = is_network(&g.sources.items[i]);
        if (g.rail == RAIL_ALL || (g.rail == RAIL_DRIVES && !network) || (g.rail == RAIL_NETWORK && network)) out[count++] = i;
    }
    if (g.rail == RAIL_NETWORK && count < MAX_ITEMS) out[count++] = ADD_CARD;
    return count;
}

static int visible_recent(void) {
    if (g.choosing_music) return 0; /* files, not folders */
    if (g.rail == RAIL_ALL) return MIN(g.recent.count, RECENT_COLUMNS);
    if (g.rail == RAIL_RECENT) return g.recent.count;
    return 0;
}

static void clamp_home_focus(void) {
    int cards[MAX_ITEMS];
    int card_count = visible_cards(cards), recent_count = visible_recent();
    g.card_focus = card_count ? CLAMP(g.card_focus, 0, card_count - 1) : 0;
    g.recent_focus = recent_count ? CLAMP(g.recent_focus, 0, recent_count - 1) : 0;
    if (g.zone == ZONE_SETTINGS && g.rail != RAIL_SETTINGS) g.zone = ZONE_RAIL;
    if (g.zone == ZONE_CARDS && !card_count) g.zone = recent_count ? ZONE_RECENT : ZONE_RAIL;
    if (g.zone == ZONE_RECENT && !recent_count) g.zone = card_count ? ZONE_CARDS : ZONE_RAIL;
}

/* ---- listings */

static void *listing_thread(void *arg) {
    Listing *job = arg;
    if (job->kind == PLACE_FOLDER)
        job->ok = local_list(job->location, &job->result, job->error, sizeof job->error);
    else
        job->ok = upnp_browse(job->control_url, job->location, &job->result, &job->cancel, job->error, sizeof job->error);
    pthread_mutex_lock(&g.lock);
    if (g.running == job) g.running = NULL;
    Listing *dropped = job;
    if (!g.finished || job->serial > g.finished->serial) { /* the newer one wins: a slow, stale one is dropped */
        dropped = g.finished;
        g.finished = job;
    }
    pthread_mutex_unlock(&g.lock);
    if (dropped) {
        entry_list_free(&dropped->result);
        free(dropped->location), free(dropped->control_url);
        free(dropped);
    }
    g.dirty = true;
    notify();
    return NULL;
}

/* Stops the listing in progress (a big DLNA folder can take dozens of requests). */
static void cancel_listing(void) {
    pthread_mutex_lock(&g.lock);
    if (g.running) g.running->cancel = 1;
    g.running = NULL;
    pthread_mutex_unlock(&g.lock);
}

static void start_listing(Place *place) {
    Listing *job = calloc(1, sizeof *job);
    job->depth = (int)(place - g.stack);
    job->serial = ++g.listing_serial;
    job->kind = place->kind;
    job->location = xstrdup(place->location);
    job->control_url = xstrdup(place->control_url);
    place->loading = true;
    place->error[0] = 0;
    cancel_listing();
    pthread_mutex_lock(&g.lock);
    g.running = job; /* set before the thread starts, which clears it when done */
    pthread_mutex_unlock(&g.lock);
    if (pthread_create(&job->thread, NULL, listing_thread, job) == 0) {
        pthread_detach(job->thread);
    } else {
        place->loading = false;
        pthread_mutex_lock(&g.lock);
        g.running = NULL;
        pthread_mutex_unlock(&g.lock);
        snprintf(place->error, sizeof place->error, "Couldn't start listing");
        free(job->location), free(job->control_url), free(job);
    }
}

static void choose_slideshow_music(void);
static void close_music_chooser(void);

/* Hidden folders are taken out of the list, or marked when Settings shows them. */
static void apply_hidden_folders(Place *place) {
    if (place->kind != PLACE_FOLDER) return;
    for (int i = place->entries.count - 1; i >= 0; i--) {
        Entry *entry = &place->entries.items[i];
        if (entry->kind != ENTRY_FOLDER) continue;
        entry->hidden = hidden_has(entry->location);
        if (entry->hidden && !settings()->show_hidden_folders) entry_list_remove(&place->entries, i);
    }
    if (place->focus >= place->entries.count) place->focus = MAX(0, place->entries.count - 1);
}

static void take_finished_listing(void) {
    pthread_mutex_lock(&g.lock);
    Listing *job = g.finished;
    g.finished = NULL;
    pthread_mutex_unlock(&g.lock);
    if (!job) return;
    if (job->serial == g.listing_serial && job->depth == g.depth) {
        Place *place = current();
        HeaderAction header_action = focused_header_action();
        place->loading = false;
        entry_list_free(&place->entries);
        place->entries = job->result;
        job->result = (EntryList){0};
        fill_resume_points(&place->entries);
        apply_hidden_folders(place);
        place->has_songs = false;
        for (int i = 0; i < place->entries.count && !place->has_songs; i++)
            place->has_songs = place->entries.items[i].kind == ENTRY_AUDIO;
        /* what the folder holds decides which buttons there are: the focus stays on the same one */
        if (place->focus == FOCUS_HEADER && header_action != HEADER_CRUMB) focus_header_action(header_action);
        if (g.choosing_music && place->focus == 0 && place->has_songs) focus_header_action(HEADER_MUSIC);
        for (int i = 0; i < MAX_ITEMS; i++) motion_snap(&place->zoom[i], 1);
        if (!job->ok) snprintf(place->error, sizeof place->error, "Couldn't open this folder (%s)", job->error);
        g.dirty = true;
    }
    entry_list_free(&job->result);
    free(job->location), free(job->control_url);
    free(job);
}

/* ---- navigation */

void browser_init(const char *data_dir, void (*wake)(void)) {
    g.wake = wake;
    pthread_mutex_init(&g.lock, NULL);
    g.sources_path = str_printf("%s/servers.json", data_dir);
    sources_load(g.sources_path, &g.net_sources);
    for (int i = 0; i < g.net_sources.count; i++) vfs_register(&g.net_sources.items[i]); /* their files, without root */
    g.form_index = -1;
    g.drives_path = str_printf("%s/drives.json", data_dir);
    g.prefs_path = str_printf("%s/prefs.json", data_dir);
    load_prefs();
    char *hidden_path = str_printf("%s/hidden.json", data_dir);
    hidden_open(hidden_path);
    free(hidden_path);
    g.stack[0] = (Place){.kind = PLACE_HOME, .title = strdup("Outplay"), .source_index = -1};
    g.rail_hover = g.rail_hover_shown = -1;
    rebuild_recent();
    rebuild_sources();
    g.zone = ZONE_CARDS;
    clamp_home_focus();
    for (int i = 0; i < MAX_ITEMS; i++) motion_snap(&g.card_zoom[i], 1);
    for (int i = 0; i < RECENT_MAX; i++) motion_snap(&g.recent_zoom[i], 1);
    start_discovery();
    g.last_tick_ms = mono_ms();
    g.dirty = true;
}

/* The root probe answered (capabilities.h): shares are mounted up front on a rooted TV, so their
   cards show whether they answer and recent files on them play; elsewhere their cards say why not. */
void browser_capabilities_known(void) {
    for (int i = 0; i < g.net_sources.count; i++) {
        const NetSource *source = &g.net_sources.items[i];
        if (source->protocol == SOURCE_DLNA) continue;
        mount_share(source, 0); /* mounted by the kernel when rooted, reached by Outplay's own client otherwise */
    }
    g.last_drive_scan_ms = 0;
    g.dirty = true;
    notify();
}

void browser_refresh(void) {
    if (g.depth == 0) {
        rebuild_recent();
        clamp_home_focus();
    } else {
        fill_resume_points(&current()->entries);
    }
    g.dirty = true;
}

static void open_share(int source_index) {
    const NetSource *source = &g.net_sources.items[source_index];
    int slot = share_slot(source);
    if (slot < 0) return;
    char label[160];
    net_source_label(source, label, sizeof label);
    Place *place = &g.stack[++g.depth];
    *place = (Place){.kind = PLACE_FOLDER, .title = strdup(label), .share_id = strdup(g.shares[slot].id),
                     .source_index = source_index, .loading = true};
    g.listing_serial++;
    if (g.shares[slot].mounted) {
        place->location = strdup(g.shares[slot].path);
        start_listing(place);
    } else if (!g.shares[slot].mounting) {
        mount_share(source, 0);
    }
    g.dirty = true;
}

static void open_form(int source_index);

static void enter(const Entry *entry) {
    if (g.depth + 1 >= MAX_DEPTH) return;
    if (entry->kind == ENTRY_SHARE) {
        if (entry->source_index >= 0 && entry->source_index < g.net_sources.count) open_share(entry->source_index);
        return;
    }
    if (entry->waiting) {
        show_toast(unrooted() ? "This TV isn't rooted, so Outplay can't open its USB drives"
                   : g.usb_sync_attempts >= USB_SYNC_ATTEMPTS ? "Outplay couldn't open this drive: it needs the Homebrew Channel"
                                                              : "Getting the drive ready…");
        return;
    }
    if (entry->unavailable) {
        char message[160];
        snprintf(message, sizeof message, entry->kind == ENTRY_SERVER ? "%s isn't answering right now" : "Plug in %s to open it",
                 entry->name);
        if (entry->kind == ENTRY_SERVER && entry->source_index >= 0) { /* its address may have changed */
            open_form(entry->source_index);
            source_form_set_status(false, message);
        } else {
            show_toast(message);
        }
        return;
    }
    Place *place = &g.stack[++g.depth];
    bool upnp = entry->kind == ENTRY_SERVER || (entry->kind == ENTRY_FOLDER && entry->control_url);
    *place = (Place){
        .kind = upnp ? PLACE_UPNP : PLACE_FOLDER,
        .title = strdup(entry->name),
        .location = strdup(entry->kind == ENTRY_SERVER ? "0" : entry->location),
        .control_url = xstrdup(entry->control_url),
        .source_index = entry->source_index,
    };
    start_listing(place);
    g.dirty = true;
}

static void go_back(void) {
    cancel_listing();
    place_free(current());
    g.depth--;
    g.listing_serial++; /* drops a listing still running for the place just left */
    if (g.depth == 0) {
        rebuild_recent();
        rebuild_sources();
        clamp_home_focus();
    } else {
        fill_resume_points(&current()->entries);
    }
    g.dirty = true;
}

#define QUEUE_MAX 100

/* The chosen entry and, when it comes from a folder, the playable entries after it. */
static BrowserAction open_entry(const EntryList *list, int index, BrowserChoice *choice) {
    const Entry *entry = &list->items[index];
    if (g.choosing_music && is_file(entry)) {
        if (entry->kind == ENTRY_AUDIO) choose_slideshow_music();
        else show_toast("Open a folder with songs, then choose \"Use this folder\"");
        return BROWSER_NOTHING;
    }
    if (entry->kind == ENTRY_PHOTO) { /* the folder's photos, to flip through from this one */
        choice->items = calloc((size_t)list->count, sizeof *choice->items);
        for (int i = 0; i < list->count; i++) {
            if (list->items[i].kind != ENTRY_PHOTO) continue;
            if (i == index) choice->start = choice->count;
            PlayItem *item = &choice->items[choice->count++];
            item->location = strdup(list->items[i].location);
            item->title = strdup(list->items[i].name);
        }
        return BROWSER_PHOTOS;
    }
    if (entry->kind == ENTRY_DOCUMENT) {
        choice->items = calloc(1, sizeof *choice->items);
        choice->items[0] = (PlayItem){strdup(entry->location), strdup(entry->name), NULL};
        choice->count = 1;
        return BROWSER_DOCUMENT;
    }
    if (!playable(entry)) {
        enter(entry);
        return BROWSER_NOTHING;
    }
    int waiting_slot = -1, waiting_source = -1;
    if (str_starts(entry->location, NET_SHARE_ROOT "/")) {
        const char *id = entry->location + strlen(NET_SHARE_ROOT "/");
        int source_index = -1;
        for (int i = 0; i < g.net_sources.count && source_index < 0; i++) {
            char source_id[48];
            net_source_id(&g.net_sources.items[i], source_id, sizeof source_id);
            if (strncmp(id, source_id, strlen(source_id)) == 0 && id[strlen(source_id)] == '/') source_index = i;
        }
        if (source_index < 0) {
            show_toast("The network source this file was on has been removed");
            return BROWSER_NOTHING;
        }
        const NetSource *source = &g.net_sources.items[source_index];
        int slot = share_slot(source);
        if (slot >= 0 && !g.shares[slot].mounted) waiting_slot = slot, waiting_source = source_index;
    }
    bool folder = list != &g.recent;
    /* a song brings its whole folder (an album: back, forward and shuffle); a video the files after it */
    bool album = folder && entry->kind == ENTRY_AUDIO;
    int limit = album ? list->count : QUEUE_MAX;
    choice->items = calloc((size_t)limit, sizeof *choice->items);
    for (int i = album ? 0 : index; i < list->count && choice->count < limit && (i == index || folder); i++) {
        if (album ? list->items[i].kind != ENTRY_AUDIO : !playable(&list->items[i])) continue;
        if (i == index) choice->start = choice->count;
        PlayItem *item = &choice->items[choice->count++];
        item->location = strdup(list->items[i].location);
        item->title = strdup(list->items[i].name);
        item->art = xstrdup(list->items[i].art);
    }
    if (waiting_slot >= 0) { /* plays once the share is ready (browser_take_pending_play) */
        const NetSource *source = &g.net_sources.items[waiting_source];
        char label[160], message[224];
        net_source_label(source, label, sizeof label);
        if (!g.shares[waiting_slot].mounting) mount_share(source, 0);
        drop_pending_play();
        g.pending.choice = *choice, g.pending.slot = waiting_slot, g.pending.since_ms = mono_ms();
        memset(choice, 0, sizeof *choice);
        snprintf(message, sizeof message, "Connecting to %s… it plays when it's ready", label);
        show_toast(message);
        return BROWSER_NOTHING;
    }
    return BROWSER_PLAY;
}

bool browser_take_pending_play(BrowserChoice *choice) {
    if (!g.pending.choice.count) return false;
    if (!g.pending.ready) {
        if (mono_ms() - g.pending.since_ms > PENDING_PLAY_MAX_MS) {
            show_toast("The network source didn't answer: try again");
            drop_pending_play();
        }
        return false;
    }
    *choice = g.pending.choice;
    memset(&g.pending.choice, 0, sizeof g.pending.choice);
    g.pending.ready = false;
    return true;
}

/* Moves focus in a grid; reports which edge the move ran into instead of moving. */
static void move_in_grid(int *focus, int count, int columns, int dx, int dy, bool *left_edge, bool *top_edge, bool *bottom_edge) {
    int column = *focus % columns, row = *focus / columns, rows = (count + columns - 1) / columns;
    *left_edge = dx < 0 && column == 0;
    *top_edge = dy < 0 && row == 0;
    *bottom_edge = dy > 0 && row == rows - 1;
    if (*left_edge || *top_edge || *bottom_edge) return;
    int next = *focus + dx + dy * columns;
    if (dx > 0 && (column == columns - 1 || next >= count)) return;
    if (dy > 0 && next >= count) next = count - 1;
    *focus = CLAMP(next, 0, count - 1);
}

/* ---- adding, editing and removing network sources */

static void open_form(int source_index) {
    g.form_index = source_index;
    g.form_serial++;
    source_form_open(source_index >= 0 ? &g.net_sources.items[source_index] : NULL);
    g.dirty = true;
}

static void edit_card(int card) {
    if (IS_THEME_CARD(card)) return;
    if (card == ADD_CARD) {
        open_form(-1);
        return;
    }
    const Entry *entry = &g.sources.items[card];
    if (entry->source_index >= 0 && entry->source_index < g.net_sources.count) open_form(entry->source_index);
    else if (entry->kind == ENTRY_SERVER) show_toast("Found on the network: there's nothing to edit");
}

static BrowserAction open_card(int card, BrowserChoice *choice) {
    if (IS_THEME_CARD(card)) {
        theme_use(THEME_OF_CARD(card));
        save_prefs();
        g.dirty = true;
        return BROWSER_NOTHING;
    }
    if (card == ADD_CARD) {
        open_form(-1);
        return BROWSER_NOTHING;
    }
    return open_entry(&g.sources, card, choice);
}

static void save_sources(void) {
    if (!sources_save(g.sources_path, &g.net_sources)) show_toast("Couldn't save the network sources");
}

/* Removes the DLNA cards of a source, and renumbers the ones after it when it was deleted. Under
   g.lock, together with the change to the list, so a server added meanwhile gets the right number. */
static void drop_servers_of(int source_index, bool deleted) {
    EntryList kept = {0};
    for (int i = 0; i < g.servers.count; i++) {
        const Entry *server = &g.servers.items[i];
        if (server->source_index == source_index) continue;
        Entry *copy = entry_list_add(&kept, ENTRY_SERVER, server->name, server->location);
        copy->control_url = xstrdup(server->control_url);
        copy->unavailable = server->unavailable;
        copy->source_index = deleted && server->source_index > source_index ? server->source_index - 1 : server->source_index;
    }
    entry_list_free(&g.servers);
    g.servers = kept;
}

/* Shows the home screen's Network cards with this source's card focused. */
static void focus_source(int source_index) {
    rebuild_sources();
    g.rail = RAIL_NETWORK;
    g.zone = ZONE_CARDS;
    int cards[MAX_ITEMS];
    int count = visible_cards(cards);
    for (int i = 0; i < count; i++)
        if (cards[i] >= 0 && g.sources.items[cards[i]].source_index == source_index) g.card_focus = i;
    clamp_home_focus();
}

/* The form's source checked out: saved, and shown. */
static void commit_form_source(void) {
    NetSource *source = &g.form_candidate;
    int index = g.form_index;
    bool added = index < 0;
    char id[48], other_id[48];
    net_source_id(source, id, sizeof id);
    for (int i = 0; i < g.net_sources.count; i++) {
        net_source_id(&g.net_sources.items[i], other_id, sizeof other_id);
        if (i == index || strcmp(id, other_id) != 0) continue;
        char label[160], message[224];
        net_source_label(&g.net_sources.items[i], label, sizeof label);
        pthread_mutex_lock(&g.lock); /* a DLNA card shows the server's own name */
        for (int j = 0; j < g.servers.count; j++)
            if (g.servers.items[j].source_index == i) snprintf(label, sizeof label, "%s", g.servers.items[j].name);
        pthread_mutex_unlock(&g.lock);
        snprintf(message, sizeof message, "That's already added, as %s", label);
        source_form_set_status(false, message);
        return;
    }
    pthread_mutex_lock(&g.lock);
    if (added) {
        sources_append(&g.net_sources, source);
        index = g.net_sources.count - 1;
    } else {
        sources_replace(&g.net_sources, index, source);
        if (source->protocol == SOURCE_DLNA) drop_servers_of(index, false);
    }
    pthread_mutex_unlock(&g.lock);
    save_sources();
    if (source->protocol == SOURCE_DLNA) describe_saved_server(index);
    char label[160], message[224];
    net_source_label(source, label, sizeof label);
    snprintf(message, sizeof message, added ? "Added %s" : "Saved %s", label);
    show_toast(message);
    net_source_free(&g.form_candidate);
    source_form_close();
    focus_source(index);
}

static void *server_check_thread(void *arg) {
    ServerCheck *check = arg;
    check->ok = upnp_find_server(check->address, &check->location, check->error, sizeof check->error);
    pthread_mutex_lock(&g.lock);
    if (g.checked) free(g.checked->address), free(g.checked->location), free(g.checked);
    g.checked = check;
    pthread_mutex_unlock(&g.lock);
    g.dirty = true;
    notify();
    return NULL;
}

static void take_server_check(void) {
    pthread_mutex_lock(&g.lock);
    ServerCheck *check = g.checked;
    g.checked = NULL;
    pthread_mutex_unlock(&g.lock);
    if (!check) return;
    if (check->form_serial == g.form_serial && source_form_is_open()) {
        if (check->ok) {
            str_set(&g.form_candidate.host, check->location);
            commit_form_source();
        } else {
            char message[224];
            snprintf(message, sizeof message, "Couldn't find a media server: %s", check->error);
            source_form_set_status(false, message);
        }
    }
    free(check->address), free(check->location), free(check);
}

static void check_form_source(void) {
    net_source_free(&g.form_candidate);
    g.form_candidate = source_form_value();
    unsigned serial = ++g.form_serial;
    source_form_set_status(true, NULL);
    if (g.form_candidate.protocol != SOURCE_DLNA) {
        mount_share(&g.form_candidate, serial);
        return;
    }
    ServerCheck *check = calloc(1, sizeof *check);
    check->form_serial = serial;
    check->address = strdup(g.form_candidate.host);
    pthread_t thread;
    if (pthread_create(&thread, NULL, server_check_thread, check) == 0) {
        pthread_detach(thread);
    } else {
        free(check->address), free(check);
        source_form_set_status(false, "Couldn't start looking for the server");
    }
}

static void remove_form_source(void) {
    int index = g.form_index;
    if (index < 0 || index >= g.net_sources.count) return;
    char label[160], message[224];
    net_source_label(&g.net_sources.items[index], label, sizeof label);
    pthread_mutex_lock(&g.lock);
    sources_remove(&g.net_sources, index);
    drop_servers_of(index, true);
    pthread_mutex_unlock(&g.lock);
    save_sources();
    snprintf(message, sizeof message, "Removed %s", label);
    show_toast(message);
    source_form_close();
    focus_source(-2);
}

static void form_action(FormAction action) {
    switch (action) {
    case FORM_SUBMIT: check_form_source(); break;
    case FORM_REMOVE: remove_form_source(); break;
    case FORM_CANCEL:
        g.form_serial++; /* a check still running is ignored */
        net_source_free(&g.form_candidate);
        source_form_close();
        if (g.form_index >= 0 && g.form_index < g.net_sources.count && g.net_sources.items[g.form_index].protocol != SOURCE_DLNA)
            reconnect_saved_share(share_slot(&g.net_sources.items[g.form_index]));
        break;
    case FORM_NOTHING: break;
    }
    g.dirty = true;
}

static void form_key(const KeyPress *kp) { form_action(source_form_key(kp)); }

/* Settings → Theme: the theme cards, the one in use focused. */
static void open_theme_chooser(void) {
    g.theme_chooser = true;
    g.zone = ZONE_CARDS;
    g.card_focus = theme_index();
}

static void close_theme_chooser(void) {
    g.theme_chooser = false;
    g.zone = ZONE_SETTINGS;
    settings_pages_focus_appearance();
}

/* The browser itself is the chooser: the sources, then folders with "Use this folder" at the top. The
   rail makes way for a panel saying so (ZONE_RAIL is then its Cancel button), or it would pass for
   the home screen. */
static void open_music_chooser(void) {
    g.choosing_music = true;
    g.rail = RAIL_ALL, g.zone = ZONE_CARDS, g.card_focus = 0;
}

/* Back on Settings' row, which kept its place. */
static void close_music_chooser(void) {
    while (g.depth > 0) go_back();
    g.choosing_music = false;
    g.rail = RAIL_SETTINGS, g.zone = ZONE_SETTINGS;
}

static void follow_settings_action(SettingsAction action) {
    if (action == SETTINGS_LEAVE) g.zone = ZONE_RAIL;
    if (action == SETTINGS_OPEN_THEMES) open_theme_chooser();
    if (action == SETTINGS_CHOOSE_MUSIC) open_music_chooser();
}

static void rail_section_changed(void) {
    g.card_focus = 0, g.recent_focus = 0, g.theme_chooser = false;
    if (g.rail == RAIL_SETTINGS) settings_pages_reset();
}

static BrowserAction home_key(const KeyPress *kp, BrowserChoice *choice) {
    g.rail_hover = -1; /* the remote took over from the pointer */
    int cards[MAX_ITEMS];
    int card_count = visible_cards(cards), recent_count = visible_recent();
    int dx = kp->key == K_LEFT ? -1 : kp->key == K_RIGHT ? 1 : 0;
    int dy = kp->key == K_UP ? -1 : kp->key == K_DOWN ? 1 : 0;
    bool left_edge = false, top_edge = false, bottom_edge = false;
    g.dirty = true;
    if (kp->key == K_BACK || kp->key == K_EXIT) {
        if (kp->repeat) return BROWSER_NOTHING;
        if (g.choosing_music && kp->key == K_BACK) {
            close_music_chooser();
            return BROWSER_NOTHING;
        }
        if (g.zone == ZONE_CARDS && g.theme_chooser && kp->key == K_BACK) { /* the theme cards go back to the menu */
            close_theme_chooser();
            return BROWSER_NOTHING;
        }
        if (g.zone == ZONE_SETTINGS && kp->key == K_BACK) { /* a page goes back to the menu, the menu to the rail */
            if (settings_pages_key(kp) == SETTINGS_LEAVE) g.zone = ZONE_RAIL;
            return BROWSER_NOTHING;
        }
        if (g.zone != ZONE_RAIL && kp->key == K_BACK) { /* Back first returns to the rail, then quits */
            g.zone = ZONE_RAIL;
            return BROWSER_NOTHING;
        }
        return BROWSER_QUIT;
    }
    switch (g.zone) {
    case ZONE_RAIL:
        if (g.choosing_music) {
            if (kp->key == K_OK && !kp->repeat) close_music_chooser();
            else if (dx > 0 && card_count) g.zone = ZONE_CARDS;
            break;
        }
        if (dy) {
            g.rail = (RailItem)CLAMP((int)g.rail + dy, 0, RAIL_COUNT - 1);
            rail_section_changed();
        }
        if ((dx > 0 || kp->key == K_OK) && g.rail == RAIL_SETTINGS && !g.theme_chooser) g.zone = ZONE_SETTINGS;
        else if ((dx > 0 || kp->key == K_OK) && (card_count || recent_count)) g.zone = card_count ? ZONE_CARDS : ZONE_RECENT;
        break;
    case ZONE_SETTINGS:
        follow_settings_action(settings_pages_key(kp));
        break;
    case ZONE_CARDS:
        if (kp->key == K_OK && !kp->repeat && choice) return open_card(cards[g.card_focus], choice);
        if ((kp->key == K_RED || kp->key == K_INFO) && !kp->repeat && card_count) edit_card(cards[g.card_focus]);
        move_in_grid(&g.card_focus, card_count, CARD_COLUMNS, dx, dy, &left_edge, &top_edge, &bottom_edge);
        if (left_edge) g.zone = ZONE_RAIL;
        if (bottom_edge && recent_count) g.zone = ZONE_RECENT, g.recent_focus = MIN(g.card_focus % CARD_COLUMNS, recent_count - 1);
        break;
    case ZONE_RECENT:
        if (kp->key == K_OK && !kp->repeat && choice) return open_entry(&g.recent, g.recent_focus, choice);
        move_in_grid(&g.recent_focus, recent_count, RECENT_COLUMNS, dx, dy, &left_edge, &top_edge, &bottom_edge);
        if (left_edge) g.zone = ZONE_RAIL;
        if (top_edge && card_count) {
            g.zone = ZONE_CARDS;
            int last_row_start = (card_count - 1) / CARD_COLUMNS * CARD_COLUMNS;
            g.card_focus = MIN(last_row_start + g.recent_focus, card_count - 1);
        }
        break;
    }
    clamp_home_focus();
    return BROWSER_NOTHING;
}

/* Beside the panel of the music chooser there is room for fewer. */
static int view_columns(void) {
    if (g.view == VIEW_LIST) return 1;
    if (g.choosing_music) return g.view == VIEW_COMPACT ? 4 : 3;
    return g.view == VIEW_COMPACT ? 6 : 4;
}
/* Where a folder's header and items start. */
static float grid_left(void) { return g.choosing_music ? MAIN_X : GRID_X; }
/* The chooser's Cancel button has the focus, on the sources or in a folder. */
static bool cancel_focused(void) { return g.choosing_music && g.zone == ZONE_RAIL; }

static void change_view(int step);

/* The path shows the current folder and up to two above it. */
static int first_crumb(void) { return MAX(1, g.depth - 2); }
/* The crumbs above the current folder are header items 1..n (0, the back button, when there are none);
   the folder's actions and then the view button come after them. */
static int last_crumb_item(void) { return g.depth - first_crumb(); }

static bool is_slideshow_music(const Place *place) {
    const Settings *prefs = settings();
    if (!prefs->slideshow_music_on || !place->location) return false;
    if (strcmp(prefs->slideshow_music_server, place->control_url ? place->control_url : "") != 0) return false;
    char *key = folder_id(place->location);
    bool same = strcmp(prefs->slideshow_music, key) == 0;
    free(key);
    return same;
}

static int header_actions(const Place *place, HeaderAction *out) {
    int count = 0;
    if (!g.choosing_music && place->source_index >= 0) out[count++] = HEADER_EDIT;
    if (!g.choosing_music && place->kind == PLACE_FOLDER && g.depth > 1 && place->location) out[count++] = HEADER_HIDE;
    /* While choosing, any folder: its songs can be in the folders below. Not a media server's top,
       where finding the music would mean going through every film first. */
    bool server_top = place->kind == PLACE_UPNP && g.depth == 1;
    if (place->has_songs || (g.choosing_music && place->entries.count && !server_top)) out[count++] = HEADER_MUSIC;
    return count;
}

static int header_view_item(void) {
    HeaderAction actions[HEADER_ACTION_COUNT];
    return last_crumb_item() + 1 + header_actions(current(), actions);
}

static HeaderAction focused_header_action(void) {
    HeaderAction actions[HEADER_ACTION_COUNT];
    int count = header_actions(current(), actions), index = g.header_item - last_crumb_item() - 1;
    return index < 0 ? HEADER_CRUMB : index < count ? actions[index] : HEADER_VIEW;
}

/* The view button when the folder doesn't have that one. */
static void focus_header_action(HeaderAction action) {
    HeaderAction actions[HEADER_ACTION_COUNT];
    int count = header_actions(current(), actions);
    current()->focus = FOCUS_HEADER;
    g.header_item = header_view_item();
    for (int i = 0; i < count; i++)
        if (actions[i] == action) g.header_item = last_crumb_item() + 1 + i;
}

static const char *header_action_label(const Place *place, HeaderAction action) {
    switch (action) {
    case HEADER_EDIT: return "Edit";
    case HEADER_HIDE: return hidden_has(place->location) ? "Unhide" : "Hide";
    default: return g.choosing_music ? "Use this folder" : "Slideshow music";
    }
}

static Icon header_action_icon(const Place *place, HeaderAction action) {
    switch (action) {
    case HEADER_EDIT: return ICON_SETTINGS;
    case HEADER_HIDE: return ICON_FOLDER;
    default: return g.choosing_music || is_slideshow_music(place) ? ICON_CHECK : ICON_MUSIC;
    }
}

static void focus_source(int source_index);

/* The form opens over the network sources, where its result shows. */
static void edit_current_source(void) {
    int source_index = current()->source_index;
    while (g.depth > 0) go_back();
    focus_source(source_index);
    open_form(source_index);
}

static void toggle_hidden_folder(void) {
    Place *place = current();
    bool hide = !hidden_has(place->location);
    char message[240];
    snprintf(message, sizeof message, hide ? "%s is hidden. Settings, Photos and folders shows it again" : "%s is no longer hidden",
             place->title);
    hidden_set(place->location, hide);
    if (hide) go_back();
    apply_hidden_folders(hide ? current() : &g.stack[g.depth - 1]);
    show_toast(message);
}

/* The folder open now, for slideshows. */
static void choose_slideshow_music(void) {
    const Place *place = current();
    Settings *prefs = settings();
    char message[240];
    char *key = folder_id(place->location);
    const char *server = place->control_url ? place->control_url : "";
    bool fits = strlen(key) < sizeof prefs->slideshow_music && strlen(server) < sizeof prefs->slideshow_music_server;
    if (fits) {
        prefs->slideshow_music_on = true;
        snprintf(prefs->slideshow_music, sizeof prefs->slideshow_music, "%s", key);
        snprintf(prefs->slideshow_music_server, sizeof prefs->slideshow_music_server, "%s", server);
        snprintf(prefs->slideshow_music_name, sizeof prefs->slideshow_music_name, "%s", place->title);
        settings_save();
    }
    free(key);
    snprintf(message, sizeof message, fits ? "Photo slideshows now play the songs in %s" : "%s is too deep to use for slideshows",
             place->title);
    show_toast(message);
    if (fits && g.choosing_music) close_music_chooser();
}

static void toggle_slideshow_music(void) {
    if (g.choosing_music || !is_slideshow_music(current())) {
        choose_slideshow_music();
        return;
    }
    settings()->slideshow_music_on = false;
    settings_save();
    show_toast("Slideshows play without music");
}

static void activate_header_item(int item) {
    if (item == header_view_item()) {
        change_view(1);
        return;
    }
    if (item > last_crumb_item()) {
        HeaderAction actions[HEADER_ACTION_COUNT];
        header_actions(current(), actions);
        switch (actions[item - last_crumb_item() - 1]) {
        case HEADER_EDIT: edit_current_source(); break;
        case HEADER_HIDE: toggle_hidden_folder(); break;
        default: toggle_slideshow_music(); break;
        }
        return;
    }
    int target = item == 0 ? g.depth - 1 : first_crumb() + item - 1;
    while (g.depth > target) go_back();
}

static void save_prefs(void) {
    Settings *prefs = settings();
    snprintf(prefs->view, sizeof prefs->view, "%s", VIEW_KEYS[g.view]);
    snprintf(prefs->theme, sizeof prefs->theme, "%s", g_theme->id);
    settings_save();
}

static void load_prefs(void) {
    settings_load(g.prefs_path);
    const Settings *prefs = settings();
    for (int i = 0; i < VIEW_COUNT; i++)
        if (strcmp(prefs->view, VIEW_KEYS[i]) == 0) g.view = (FolderView)i;
    if (prefs->theme[0]) theme_use_id(prefs->theme);
}

static void change_view(int step) {
    g.view = (FolderView)((g.view + step + VIEW_COUNT) % VIEW_COUNT);
    save_prefs();
    for (int i = 0; i <= g.depth; i++) motion_snap(&g.stack[i].scroll_y, 0);
    g.dirty = true;
}

static BrowserAction folder_key(const KeyPress *kp, BrowserChoice *choice) {
    Place *place = current();
    int count = place->entries.count, columns = view_columns();
    bool left_edge, top_edge, bottom_edge;
    g.dirty = true;
    if (kp->key == K_GREEN && !kp->repeat) {
        change_view(1);
        return BROWSER_NOTHING;
    }
    if (cancel_focused()) {
        if (kp->key == K_OK && !kp->repeat) close_music_chooser();
        else if (kp->key == K_BACK && !kp->repeat) g.zone = ZONE_CARDS, go_back();
        else if (kp->key == K_RIGHT) g.zone = ZONE_CARDS;
        else if (kp->key == K_EXIT) return BROWSER_QUIT;
        return BROWSER_NOTHING;
    }
    if (place->focus == FOCUS_HEADER) {
        int last = header_view_item();
        g.header_item = CLAMP(g.header_item, 0, last);
        switch (kp->key) {
        case K_OK:
            if (!kp->repeat) activate_header_item(g.header_item);
            return BROWSER_NOTHING;
        case K_LEFT:
            if (g.header_item == 0 && g.choosing_music) g.zone = ZONE_RAIL;
            g.header_item = MAX(0, g.header_item - 1);
            return BROWSER_NOTHING;
        case K_RIGHT: g.header_item = MIN(last, g.header_item + 1); return BROWSER_NOTHING;
        case K_DOWN:
            if (count) place->focus = 0;
            return BROWSER_NOTHING;
        case K_UP: return BROWSER_NOTHING;
        default: break;
        }
    }
    switch (kp->key) {
    case K_UP:
    case K_DOWN:
    case K_LEFT:
    case K_RIGHT:
        if (!count && kp->key == K_LEFT && g.choosing_music) {
            g.zone = ZONE_RAIL;
        } else if (!count && kp->key == K_UP) { /* an empty folder, or one that didn't open: only its top row is left */
            place->focus = FOCUS_HEADER;
            g.header_item = last_crumb_item() + 1;
        } else if (count && place->focus >= 0) {
            move_in_grid(&place->focus, count, columns, kp->key == K_LEFT ? -1 : kp->key == K_RIGHT ? 1 : 0,
                         kp->key == K_UP ? -1 : kp->key == K_DOWN ? 1 : 0, &left_edge, &top_edge, &bottom_edge);
            if (left_edge && g.choosing_music) g.zone = ZONE_RAIL;
            if (top_edge) { /* up into the header, on the side the focus was on */
                bool right_side = columns > 1 && place->focus % columns >= columns / 2;
                place->focus = FOCUS_HEADER;
                g.header_item = right_side ? header_view_item() : last_crumb_item();
                if (g.choosing_music) focus_header_action(HEADER_MUSIC);
            }
        }
        break;
    case K_CH_UP: place->focus = MAX(0, place->focus - 2 * columns); break;
    case K_CH_DOWN: place->focus = count ? MIN(count - 1, MAX(0, place->focus) + 2 * columns) : 0; break;
    case K_OK:
        if (!kp->repeat && place->focus >= 0 && place->focus < count) return open_entry(&place->entries, place->focus, choice);
        break;
    case K_BACK:
        if (!kp->repeat) go_back();
        break;
    case K_EXIT: return BROWSER_QUIT;
    default: break;
    }
    return BROWSER_NOTHING;
}

/* The viewer moved on: the file waiting for its share is forgotten. */
static void forget_waiting_file(void) {
    if (!g.pending.choice.count) return;
    drop_pending_play();
    g.toast_until_ms = 0;
    g.dirty = true;
}

BrowserAction browser_key(const KeyPress *kp, BrowserChoice *choice) {
    if (!kp->repeat) forget_waiting_file();
    if (source_form_is_open()) {
        form_key(kp);
        return BROWSER_NOTHING;
    }
    return g.depth == 0 ? home_key(kp, choice) : folder_key(kp, choice);
}

void browser_text(const char *text) {
    source_form_text(text);
    g.dirty = true;
}

/* ---- layout shared by drawing and pointer hit tests */

static float main_w(void) { return UI_W - MAIN_X - MAIN_R; }
static float card_w(void) { return (main_w() - (CARD_COLUMNS - 1) * CARD_GAP) / CARD_COLUMNS; }
static float recent_w(void) { return (main_w() - (RECENT_COLUMNS - 1) * CARD_GAP) / RECENT_COLUMNS; }
static float rail_item_y(int index) { return 180 + index * 86.0f; }

/* Top of the recent section in home content coordinates (before scrolling). */
static float recent_section_y(int card_count) {
    int rows = (card_count + CARD_COLUMNS - 1) / CARD_COLUMNS;
    return MAIN_TOP + (rows ? rows * (CARD_H + CARD_GAP) - CARD_GAP + SECTION_GAP : 0);
}

static float recent_top(int card_count) { return recent_section_y(card_count) + (card_count ? 56 : 0); }

static float grid_gap(void) { return g.view == VIEW_LIST ? 12.0f : g.view == VIEW_COMPACT ? 22.0f : 30.0f; }
static float item_w(void) { return (UI_W - grid_left() - GRID_X - (view_columns() - 1) * grid_gap()) / view_columns(); }
static float item_pad(void) { return g.view == VIEW_COMPACT ? 10.0f : ITEM_PAD; }
#define LIST_FRAME_W 144.0f
static float item_frame_h(void) { return g.view == VIEW_LIST ? LIST_FRAME_W * 9 / 16 : (item_w() - 2 * item_pad()) * 9 / 16; }
static float item_h(void) {
    if (g.view == VIEW_LIST) return item_frame_h() + 2 * 12;
    if (g.view == VIEW_COMPACT) return item_pad() + item_frame_h() + 10 + 28 + 26 + item_pad();
    return ITEM_PAD + item_frame_h() + 12 + 34 + 30 + ITEM_PAD;
}
static float item_zoom(void) { return g.view == VIEW_LIST ? 1.012f : FOCUS_ZOOM; } /* wide rows grow less */

#define CRUMB_PAD 22.0f

#define HEADER_BUTTON_GAP 12.0f

/* The header's view button, left of the item count. */
static void view_button_rect(const Place *place, float *x, float *w) {
    float count_w = 0;
    if (place->entries.count) {
        char count[32];
        snprintf(count, sizeof count, place->entries.count == 1 ? "1 item" : "%d items", place->entries.count);
        count_w = text_width(FONT_BOLD, 24, count) + 44 + 14;
    }
    *w = text_width(FONT_BOLD, 24, VIEW_NAMES[g.view]) + 116;
    *x = UI_W - GRID_X - count_w - *w;
}

/* The folder's actions, left of the view button. Returns the left end of them all. */
static float header_action_rects(const Place *place, const HeaderAction *actions, int count, float *x, float *w) {
    float left, view_w;
    view_button_rect(place, &left, &view_w);
    for (int i = count - 1; i >= 0; i--) {
        w[i] = text_width(FONT_BOLD, 24, header_action_label(place, actions[i])) + 92;
        left -= w[i] + HEADER_BUTTON_GAP;
        x[i] = left;
    }
    return left;
}

/* A crumb's pill as wide as its text wants: a little more than measured, or rounding would cut it. */
static float crumb_natural_w(int depth) {
    return MIN(460.0f, text_width(FONT_BOLD, 26, g.stack[depth].title) + 2 * CRUMB_PAD + 8);
}

/* Narrower when the path would run under the buttons at the right. */
static float crumb_w(int depth) {
    HeaderAction actions[HEADER_ACTION_COUNT];
    float x[HEADER_ACTION_COUNT], w[HEADER_ACTION_COUNT], total = 0;
    int crumbs = g.depth - first_crumb() + 1;
    float room = header_action_rects(current(), actions, header_actions(current(), actions), x, w) - (grid_left() + 90) - 10 * crumbs;
    for (int i = first_crumb(); i <= g.depth; i++) total += crumb_natural_w(i);
    return total > room ? MIN(crumb_natural_w(depth), room / crumbs) : crumb_natural_w(depth);
}

static float crumb_x(int depth) {
    float x = grid_left() + 90;
    for (int i = first_crumb(); i < depth; i++) x += crumb_w(i) + 10;
    return x;
}

BrowserAction browser_pointer(float x, float y, bool click, BrowserChoice *choice) {
    if (click) forget_waiting_file();
    if (source_form_is_open()) {
        form_action(source_form_pointer(x, y, click));
        return BROWSER_NOTHING;
    }
    if (x < RAIL_W && g.choosing_music) {
        bool on_cancel = x >= PANEL_X && x <= PANEL_X + CANCEL_W && y >= CANCEL_Y && y <= CANCEL_Y + CANCEL_H;
        if (on_cancel && g.zone != ZONE_RAIL) g.zone = ZONE_RAIL, g.dirty = true;
        if (on_cancel && click) close_music_chooser();
        return BROWSER_NOTHING;
    }
    if (g.depth == 0) {
        if (x < RAIL_W) {
            int hovered = -1;
            for (int i = 0; i < RAIL_COUNT; i++) {
                float top = rail_item_y(i);
                if (y >= top && y <= top + 72) hovered = i;
            }
            if (hovered != g.rail_hover) g.rail_hover = hovered, g.dirty = true;
            if (click && hovered >= 0) {
                bool other_section = g.rail != (RailItem)hovered;
                g.rail = (RailItem)hovered;
                if (other_section) rail_section_changed();
                g.zone = ZONE_RAIL, g.dirty = true;
                clamp_home_focus();
            }
            return BROWSER_NOTHING;
        }
        if (g.rail_hover >= 0) g.rail_hover = -1, g.dirty = true;
        if (g.rail == RAIL_SETTINGS && g.theme_chooser && settings_pages_title_root_at(x, y)) {
            if (click) { /* "Settings" in the title: back to the menu */
                g.theme_chooser = false, g.zone = ZONE_SETTINGS;
                settings_pages_reset();
            }
            g.dirty = true;
            return BROWSER_NOTHING;
        }
        if (g.rail == RAIL_SETTINGS && !g.theme_chooser) {
            SettingsAction action = settings_pages_pointer(x, y, click);
            if (action != SETTINGS_OUTSIDE) g.zone = ZONE_SETTINGS;
            follow_settings_action(action);
            g.dirty = true;
            return BROWSER_NOTHING;
        }
        int cards[MAX_ITEMS];
        int card_count = visible_cards(cards);
        float scroll = g.home_scroll.value;
        for (int i = 0; i < card_count; i++) {
            float cx = MAIN_X + (i % CARD_COLUMNS) * (card_w() + CARD_GAP);
            float cy = MAIN_TOP + (i / CARD_COLUMNS) * (CARD_H + CARD_GAP) - scroll;
            if (x < cx || x > cx + card_w() || y < cy || y > cy + CARD_H) continue;
            if (g.zone != ZONE_CARDS || g.card_focus != i) g.zone = ZONE_CARDS, g.card_focus = i, g.dirty = true;
            return click ? open_card(cards[i], choice) : BROWSER_NOTHING;
        }
        float top = recent_top(card_count) - scroll;
        for (int i = 0; i < visible_recent(); i++) {
            float rx = MAIN_X + (i % RECENT_COLUMNS) * (recent_w() + CARD_GAP);
            float ry = top + (i / RECENT_COLUMNS) * (RECENT_H + CARD_GAP);
            if (x < rx || x > rx + recent_w() || y < ry || y > ry + RECENT_H) continue;
            if (g.zone != ZONE_RECENT || g.recent_focus != i) g.zone = ZONE_RECENT, g.recent_focus = i, g.dirty = true;
            return click ? open_entry(&g.recent, i, choice) : BROWSER_NOTHING;
        }
        return BROWSER_NOTHING;
    }
    Place *place = current();
    if (y >= 56 && y <= 128) { /* the header row */
        float view_x, view_w;
        view_button_rect(place, &view_x, &view_w);
        int item = -1;
        if (x >= grid_left() && x <= grid_left() + 72) item = 0;
        for (int depth = first_crumb(); depth < g.depth; depth++)
            if (x >= crumb_x(depth) && x <= crumb_x(depth) + crumb_w(depth)) item = depth - first_crumb() + 1;
        if (x >= view_x && x <= view_x + view_w) item = header_view_item();
        HeaderAction actions[HEADER_ACTION_COUNT];
        float action_x[HEADER_ACTION_COUNT], action_w[HEADER_ACTION_COUNT];
        int action_count = header_actions(place, actions);
        header_action_rects(place, actions, action_count, action_x, action_w);
        for (int i = 0; i < action_count; i++)
            if (x >= action_x[i] && x <= action_x[i] + action_w[i]) item = last_crumb_item() + 1 + i;
        if (item >= 0) {
            if (cancel_focused()) g.zone = ZONE_CARDS, g.dirty = true;
            if (place->focus != FOCUS_HEADER || g.header_item != item) place->focus = FOCUS_HEADER, g.header_item = item, g.dirty = true;
            if (click) activate_header_item(item);
        }
        return BROWSER_NOTHING;
    }
    if (y < GRID_TOP - 20) return BROWSER_NOTHING;
    int column = (int)((x - grid_left()) / (item_w() + grid_gap()));
    int row = (int)((y - GRID_TOP + place->scroll_y.value) / (item_h() + grid_gap()));
    int index = row * view_columns() + column;
    if (x < grid_left() || column >= view_columns() || index < 0 || index >= place->entries.count) return BROWSER_NOTHING;
    if (cancel_focused()) g.zone = ZONE_CARDS, g.dirty = true;
    if (index != place->focus) place->focus = index, g.dirty = true;
    return click ? open_entry(&place->entries, index, choice) : BROWSER_NOTHING;
}

/* The Magic Remote wheel: up/down through rows. */
void browser_wheel(int steps) {
    if (source_form_is_open()) return;
    if (g.depth == 0) {
        KeyPress kp = {.key = steps > 0 ? K_UP : K_DOWN};
        for (int i = 0; i < abs(steps); i++) home_key(&kp, NULL);
        return;
    }
    Place *place = current();
    int count = place->entries.count;
    place->focus = count ? CLAMP(MAX(0, place->focus) - steps * view_columns(), 0, count - 1) : 0;
    g.dirty = true;
}

/* ---- animation */

static bool animate(float dt) {
    bool moving = false;
    if (g.depth == 0) {
        int cards[MAX_ITEMS];
        int card_count = visible_cards(cards), recent_count = visible_recent();
        for (int i = 0; i < card_count; i++) {
            motion_to(&g.card_zoom[i], g.zone == ZONE_CARDS && i == g.card_focus ? FOCUS_ZOOM : 1);
            moving |= motion_step(&g.card_zoom[i], dt, MOTION_SNAPPY);
        }
        for (int i = 0; i < MIN(recent_count, RECENT_MAX); i++) {
            motion_to(&g.recent_zoom[i], g.zone == ZONE_RECENT && i == g.recent_focus ? FOCUS_ZOOM : 1);
            moving |= motion_step(&g.recent_zoom[i], dt, MOTION_SNAPPY);
        }
        motion_snap(&g.rail_highlight, rail_item_y(g.rail)); /* jumps: a sliding highlight felt slow */
        bool hover = g.rail_hover >= 0 && g.rail_hover != (int)g.rail;
        if (hover) g.rail_hover_shown = g.rail_hover; /* kept while it fades out */
        motion_snap(&g.rail_hover_glow, hover ? 1 : 0);
        /* keep the focused row on screen */
        float focus_top = g.zone == ZONE_RECENT ? recent_top(card_count) + (g.recent_focus / RECENT_COLUMNS) * (RECENT_H + CARD_GAP)
                                                : MAIN_TOP + (g.card_focus / CARD_COLUMNS) * (CARD_H + CARD_GAP);
        float focus_bottom = focus_top + (g.zone == ZONE_RECENT ? RECENT_H : CARD_H);
        float scroll = g.home_scroll.target;
        if (g.zone == ZONE_RAIL) scroll = 0;
        else if (focus_bottom - scroll > UI_H - 60) scroll = focus_bottom - (UI_H - 60);
        else if (focus_top - scroll < MAIN_TOP) scroll = focus_top - MAIN_TOP;
        if (!app_pointing()) motion_to(&g.home_scroll, MAX(0, scroll));
        moving |= motion_step(&g.home_scroll, dt, MOTION_SMOOTH);
    } else {
        Place *place = current();
        float stride = item_h() + grid_gap();
        int columns = view_columns(), row = MAX(0, place->focus) / columns;
        float scroll = place->scroll_y.target;
        float visible = UI_H - GRID_TOP - 40;
        if ((row + 1) * stride - scroll > visible) scroll = (row + 1) * stride - visible;
        if (row * stride < scroll) scroll = row * stride;
        if (!app_pointing()) motion_to(&place->scroll_y, MAX(0, scroll));
        moving |= motion_step(&place->scroll_y, dt, MOTION_SMOOTH);
        int visible_rows = (int)(visible / stride) + 3;
        int first = MAX(0, (row - visible_rows) * columns), last = MIN(place->entries.count, (row + visible_rows) * columns);
        for (int i = first; i < last; i++) {
            Motion *zoom = &place->zoom[i % MAX_ITEMS];
            motion_to(zoom, i == place->focus && !cancel_focused() ? item_zoom() : 1);
            moving |= motion_step(zoom, dt, MOTION_SNAPPY);
        }
        if (place->loading) {
            g.spinner_phase = fmodf(g.spinner_phase + dt * 1.1f, 1.0f);
            moving = true;
        }
    }
    if (g.discovery_running && g.depth == 0) {
        g.spinner_phase = fmodf(g.spinner_phase + dt * 1.1f, 1.0f);
        moving = true;
    }
    moving |= source_form_animate(dt);
    if (g.toast_until_ms && mono_ms() > g.toast_until_ms) g.toast_until_ms = 0, moving = true;
    return moving;
}

/* In a folder on a USB drive: keeps asking the TV whether the drive is still there, and goes back
   to the home screen when it was unplugged. */
static void check_usb_folder(void) {
    const char *location = current()->location;
    if (g.depth == 0 || !location || !str_starts(location, LOCAL_USB_ROOT "/") || !usb_access_jailed()) return;
    if (!g.usb_synced) {
        if (!usb_access_busy() && mono_ms() - g.last_usb_sync_ms > USB_RECHECK_MS) {
            g.last_usb_sync_ms = mono_ms();
            usb_access_sync(on_usb_synced);
        }
        return;
    }
    g.usb_synced = false;
    EntryList present = {0};
    local_add_drives(&present, LOCAL_USB_ROOT, "/sys/block", NULL);
    bool plugged = false;
    for (int i = 0; i < present.count; i++) {
        const char *root = present.items[i].location;
        size_t length = strlen(root);
        plugged |= !present.items[i].waiting && strncmp(location, root, length) == 0 && (location[length] == '/' || !location[length]);
    }
    entry_list_free(&present);
    if (plugged) return;
    while (g.depth > 0) go_back();
    show_toast("The USB drive was unplugged");
}

int browser_tick(void) {
    take_finished_listing();
    take_share_checks();
    take_server_check();
    check_usb_folder();
    if (g.depth == 0 && mono_ms() - g.last_drive_scan_ms > DRIVE_RESCAN_MS) {
        if (rebuild_sources()) g.dirty = true;
        clamp_home_focus();
    }
    char clock[8];
    time_t now = time(NULL);
    strftime(clock, sizeof clock, "%H:%M", localtime(&now));
    if (strcmp(clock, g.clock) != 0) snprintf(g.clock, sizeof g.clock, "%s", clock), g.dirty = true;
    int64_t tick = mono_ms();
    float dt = MIN(0.05f, (tick - g.last_tick_ms) / 1000.0f);
    g.last_tick_ms = tick;
    if (animate(dt)) {
        g.dirty = true;
        return 0; /* next frame */
    }
    return g.depth == 0 ? 500 : 250;
}

bool browser_needs_redraw(void) { return g.dirty; }
void browser_mark_dirty(void) {
    g.dirty = true;
    g.last_tick_ms = mono_ms();
}

/* ---- drawing */

static Color with_alpha(Color c, float alpha) {
    c.a = (uint8_t)CLAMP(c.a * alpha, 0, 255);
    return c;
}

static Icon entry_icon(const Entry *entry) {
    switch (entry->kind) {
    case ENTRY_DRIVE: return strcmp(entry->location, LOCAL_TEST_FOLDER) == 0 ? ICON_STORAGE : ICON_DRIVE;
    case ENTRY_SERVER: return ICON_SERVER;
    case ENTRY_SHARE: return ICON_SHARE;
    case ENTRY_FOLDER: return ICON_FOLDER;
    case ENTRY_AUDIO: return ICON_MUSIC;
    case ENTRY_PHOTO: return ICON_PICTURE;
    case ENTRY_DOCUMENT: return ICON_DOCUMENT;
    case ENTRY_VIDEO: return ICON_FILM;
    }
    return ICON_FILM;
}

static void format_clock_ms(int64_t ms, char *out, size_t size) {
    int64_t seconds = ms / 1000;
    if (seconds >= 3600)
        snprintf(out, size, "%lld:%02lld:%02lld", (long long)(seconds / 3600), (long long)(seconds / 60 % 60), (long long)(seconds % 60));
    else snprintf(out, size, "%lld:%02lld", (long long)(seconds / 60), (long long)(seconds % 60));
}

static void format_left(int64_t ms, char *out, size_t size) {
    int64_t minutes = (ms + 30000) / 60000;
    if (minutes >= 60) snprintf(out, size, "%lld h %02lld m left", (long long)(minutes / 60), (long long)(minutes % 60));
    else snprintf(out, size, "%lld min left", (long long)MAX(minutes, 1));
}

static void format_ago(int64_t then_ms, char *out, size_t size) {
    int64_t hours = (epoch_ms() - then_ms) / 3600000;
    if (hours < 1) snprintf(out, size, "just now");
    else if (hours < 24) snprintf(out, size, hours == 1 ? "an hour ago" : "%lld hours ago", (long long)hours);
    else if (hours < 48) snprintf(out, size, "yesterday");
    else snprintf(out, size, "%lld days ago", (long long)(hours / 24));
}

static void draw_background(void) {
    gfx_clear(COLOR_BACKGROUND);
    /* the sky: a bright blue glow from the top right, violet from the bottom left */
    gfx_shadow(UI_W - 1000, -760, 1700, 1300, 650, 520, g_theme->sky_main);
    gfx_shadow(-420, 560, 1200, 900, 450, 420, g_theme->sky_side);
    gfx_shadow(500, 300, 900, 600, 300, 400, g_theme->sky_fill);
}

static void draw_progress(float x, float y, float w, float fraction) {
    gfx_rrect(x, y, w, 6, 3, HEX(0xFFFFFF40));
    gfx_rrect(x, y, MAX(6, w * CLAMP(fraction, 0, 1)), 6, 3, COLOR_ACCENT);
}

/* A card that turns white and lifts when focused, the way Home Hub's device cards do. */
static void card_begin(float x, float y, float w, float h, float radius, float zoom, bool focused) {
    float lift = CLAMP((zoom - 1) / (FOCUS_ZOOM - 1), 0.0f, 1.0f);
    gfx_scale(x + w / 2, y + h / 2, zoom);
    if (lift > 0.01f) gfx_shadow(x, y + 20 * lift, w, h, radius, 44, with_alpha(HEX(0x00000080), lift));
    if (focused) {
        gfx_rrect(x, y, w, h, radius, COLOR_FOCUS);
    } else {
        gfx_frost_rrect(x, y, w, h, radius, COLOR_CARD_TOP, COLOR_CARD_BOTTOM);
        gfx_rrect_stroke(x, y, w, h, radius, 1.5f, COLOR_CARD_EDGE);
    }
}

static void card_end(void) { gfx_scale(0, 0, 1); }

/* The app icon (webos/icon.svg, drawn on a 128 grid): a folder whose contents play. */
static void draw_app_logo(float x, float y, float size) {
    const float u = size / 128.0f;
    gfx_frost_rrect(x, y, size, size, 28 * u, HEX(0x3D8BFFFF), HEX(0x6A35E0FF));
    gfx_rrect(x + 20 * u, y + 32 * u, 40 * u, 20 * u, 7 * u, HEX(0xFFFFFFB8));
    gfx_rrect(x + 20 * u, y + 40 * u, 88 * u, 60 * u, 12 * u, HEX(0xFFFFFFFF));
    gfx_tri(x + 56 * u, y + 54 * u, x + 56 * u, y + 88 * u, x + 84 * u, y + 71 * u, HEX(0x3A5BFFFF));
}

static void draw_rail(void) {
    gfx_gradient(0, 0, RAIL_W + 60, UI_H, g_theme->rail_shade, with_alpha(g_theme->rail_shade, 0), false);
    draw_app_logo(72, 62, 52);
    text_draw(FONT_DISPLAY, 46, 140, 58, COLOR_TEXT, "Outplay");
    static const char *const LABELS[RAIL_COUNT] = {"All sources", "Drives", "Network", "Recent", "Settings"};
    static const Icon ICONS[RAIL_COUNT] = {ICON_GRID, ICON_DRIVE, ICON_SERVER, ICON_CLOCK, ICON_SETTINGS};
    int counts[RAIL_COUNT] = {g.sources.count, 0, 0, g.recent.count};
    for (int i = 0; i < g.sources.count; i++) counts[is_network(&g.sources.items[i]) ? RAIL_NETWORK : RAIL_DRIVES]++;
    bool rail_focused = g.zone == ZONE_RAIL;
    if (g.rail_hover_shown >= 0 && g.rail_hover_glow.value > 0.01f)
        gfx_rrect(72, rail_item_y(g.rail_hover_shown), RAIL_W - 112, 72, 36, with_alpha(HEX(0xFFFFFF17), g.rail_hover_glow.value));
    gfx_rrect(72, g.rail_highlight.value, RAIL_W - 112, 72, 36, rail_focused ? COLOR_FOCUS : HEX(0xFFFFFF1F));
    for (int i = 0; i < RAIL_COUNT; i++) {
        float y = rail_item_y(i);
        bool selected = (int)g.rail == i;
        Color color = selected && rail_focused ? COLOR_ON_FOCUS : selected || g.rail_hover == i ? COLOR_TEXT : COLOR_DIM;
        icon_draw(ICONS[i], 120, y + 36, 30, color);
        text_draw(FONT_BOLD, 30, 156, y + 15, color, LABELS[i]);
        if (i == RAIL_SETTINGS) continue; /* a section, not a count of things */
        char count[16];
        snprintf(count, sizeof count, "%d", counts[i]);
        text_draw_fit(FONT_BOLD, 24, RAIL_W - 140, y + 20, 80, 2, with_alpha(color, 0.75f), count);
    }
}

static void source_status(const Entry *entry, const char **label, Color *dot, char *detail, size_t size) {
    char free_text[32] = "", total[32] = "";
    if (entry->free_bytes >= 0) format_size(entry->free_bytes, free_text, sizeof free_text);
    if (entry->size_bytes > 0) format_size(entry->size_bytes, total, sizeof total);
    if (entry->kind == ENTRY_SERVER) {
        char host[96];
        url_host(entry->control_url ? entry->control_url : entry->location, host, sizeof host);
        *label = entry->unavailable ? "Offline" : "Online";
        *dot = entry->unavailable ? COLOR_IDLE : COLOR_ONLINE;
        snprintf(detail, size, entry->unavailable ? "DLNA · %s · not answering" : "DLNA · %s", host);
    } else if (entry->kind == ENTRY_SHARE) {
        const NetSource *source = entry->source_index >= 0 && entry->source_index < g.net_sources.count
                                      ? &g.net_sources.items[entry->source_index] : NULL;
        int slot = source ? share_slot(source) : -1;
        char address[160] = "";
        if (source) net_source_address(source, address, sizeof address);
        const char *protocol = source ? source_protocol_name(source->protocol) : "";
        if (entry->waiting) *label = "Connecting", *dot = COLOR_ACCENT;
        else if (slot >= 0 && g.shares[slot].mounted) *label = "Connected", *dot = COLOR_ONLINE;
        else if (entry->unavailable) *label = "Offline", *dot = COLOR_IDLE;
        else *label = "Saved", *dot = COLOR_IDLE;
        if (entry->unavailable && slot >= 0) snprintf(detail, size, "%s · %s", protocol, g.shares[slot].error);
        else snprintf(detail, size, "%s · %s", protocol, address);
    } else if (strcmp(entry->location, LOCAL_TEST_FOLDER) == 0) {
        *label = "Local";
        *dot = COLOR_IDLE;
        if (free_text[0]) snprintf(detail, size, "On the TV · %s free", free_text);
        else snprintf(detail, size, "On the TV");
    } else if (entry->waiting) {
        bool gave_up = unrooted() || (g.usb_sync_attempts >= USB_SYNC_ATTEMPTS && !usb_access_busy());
        *label = unrooted() ? "Needs root" : gave_up ? "Can't open" : "Connecting";
        *dot = gave_up ? COLOR_IDLE : COLOR_ACCENT;
        snprintf(detail, size, unrooted() ? "USB · this TV isn't rooted" : gave_up ? "USB · needs the Homebrew Channel" : "USB · getting it ready");
    } else if (entry->unavailable) {
        char ago[32];
        format_ago(entry->last_seen_ms, ago, sizeof ago);
        *label = "Unplugged";
        *dot = COLOR_IDLE;
        snprintf(detail, size, "USB · last seen %s", ago);
    } else {
        *label = "Connected";
        *dot = COLOR_ONLINE;
        if (free_text[0] && total[0]) snprintf(detail, size, "USB · %s free of %s", free_text, total);
        else snprintf(detail, size, "USB");
    }
}

static void draw_source_card(const Entry *entry, float x, float y, float w, float zoom, bool focused) {
    const float h = CARD_H, radius = 30;
    card_begin(x, y, w, h, radius, zoom, focused);
    gfx_rrect(x + 30, y + 28, 72, 72, 22, focused ? g_theme->accent_tile : COLOR_ACCENT_SOFT);
    icon_draw(entry_icon(entry), x + 66, y + 64, 40, focused ? g_theme->on_accent_tile : g_theme->accent_light);
    const char *status;
    Color dot;
    char detail[160];
    source_status(entry, &status, &dot, detail, sizeof detail);
    float status_w = text_width(FONT_BOLD, 21, status);
    gfx_rrect(x + w - 30 - status_w - 22, y + 38, 12, 12, 6, dot);
    text_draw(FONT_BOLD, 21, x + w - 30 - status_w, y + 30, focused ? COLOR_ON_FOCUS_DIM : with_alpha(COLOR_TEXT, 0.85f), status);
    Color title = focused ? COLOR_ON_FOCUS : entry->unavailable ? COLOR_DIM : COLOR_TEXT;
    text_draw_fit(FONT_DISPLAY_SEMI, 32, x + 30, y + 140, w - 60, 0, title, entry->name);
    text_draw_fit(FONT_SEMIBOLD, 22, x + 30, y + 190, w - 60, 0, focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, detail);
    card_end();
}

static void draw_add_card(float x, float y, float w, float zoom, bool focused) {
    const float h = CARD_H, radius = 30;
    card_begin(x, y, w, h, radius, zoom, focused);
    if (!focused) gfx_rrect_stroke(x + 3, y + 3, w - 6, h - 6, radius - 3, 2, HEX(0xFFFFFF2A));
    gfx_rrect(x + 30, y + 28, 72, 72, 36, focused ? COLOR_ACCENT : COLOR_ACCENT_SOFT);
    icon_draw(ICON_PLUS, x + 66, y + 64, 34, focused ? COLOR_ON_ACCENT : g_theme->accent_light);
    text_draw_fit(FONT_DISPLAY_SEMI, 32, x + 30, y + 140, w - 60, 0, focused ? COLOR_ON_FOCUS : COLOR_TEXT, "Add a source");
    text_draw_fit(FONT_SEMIBOLD, 22, x + 30, y + 190, w - 60, 0, focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, "DLNA, SMB or NFS");
    card_end();
}

static Color blend(Color from, Color to, float amount) {
    return RGBA((uint8_t)(from.r + (to.r - from.r) * amount), (uint8_t)(from.g + (to.g - from.g) * amount),
                (uint8_t)(from.b + (to.b - from.b) * amount), 255);
}

/* A miniature of the theme's home screen, in the theme's own colours whatever theme is in use. */
static void draw_theme_preview(const Theme *theme, float x, float y, float w, float h) {
    gfx_rrect_hgradient(x, y, w, h, 18, blend(theme->background, theme->sky_side, theme->sky_side.a / 400.0f),
                        blend(theme->background, theme->sky_main, theme->sky_main.a / 300.0f));
    for (int bar = 0; bar < 3; bar++)
        gfx_rrect(x + 16, y + 24 + bar * 18, bar == 0 ? 44 : 36, 8, 4, bar == 0 ? theme->text : with_alpha(theme->dim, 0.6f));
    float cards_x = x + 78, card_gap = 10, card_h = 62;
    float card_width = (w - (cards_x - x) - 16 - 2 * card_gap) / 3;
    for (int card = 0; card < 3; card++) {
        float card_x = cards_x + card * (card_width + card_gap), card_y = y + 20;
        if (card == 0) {
            gfx_rrect(card_x, card_y, card_width, card_h, 10, theme->focus);
            gfx_rrect(card_x + 8, card_y + 8, 16, 16, 5, theme->accent_tile);
            gfx_rrect(card_x + 8, card_y + 40, card_width * 0.6f, 7, 3.5f, theme->on_focus);
        } else {
            gfx_frost_rrect(card_x, card_y, card_width, card_h, 10, theme->card_top, theme->card_bottom);
            gfx_rrect_stroke(card_x, card_y, card_width, card_h, 10, 1, theme->card_edge);
            gfx_rrect(card_x + 8, card_y + 40, card_width * 0.55f, 7, 3.5f, with_alpha(theme->text, 0.8f));
        }
    }
    float button_y = y + h - 40;
    gfx_rrect(cards_x, button_y, 64, 24, 12, theme->accent);
    gfx_rrect(cards_x + 18, button_y + 9, 28, 6, 3, theme->on_accent);
    gfx_rrect(cards_x + 80, button_y + 9, w - (cards_x - x) - 96, 6, 3, with_alpha(theme->text, 0.25f));
    gfx_rrect(cards_x + 80, button_y + 9, (w - (cards_x - x) - 96) * 0.45f, 6, 3, theme->accent);
}

static void draw_theme_card(int index, float x, float y, float w, float zoom, bool focused) {
    const Theme *theme = theme_at(index);
    const float h = CARD_H, radius = 30, pad = 16, preview_h = 140;
    bool in_use = index == theme_index();
    card_begin(x, y, w, h, radius, zoom, focused);
    draw_theme_preview(theme, x + pad, y + pad, w - 2 * pad, preview_h);
    if (in_use) {
        float badge_x = x + w - pad - 50, badge_y = y + pad + 12;
        gfx_rrect(badge_x, badge_y, 38, 38, 19, COLOR_ACCENT);
        icon_draw(ICON_CHECK, badge_x + 19, badge_y + 19, 22, COLOR_ON_ACCENT);
    }
    float text_y = y + pad + preview_h + 14, text_w = w - 2 * pad - 12;
    const char *status = in_use ? "In use" : "";
    float status_w = in_use ? text_width(FONT_SEMIBOLD, 22, status) + 12 : 0;
    text_draw_fit(FONT_DISPLAY_SEMI, 28, x + pad + 6, text_y, text_w - status_w, 0, focused ? COLOR_ON_FOCUS : COLOR_TEXT, theme->name);
    if (in_use) text_draw(FONT_SEMIBOLD, 22, x + w - pad - 6 - status_w + 12, text_y + 5, focused ? COLOR_ON_FOCUS_DIM : COLOR_DIM, status);
    text_draw_fit(FONT_SEMIBOLD, 20, x + pad + 6, text_y + 40, text_w, 0, focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, theme->description);
    card_end();
}

static void file_detail(const Entry *entry, char *out, size_t size) {
    char duration[32] = "", bytes[32] = "";
    if (entry->kind == ENTRY_FOLDER) {
        if (entry->hidden) snprintf(out, size, "Hidden");
        else if (entry->child_count >= 0) snprintf(out, size, entry->child_count == 1 ? "1 item" : "%d items", entry->child_count);
        else snprintf(out, size, "Folder");
        return;
    }
    if (entry->resume_ms > 0 && entry->duration_ms > 0) {
        format_left(entry->duration_ms - entry->resume_ms, out, size);
        return;
    }
    if (entry->duration_ms > 0) format_clock_ms(entry->duration_ms, duration, sizeof duration);
    if (entry->size_bytes > 0) format_size(entry->size_bytes, bytes, sizeof bytes);
    const char *resolution = entry->video_height >= 2000 ? "4K" : entry->video_height >= 1000 ? "HD" : "";
    const char *parts[3] = {duration, resolution, bytes};
    out[0] = 0;
    for (int i = 0; i < 3; i++) {
        if (!parts[i][0]) continue;
        size_t used = strlen(out);
        snprintf(out + used, size - used, "%s%s", used ? " · " : "", parts[i]);
    }
}

/* A file's picture: its own artwork when the source has one, otherwise a generated frame. */
static void draw_folder_glyph(float left, float top, float size, Color back, Color front, Color sheet) {
    float corner = size * 0.09f;
    gfx_rrect(left, top, size * 0.42f, size * 0.2f, corner, back);
    gfx_rrect(left, top + size * 0.08f, size, size * 0.7f, corner, back);
    gfx_rrect(left + size * 0.08f, top + size * 0.15f, size * 0.84f, size * 0.4f, corner * 0.7f, sheet);
    gfx_rrect(left, top + size * 0.26f, size, size * 0.52f, corner, front);
}

/* A white folder on frosted glass, so folders read as part of the card rather than a coloured
   block. On a focused card, which turns white, the folder and its tile switch to navy and pale grey
   to stay visible. */
static void draw_folder_art(float x, float y, float w, float h, float radius, bool focused) {
    if (focused) {
        gfx_frost_rrect(x, y, w, h, radius, g_theme->folder_tile_top, g_theme->folder_tile_bottom);
    } else {
        gfx_frost_rrect(x, y, w, h, radius, HEX(0xFFFFFF16), HEX(0xFFFFFF08));
        gfx_rrect_stroke(x, y, w, h, radius, 1.5f, HEX(0xFFFFFF1C));
    }
    float size = MIN(w * 0.30f, h * 0.48f);
    float left = x + (w - size) / 2, top = y + (h - size * 0.78f) / 2;
    if (focused) draw_folder_glyph(left, top, size, g_theme->folder_back, g_theme->folder_front, COLOR_FOCUS);
    else draw_folder_glyph(left, top, size, HEX(0xFFFFFF80), HEX(0xFFFFFFE6), HEX(0xFFFFFFFF));
}

static void draw_frame(const Entry *entry, float x, float y, float w, float h, float radius, bool focused) {
    if (entry->kind == ENTRY_FOLDER && !entry->art) {
        draw_folder_art(x, y, w, h, radius, focused);
    } else {
        poster_draw(entry->art, entry->name, entry_icon(entry), x, y, w, h, radius);
    }
    if (entry->resume_ms > 0 && entry->duration_ms > 0) {
        gfx_rrect(x + 10, y + h - 22, w - 20, 14, 7, HEX(0x000000A0));
        draw_progress(x + 14, y + h - 18, w - 28, (float)entry->resume_ms / entry->duration_ms);
    }
}

static void draw_recent_item(const Entry *entry, float x, float y, float w, float zoom, bool focused) {
    const float h = RECENT_H, radius = 26, frame_w = 200, frame_h = 112;
    card_begin(x, y, w, h, radius, zoom, focused);
    draw_frame(entry, x + 16, y + 16, frame_w, frame_h, 16, focused);
    float text_x = x + 16 + frame_w + 20, text_w = w - (text_x - x) - 20;
    text_draw_fit(FONT_MONO, 23, text_x, y + 38, text_w, 0, focused ? COLOR_ON_FOCUS : COLOR_TEXT, entry->name);
    char detail[96];
    file_detail(entry, detail, sizeof detail);
    text_draw_fit(FONT_SEMIBOLD, 21, text_x, y + 78, text_w, 0, focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, detail);
    card_end();
}

static const char *music_chooser_advice(void) {
    HeaderAction actions[HEADER_ACTION_COUNT];
    if (g.depth > 0 && current()->has_songs) return "Choose \"Use this folder\" at the top to play these songs.";
    if (g.depth > 0 && header_actions(current(), actions)) return "Open a folder, or choose \"Use this folder\" for all the music in it.";
    return "Open the folder with your songs, then choose \"Use this folder\" at the top.";
}

static void draw_music_chooser_panel(void) {
    gfx_rect(0, 0, RAIL_W + 20, UI_H, with_alpha(g_theme->rail_shade, 0.85f));
    gfx_rrect(PANEL_X, 150, 96, 96, 28, COLOR_ACCENT);
    icon_draw(ICON_MUSIC, PANEL_X + 48, 198, 48, COLOR_ON_ACCENT);
    text_draw(FONT_DISPLAY, 38, PANEL_X, 276, COLOR_TEXT, "Slideshow music");
    text_draw_wrapped(FONT_SEMIBOLD, 26, PANEL_X, 340, PANEL_W, 5, 8, 0, COLOR_DIM, music_chooser_advice());
    bool focused = cancel_focused();
    gfx_rrect(PANEL_X, CANCEL_Y, CANCEL_W, CANCEL_H, CANCEL_H / 2, focused ? COLOR_FOCUS : HEX(0xFFFFFF26));
    float label_w = text_width(FONT_BOLD, 28, "Cancel");
    text_draw(FONT_BOLD, 28, PANEL_X + (CANCEL_W - label_w) / 2, CANCEL_Y + 17, focused ? COLOR_ON_FOCUS : COLOR_TEXT, "Cancel");
}

static void draw_home(void) {
    if (g.choosing_music) draw_music_chooser_panel();
    else draw_rail();
    static const char *const TITLES[RAIL_COUNT] = {"All sources", "Drives", "Network", "Recent", "Settings"};
    if (g.rail == RAIL_SETTINGS) settings_pages_draw_title(MAIN_X, 62, g.theme_chooser);
    else text_draw(FONT_DISPLAY, 44, MAIN_X, 62, COLOR_TEXT, g.choosing_music ? "Where is the music?" : TITLES[g.rail]);
    text_draw_fit(FONT_SEMIBOLD, 34, UI_W - MAIN_R - 200, 66, 200, 2, COLOR_DIM, g.clock);
    if (g.discovery_running) {
        const char *searching = "Looking for media servers";
        float text_x = UI_W - MAIN_R - 200 - 40 - text_width(FONT_SEMIBOLD, 24, searching);
        spinner_draw(text_x - 26, 88, 11, g.spinner_phase, COLOR_FAINT);
        text_draw(FONT_SEMIBOLD, 24, text_x, 72, COLOR_FAINT, searching);
    }
    int cards[MAX_ITEMS];
    int card_count = visible_cards(cards), recent_count = visible_recent();
    float scroll = g.home_scroll.value;
    gfx_clip(MAIN_X - 40, MAIN_TOP - 30, UI_W - MAIN_X + 40, UI_H - MAIN_TOP + 30);
    /* the focused card last, so its lift sits over its neighbours */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < card_count; i++) {
            bool focused = g.zone == ZONE_CARDS && i == g.card_focus;
            if (focused != (pass == 1)) continue;
            float x = MAIN_X + (i % CARD_COLUMNS) * (card_w() + CARD_GAP);
            float y = MAIN_TOP + (i / CARD_COLUMNS) * (CARD_H + CARD_GAP) - scroll;
            if (y > UI_H || y + CARD_H < 0) continue;
            if (IS_THEME_CARD(cards[i])) draw_theme_card(THEME_OF_CARD(cards[i]), x, y, card_w(), g.card_zoom[i].value, focused);
            else if (cards[i] == ADD_CARD) draw_add_card(x, y, card_w(), g.card_zoom[i].value, focused);
            else draw_source_card(&g.sources.items[cards[i]], x, y, card_w(), g.card_zoom[i].value, focused);
        }
    if (recent_count) {
        if (card_count) text_draw(FONT_DISPLAY_SEMI, 32, MAIN_X, recent_section_y(card_count) - scroll, COLOR_TEXT, "Pick up where you left off");
        float top = recent_top(card_count) - scroll;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < recent_count; i++) {
                bool focused = g.zone == ZONE_RECENT && i == g.recent_focus;
                if (focused != (pass == 1)) continue;
                float x = MAIN_X + (i % RECENT_COLUMNS) * (recent_w() + CARD_GAP);
                float y = top + (i / RECENT_COLUMNS) * (RECENT_H + CARD_GAP);
                if (y > UI_H || y + RECENT_H < 0) continue;
                draw_recent_item(&g.recent.items[i], x, y, recent_w(), g.recent_zoom[i % RECENT_MAX].value, focused);
            }
    } else if (g.rail == RAIL_SETTINGS && !g.theme_chooser) {
        gfx_clip(0, 0, 0, 0);
        settings_pages_draw(MAIN_X, MAIN_TOP, main_w(), g.zone == ZONE_SETTINGS);
    } else if (!card_count) {
        const char *message = g.rail == RAIL_RECENT ? "Nothing played yet" : g.rail == RAIL_NETWORK ? "No media servers found" : "No drives";
        const char *hint = "Plug in a USB drive";
        text_draw(FONT_DISPLAY_SEMI, 36, MAIN_X, MAIN_TOP + 20, COLOR_DIM, message);
        if (g.rail != RAIL_RECENT) text_draw(FONT_SEMIBOLD, 26, MAIN_X, MAIN_TOP + 76, COLOR_FAINT, hint);
    }
    gfx_clip(0, 0, 0, 0);
    bool editable = false;
    for (int i = 0; i < card_count; i++) editable |= cards[i] >= 0 && g.sources.items[cards[i]].source_index >= 0;
    if (g.rail == RAIL_SETTINGS)
        text_draw(FONT_SEMIBOLD, 23, MAIN_X, UI_H - 70, COLOR_FAINT,
                  g.theme_chooser ? "OK: use a theme    ·    Back: Settings" : settings_pages_hint());
    if (g.rail == RAIL_NETWORK && editable) {
        gfx_rrect(MAIN_X, UI_H - 66, 22, 22, 11, HEX(0xE5484DFF));
        text_draw(FONT_SEMIBOLD, 23, MAIN_X + 36, UI_H - 70, COLOR_FAINT, "Red button: edit or remove a source you added. Without one: open it, then Edit at the top");
    }
}

static void draw_folder_header(const Place *place) {
    bool header = place->focus == FOCUS_HEADER && !cancel_focused();
    /* the round back button, then the path as pills; the one with focus is white (as everywhere),
       the current folder's is lighter than the folders above it */
    bool back_focused = header && g.header_item == 0;
    if (back_focused) gfx_shadow(grid_left(), 64, 72, 72, 36, 24, HEX(0x00000070));
    gfx_rrect(grid_left(), 56, 72, 72, 36, back_focused ? COLOR_FOCUS : HEX(0xFFFFFF1F));
    icon_draw(ICON_BACK, grid_left() + 34, 92, 30, back_focused ? COLOR_ON_FOCUS : COLOR_TEXT);
    for (int depth = first_crumb(); depth <= g.depth; depth++) {
        bool current_folder = depth == g.depth;
        bool focused = header && !current_folder && g.header_item == depth - first_crumb() + 1;
        float x = crumb_x(depth), w = crumb_w(depth);
        if (focused) gfx_shadow(x, 70, w, 60, 30, 24, HEX(0x00000070));
        gfx_rrect(x, 62, w, 60, 30, focused ? COLOR_FOCUS : current_folder ? HEX(0xFFFFFF30) : HEX(0xFFFFFF14));
        Color ink = focused ? COLOR_ON_FOCUS : current_folder ? COLOR_TEXT : COLOR_DIM;
        text_draw_fit(FONT_BOLD, 26, x + CRUMB_PAD, 75, w - 2 * CRUMB_PAD, 0, ink, g.stack[depth].title);
    }
    if (place->entries.count) {
        char count[32];
        snprintf(count, sizeof count, place->entries.count == 1 ? "1 item" : "%d items", place->entries.count);
        float w = text_width(FONT_BOLD, 24, count) + 44;
        gfx_rrect(UI_W - GRID_X - w, 62, w, 60, 30, HEX(0xFFFFFF1A));
        text_draw(FONT_BOLD, 24, UI_W - GRID_X - w + 22, 77, COLOR_DIM, count);
    }
    float view_x, view_w;
    view_button_rect(place, &view_x, &view_w);
    bool focused = header && g.header_item == header_view_item();
    static const Icon VIEW_ICONS[VIEW_COUNT] = {ICON_GRID, ICON_COMPACT, ICON_LIST};
    Color ink = focused ? COLOR_ON_FOCUS : COLOR_TEXT;
    if (focused) gfx_shadow(view_x, 70, view_w, 60, 30, 24, HEX(0x00000070));
    gfx_rrect(view_x, 62, view_w, 60, 30, focused ? COLOR_FOCUS : HEX(0xFFFFFF26));
    icon_draw(VIEW_ICONS[g.view], view_x + 38, 92, 26, ink);
    text_draw(FONT_BOLD, 24, view_x + 64, 77, ink, VIEW_NAMES[g.view]);
    /* the Green button's dot: it switches views from anywhere in a folder */
    gfx_rrect(view_x + view_w - 34, 86, 12, 12, 6, COLOR_ONLINE);
    HeaderAction actions[HEADER_ACTION_COUNT];
    float action_x[HEADER_ACTION_COUNT], action_w[HEADER_ACTION_COUNT];
    int action_count = header_actions(place, actions);
    header_action_rects(place, actions, action_count, action_x, action_w);
    for (int i = 0; i < action_count; i++) {
        bool action_focused = header && g.header_item == last_crumb_item() + 1 + i;
        Color action_ink = action_focused ? COLOR_ON_FOCUS : COLOR_TEXT;
        if (action_focused) gfx_shadow(action_x[i], 70, action_w[i], 60, 30, 24, HEX(0x00000070));
        gfx_rrect(action_x[i], 62, action_w[i], 60, 30, action_focused ? COLOR_FOCUS : HEX(0xFFFFFF26));
        icon_draw(header_action_icon(place, actions[i]), action_x[i] + 38, 92, 26, action_ink);
        text_draw(FONT_BOLD, 24, action_x[i] + 64, 77, action_ink, header_action_label(place, actions[i]));
    }
}

static void draw_list_row(const Entry *entry, float x, float y, float zoom, bool focused) {
    const float w = item_w(), h = item_h(), radius = 22, frame_w = LIST_FRAME_W, frame_h = item_frame_h();
    card_begin(x, y, w, h, radius, zoom, focused);
    draw_frame(entry, x + 12, y + 12, frame_w, frame_h, 14, focused);
    float text_x = x + 12 + frame_w + 26, text_w = w - (text_x - x) - 40;
    FontFace face = is_file(entry) ? FONT_MONO : FONT_BOLD;
    text_draw_fit(face, 26, text_x, y + h / 2 - 34, text_w, 0, focused ? COLOR_ON_FOCUS : COLOR_TEXT, entry->name);
    char detail[96];
    file_detail(entry, detail, sizeof detail);
    text_draw_fit(FONT_SEMIBOLD, 22, text_x, y + h / 2 + 4, text_w, 0, focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, detail);
    card_end();
}

static void draw_folder_item(const Entry *entry, float x, float y, float zoom, bool focused) {
    if (g.view == VIEW_LIST) {
        draw_list_row(entry, x, y, zoom, focused);
        return;
    }
    const float w = item_w(), h = item_h(), radius = g.view == VIEW_COMPACT ? 22 : 28;
    const float pad = item_pad(), name_size = g.view == VIEW_COMPACT ? 20 : 23, detail_size = g.view == VIEW_COMPACT ? 18 : 21;
    card_begin(x, y, w, h, radius, zoom, focused);
    draw_frame(entry, x + pad, y + pad, w - 2 * pad, item_frame_h(), g.view == VIEW_COMPACT ? 14 : 18, focused);
    float text_y = y + pad + item_frame_h() + (g.view == VIEW_COMPACT ? 10 : 12);
    FontFace face = is_file(entry) ? FONT_MONO : FONT_BOLD;
    text_draw_fit(face, name_size, x + pad + 6, text_y, w - 2 * pad - 12, 0, focused ? COLOR_ON_FOCUS : COLOR_TEXT, entry->name);
    char detail[96];
    file_detail(entry, detail, sizeof detail);
    text_draw_fit(FONT_SEMIBOLD, detail_size, x + pad + 6, text_y + name_size * 1.5f, w - 2 * pad - 12, 0,
                  focused ? COLOR_ON_FOCUS_DIM : COLOR_FAINT, detail);
    card_end();
}

static void draw_folder(void) {
    Place *place = current();
    if (g.choosing_music) draw_music_chooser_panel();
    draw_folder_header(place);
    if (!place->entries.count) {
        if (place->loading) {
            spinner_draw(grid_left() + 24, GRID_TOP + 40, 18, g.spinner_phase, COLOR_DIM);
            text_draw(FONT_DISPLAY_SEMI, 34, grid_left() + 64, GRID_TOP + 18, COLOR_DIM, "Loading…");
        } else {
            icon_draw(place->error[0] ? ICON_WARNING : ICON_FOLDER, grid_left() + 40, GRID_TOP + 48, 72, COLOR_FAINT);
            text_draw_wrapped(FONT_DISPLAY_SEMI, 34, grid_left() + 104, GRID_TOP + 12, UI_W - grid_left() - GRID_X - 104, 3, 6, 0, COLOR_DIM,
                              place->error[0] ? place->error : "Nothing to play here");
        }
        return;
    }
    float stride = item_h() + grid_gap();
    int columns = view_columns(), rows_on_screen = (int)((UI_H - GRID_TOP) / stride) + 2;
    gfx_clip(0, GRID_TOP - 30, UI_W, UI_H - GRID_TOP + 30);
    int first = MAX(0, (int)(place->scroll_y.value / stride) * columns);
    int last = MIN(place->entries.count, first + rows_on_screen * columns);
    for (int pass = 0; pass < 2; pass++)
        for (int i = first; i < last; i++) {
            bool focused = i == place->focus && !cancel_focused();
            if (focused != (pass == 1)) continue;
            float x = grid_left() + (i % columns) * (item_w() + grid_gap());
            float y = GRID_TOP + (i / columns) * stride - place->scroll_y.value;
            if (y > UI_H) continue;
            bool dimmed = place->entries.items[i].hidden && !focused;
            if (dimmed) gfx_alpha(0.45f);
            draw_folder_item(&place->entries.items[i], x, y, place->zoom[i % MAX_ITEMS].value, focused);
            if (dimmed) gfx_alpha(1);
        }
    gfx_clip(0, 0, 0, 0);
}

static void draw_toast(void) {
    if (!g.toast_until_ms) return;
    float w = text_width(FONT_BOLD, 28, g.toast) + 80;
    float x = (UI_W - w) / 2, y = UI_H - 150;
    gfx_shadow(x, y + 10, w, 80, 40, 30, HEX(0x00000090));
    gfx_rrect(x, y, w, 80, 40, COLOR_FOCUS);
    text_draw(FONT_BOLD, 28, x + 40, y + 22, COLOR_ON_FOCUS, g.toast);
}

void browser_draw(void) {
    g.dirty = false;
    draw_background();
    if (g.depth == 0) draw_home();
    else draw_folder();
    source_form_draw();
    draw_toast();
}

void browser_choice_free(BrowserChoice *choice) {
    for (int i = 0; i < choice->count; i++) free(choice->items[i].location), free(choice->items[i].title), free(choice->items[i].art);
    free(choice->items);
    *choice = (BrowserChoice){0};
}

void browser_shutdown(void) {
    cancel_listing();
    g.listing_serial++;
    for (int i = g.depth; i >= 0; i--) place_free(&g.stack[i]);
    entry_list_free(&g.sources);
    entry_list_free(&g.recent);
    entry_list_free(&g.servers);
    g.form_serial++;
    source_form_close();
    net_source_free(&g.form_candidate);
    sources_free(&g.net_sources);
    free(g.sources_path);
    free(g.drives_path);
    free(g.prefs_path);
    settings_close();
    hidden_close();
    drop_pending_play();
}
