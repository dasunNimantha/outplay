#pragma once
/* What the browser lists: drives, servers, folders and playable files. */
#include <stdbool.h>
#include <stdint.h>

/* ENTRY_SERVER: a DLNA server; ENTRY_SHARE: an SMB share or NFS export the owner added. */
typedef enum { ENTRY_DRIVE, ENTRY_SERVER, ENTRY_SHARE, ENTRY_FOLDER, ENTRY_VIDEO, ENTRY_AUDIO, ENTRY_PHOTO, ENTRY_DOCUMENT } EntryKind;

typedef struct {
    EntryKind kind;
    char *name;
    /* Local path, or for UPnP: a folder's object id / a file's http URL. */
    char *location;
    /* UPnP: the server's ContentDirectory control URL (folders and servers). */
    char *control_url;
    int64_t size_bytes;  /* -1 unknown */
    int64_t duration_ms; /* -1 unknown */
    int child_count;     /* -1 unknown */
    int64_t resume_ms;   /* where playback stopped, 0 = not started (filled in by the browser) */
    /* Metadata when the source has it (DLNA servers like Plex; local poster files). NULL when not. */
    char *art;      /* poster: http URL or local path */
    char *synopsis;
    char *facts;    /* "2005 · Fantasy, Drama · Cédric Kahn" */
    char *cast;     /* "Ana de Armas, Keanu Reeves, Ian McShane" */
    int video_height; /* from the server's resolution, 0 unknown */
    /* Sources: free space, and whether the drive or server can be reached right now. */
    int64_t free_bytes;    /* -1 unknown */
    bool unavailable;      /* an unplugged drive or a server that didn't answer */
    bool waiting;          /* a drive the TV has mounted that Outplay's jail can't see yet */
    int64_t last_seen_ms;  /* epoch ms, for unavailable drives */
    int source_index;      /* network sources the owner added: the index in servers.json, else -1 */
    bool hidden;           /* a folder the viewer hid, listed because Settings shows them (the browser's) */
} Entry;

typedef struct {
    Entry *items;
    int count, capacity;
} EntryList;

Entry *entry_list_add(EntryList *list, EntryKind kind, const char *name, const char *location);
void entry_list_free(EntryList *list);
void entry_list_remove(EntryList *list, int index);
/* Folders first, then files; names compared naturally ("Episode 2" before "Episode 10"). */
void entry_list_sort(EntryList *list);
int natural_compare(const char *a, const char *b);

typedef enum { MEDIA_NONE, MEDIA_VIDEO, MEDIA_AUDIO, MEDIA_PHOTO, MEDIA_DOCUMENT } MediaType;
/* By file extension. */
MediaType media_type_of(const char *filename);
/* A file name made readable: extension dropped, dots and underscores to spaces, release tags
   (1080p, x265, BluRay, ...) cut off. "Friends.S01E05.The.One.1080p.mkv" gives title "Friends" and
   episode "Season 1 · Episode 5 · The One"; episode is "" for anything else. */
void display_name(const char *filename, char *title, int title_size, char *episode, int episode_size);
/* "1.4 GB" */
void format_size(int64_t bytes, char *out, int size);
