#pragma once
/* The file browser: drives and media servers, then folders, then a file to play. */
#include <stdbool.h>

#include "keys.h"

/* PHOTOS: view items from items[start]; DOCUMENT: read items[0] (a PDF). */
typedef enum { BROWSER_NOTHING, BROWSER_PLAY, BROWSER_PHOTOS, BROWSER_DOCUMENT, BROWSER_QUIT } BrowserAction;

typedef struct {
    char *location; /* path or URL to play */
    char *title;
    char *art; /* poster, may be NULL */
} PlayItem;

/* What to play: items[0], then the files after it in the same folder (Up Next). */
typedef struct {
    PlayItem *items;
    int count;
    int start; /* the one chosen (photos, and songs: the queue holds the whole folder) */
} BrowserChoice;

/* data_dir holds servers.json (network sources added by hand, library/sources.h: DLNA servers SSDP
   can't reach on other subnets, SMB shares, NFS exports) and drives.json (drives seen before). */
void browser_init(const char *data_dir, void (*wake)(void));
BrowserAction browser_key(const KeyPress *kp, BrowserChoice *choice);
BrowserAction browser_pointer(float x, float y, bool click, BrowserChoice *choice);
void browser_wheel(int steps);
/* Typed text, for the form's focused field. */
void browser_text(const char *text);
/* The TV's capabilities are known (capabilities.h): mounts saved shares when it can. */
void browser_capabilities_known(void);
/* After playback: resume points changed. */
void browser_refresh(void);
int browser_tick(void);
/* A file chosen while its share was still connecting, once the share is ready: true and the
   choice filled (to play, then browser_choice_free). */
bool browser_take_pending_play(BrowserChoice *choice);
bool browser_needs_redraw(void);
void browser_mark_dirty(void);
void browser_draw(void);
void browser_shutdown(void);
void browser_choice_free(BrowserChoice *choice);
