#include "tv_settings.h"

void tv_settings_refresh(void (*on_change)(void)) { (void)on_change; }
const char *tv_picture_mode(void) { return ""; }
const char *tv_sound_output(void) { return ""; }
bool tv_next_picture_mode(int direction) {
    (void)direction;
    return false;
}
void tv_power_off(void) {}
void tv_keep_screen_on(bool on) { (void)on; }
bool tv_can_power_off(void) { return false; }
