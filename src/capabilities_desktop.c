#include "capabilities.h"

void capabilities_probe(void (*on_done)(void)) {
    if (on_done) on_done();
}

bool capabilities_known(void) { return true; }
bool capability_root(void) { return false; }
