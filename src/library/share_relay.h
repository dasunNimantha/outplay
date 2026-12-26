#pragma once
/* A file on a share Outplay reads itself (vfs.h), offered over HTTP to this device only: the TV's media
 * server plays files and HTTP addresses, but knows nothing of our "smb://<id>/" ones. */
#include <stddef.h>

typedef struct ShareRelay ShareRelay;

/* address: "http://127.0.0.1:<port>/<random>/video.<extension>". NULL when it can't listen. */
ShareRelay *share_relay_start(const char *url, char *address, size_t address_size);
/* Ends every transfer. Doesn't wait for a read the server is slow to answer. */
void share_relay_stop(ShareRelay *relay);
