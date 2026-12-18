#pragma once
#include <SDL2/SDL.h>
#include <stdbool.h>

typedef enum {
    K_NONE,
    K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_EXIT,
    K_CH_UP, K_CH_DOWN,
    K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9,
    K_RED, K_GREEN, K_YELLOW, K_BLUE,
    K_INFO, K_SETTINGS, K_GUIDE,
    K_PLAY, K_PAUSE, K_PLAYPAUSE, K_STOP,
    K_BACKSPACE, /* keyboard only (text editing) */
} Key;

typedef struct {
    Key key;
    bool repeat;
    unsigned raw_wcode, raw_sym; /* for logging unknown TV keys */
} KeyPress;

/* Maps an SDL_KEYDOWN to a Key. On the TV, LG's SDL fork shifts SDL_KeyboardEvent by 4 bytes,
 * so the fields are read by raw offset there. Returns false if the event is not a key press. */
bool key_from_event(const SDL_Event *ev, KeyPress *out);
