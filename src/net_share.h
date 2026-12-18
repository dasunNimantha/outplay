#pragma once
/* SMB shares and NFS exports, mounted read-only by the TV's kernel (which has cifs and nfs) as root
 * through the Homebrew Channel, inside Outplay's jail under /tmp/net. Mounts stay for the session
 * and are removed when Outplay quits. On the laptop preview, OUTPLAY_SHARE_STANDIN names a folder
 * that every share opens as. */
#include <stdbool.h>

#include "library/sources.h"

#define NET_SHARE_ROOT "/tmp/net"

/* path: the mounted folder as Outplay sees it; error: a sentence for the owner. Called on the main loop. */
typedef void (*NetShareDone)(void *context, bool ok, const char *path, const char *error);

void net_share_mount(const NetSource *source, NetShareDone done, void *context);
/* Removes every mount (waits up to a second). */
void net_share_release(void);
