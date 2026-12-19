#pragma once
/* The TV's own picture and sound settings, through webOS's settings service, and turning the TV
 * off. Answers arrive asynchronously; until then (and on the simulator) the values are "". */
#include <stdbool.h>

/* Asks the TV for its current picture mode and sound output. on_change runs when they arrive. */
void tv_settings_refresh(void (*on_change)(void));
/* "Filmmaker", "Cinema", ...; "" when unknown. */
const char *tv_picture_mode(void);
/* "TV speaker", "Optical", "HDMI ARC", "Bluetooth"; "" when unknown. */
const char *tv_sound_output(void);
/* Moves the picture mode one step through the common modes; false when the TV refused. */
bool tv_next_picture_mode(int direction);
/* Whether webOS lets Outplay put the TV in standby (known after tv_settings_refresh). */
bool tv_can_power_off(void);
/* Puts the TV in standby. */
void tv_power_off(void);
/* While on, webOS's screen saver is refused: for music, where no video keeps the screen awake. */
void tv_keep_screen_on(bool on);
