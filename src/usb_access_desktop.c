#include "usb_access.h"

void usb_access_sync(void (*on_done)(void)) {
    if (on_done) on_done();
}
bool usb_access_busy(void) { return false; }
void usb_access_release(void) {}
const char *usb_access_label(const char *partition) {
    (void)partition;
    return NULL;
}
const char *usb_access_model(const char *disk) {
    (void)disk;
    return NULL;
}
bool usb_access_jailed(void) { return false; }
