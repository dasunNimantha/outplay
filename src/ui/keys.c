#include "keys.h"

#include <string.h>

#ifdef OUTPLAY_WEBOS
/* LG's fork: +16 state (bit 0x100 = auto-repeat), +20 wcode (SDL scancode, LG-private >= 300),
 * +24 sym (SDL keycode; 0 for LG-private keys). Measured values from the plx-native project. */
static unsigned rd32(const void *e, int off) {
    unsigned v;
    memcpy(&v, (const char *)e + off, 4);
    return v;
}

/* LG's fork on webOS 10 puts the keysym 4 bytes later than SDL's own layout. Which one this TV's SDL
   uses shows in the data: at +24 LG has the keycode (an arrow is 0x4000004F and up), SDL has the 16-bit
   modifier mask. */
static bool lg_layout(const SDL_Event *ev) {
    static int layout = -1; /* decided on the first key that tells */
    unsigned at24 = rd32(ev, 24), at20 = rd32(ev, 20);
    if (layout < 0 && (at24 > 0xFFFF || (at24 >= 0x20 && at24 < 0x80 && at20 < 0x200))) layout = 1;
    if (layout < 0 && at20 > 0xFFFF) layout = 0; /* SDL's keycode at +20 */
    return layout != 0;
}

bool key_from_event(const SDL_Event *ev, KeyPress *out) {
    if (ev->type != SDL_KEYDOWN) return false;
    bool lg = lg_layout(ev);
    unsigned st = rd32(ev, lg ? 16 : 12), wcode = rd32(ev, lg ? 20 : 16), sym = rd32(ev, lg ? 24 : 20);
    out->repeat = (st & 0x100) != 0;
    out->raw_wcode = wcode, out->raw_sym = sym;
    Key k = K_NONE;
    if (sym >= '0' && sym <= '9') k = K_0 + (Key)(sym - '0');
    else if (sym == SDLK_UP) k = K_UP;
    else if (sym == SDLK_DOWN) k = K_DOWN;
    else if (sym == SDLK_LEFT) k = K_LEFT;
    else if (sym == SDLK_RIGHT) k = K_RIGHT;
    else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) k = K_OK;
    else if (sym == SDLK_ESCAPE) k = K_BACK;
    else if (sym == SDLK_PAGEUP) k = K_CH_UP;
    else if (sym == SDLK_PAGEDOWN) k = K_CH_DOWN;
    else if (sym == SDLK_BACKSPACE) k = K_BACKSPACE;
    else switch (wcode) {
        case 482: k = K_BACK; break;
        case 505: k = K_EXIT; break;
        case 300: case 480: k = K_CH_UP; break;     /* 480/481: SDL_webOS.h; 300/301: measured on sets */
        case 301: case 481: k = K_CH_DOWN; break;
        case 484: case 485: k = K_NONE; out->key = K_NONE; return false; /* pointer shown/hidden */
        case 486: k = K_RED; break;
        case 487: k = K_GREEN; break;
        case 488: k = K_YELLOW; break;
        case 489: k = K_BLUE; break;
        case 450: k = K_PLAY; break;
        case 72: k = K_PAUSE; break;
        case 261: k = K_PLAYPAUSE; break;
        case 120: case 260: k = K_STOP; break;
        default: break;
        }
    out->key = k;
    return true;
}
#else
/* Desktop simulator: keyboard stands in for the remote. */
bool key_from_event(const SDL_Event *ev, KeyPress *out) {
    if (ev->type != SDL_KEYDOWN) return false;
    SDL_Keycode s = ev->key.keysym.sym;
    out->repeat = ev->key.repeat != 0;
    out->raw_wcode = ev->key.keysym.scancode, out->raw_sym = (unsigned)s;
    Key k = K_NONE;
    if (s >= SDLK_0 && s <= SDLK_9) k = K_0 + (Key)(s - SDLK_0);
    else if (s >= SDLK_KP_1 && s <= SDLK_KP_9) k = K_1 + (Key)(s - SDLK_KP_1);
    else switch (s) {
        case SDLK_KP_0: k = K_0; break;
        case SDLK_UP: k = K_UP; break;
        case SDLK_DOWN: k = K_DOWN; break;
        case SDLK_LEFT: k = K_LEFT; break;
        case SDLK_RIGHT: k = K_RIGHT; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: k = K_OK; break;
        case SDLK_ESCAPE: k = K_BACK; break;
        case SDLK_BACKSPACE: k = K_BACKSPACE; break;
        case SDLK_PAGEUP: case SDLK_KP_PLUS: k = K_CH_UP; break;
        case SDLK_PAGEDOWN: case SDLK_KP_MINUS: k = K_CH_DOWN; break;
        case SDLK_F1: k = K_RED; break;
        case SDLK_F2: k = K_GREEN; break;
        case SDLK_F3: k = K_YELLOW; break;
        case SDLK_F4: k = K_BLUE; break;
        case SDLK_F10: k = K_EXIT; break;
        default: break;
        }
    out->key = k;
    return true;
}
#endif
