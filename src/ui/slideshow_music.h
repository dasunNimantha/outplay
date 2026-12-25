#pragma once
/* The songs a slideshow plays: the folder chosen for it (Settings), in order and round again. The
 * folder is listed off the UI thread; it can be on a drive, a share still connecting, or a DLNA server. */
#include <stdbool.h>

/* Starts, or carries on after a pause. Nothing happens when no music is chosen or it is off. */
void slideshow_music_play(void (*wake)(void));
void slideshow_music_pause(void);
void slideshow_music_stop(void);
/* Moves on to the next song when one ends. */
void slideshow_music_tick(void);
/* The song playing, or NULL. */
const char *slideshow_music_title(void);
/* The chosen folder has no songs that play, or didn't open. */
bool slideshow_music_failed(void);
