#pragma once
/* The screen while a file plays: subtitles and controls over the video, the track menu. */
#include <stdbool.h>

#include "browser.h"
#include "keys.h"

/* Plays queue[start]; for videos the rest follow with Up Next, for songs it's the album (previous,
   next, shuffle and repeat move through it). The queue is copied. */
void player_screen_open(const PlayItem *queue, int count, int start, const char *app_id, void (*wake)(void));
/* The pointer: the music screen's controls and seek bar, the error's button; a click elsewhere is OK.
   False when the click closes the player. */
bool player_screen_pointer(float x, float y, bool click);
/* Saves the resume point and stops playback. */
void player_screen_close(void);
bool player_screen_is_open(void);
/* true once a file ended with nothing to play after it: the app closes the screen */
bool player_screen_finished(void);
/* False when the key closes the player (Back). */
bool player_screen_key(const KeyPress *kp);
int player_screen_tick(void);
bool player_screen_needs_redraw(void);
void player_screen_mark_dirty(void);
void player_screen_draw(void);
