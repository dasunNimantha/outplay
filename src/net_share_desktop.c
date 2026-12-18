#include <stdlib.h>

#include "net_share.h"

void net_share_mount(const NetSource *source, NetShareDone done, void *context) {
    (void)source;
    const char *standin = getenv("OUTPLAY_SHARE_STANDIN");
    if (standin && *standin) done(context, true, standin, "");
    else done(context, false, NET_SHARE_ROOT, "Network shares open on the TV");
}

void net_share_release(void) {}
