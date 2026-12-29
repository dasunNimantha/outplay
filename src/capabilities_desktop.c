#include "capabilities.h"

#include <stdlib.h>

void capabilities_probe(void (*on_done)(void)) {
    if (on_done) on_done();
}

bool capabilities_known(void) { return true; }
bool capability_root(void) { return false; }
/* OUTPLAY_DOLBY_VISION=1 stands in for a Dolby Vision TV in the harnesses */
int capability_dolby_vision(void) { return getenv("OUTPLAY_DOLBY_VISION") != NULL; }
void capability_dolby_vision_give_up(void) {}
