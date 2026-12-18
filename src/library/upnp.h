#pragma once
/* DLNA/UPnP media servers: SSDP discovery, the device description, ContentDirectory Browse. */
#include <stdbool.h>
#include <stddef.h>

#include "entries.h"

typedef struct {
    char *name;        /* friendlyName */
    char *control_url; /* ContentDirectory control URL, absolute */
} UpnpServer;

/* Sends an SSDP search for media servers and collects distinct LOCATION URLs for timeout_ms.
   Returns the number found; *locations is a malloc'd array of malloc'd strings. */
int upnp_discover(int timeout_ms, char ***locations);
/* A media server from what the owner typed: a description URL, or a host whose server is found by
   asking it directly (SSDP to that one address), then at Plex's and MiniDLNA's usual addresses.
   *location is the description URL. */
bool upnp_find_server(const char *address, char **location, char *error, size_t error_size);
/* Fetches and parses a device description. */
bool upnp_describe(const char *location, UpnpServer *out, const volatile int *cancel, char *error, size_t error_size);
/* Lists a container (object id "0" is the server's root). */
bool upnp_browse(const char *control_url, const char *object_id, EntryList *list, const volatile int *cancel, char *error,
                 size_t error_size);
void upnp_server_free(UpnpServer *server);

/* Pure parsers, exposed for tests. */
bool upnp_parse_description(const char *xml, const char *location, UpnpServer *out);
/* Parses a BrowseResponse: appends entries (control_url set on folders), reports the counts. */
bool upnp_parse_browse_response(const char *xml, const char *control_url, EntryList *list, int *returned, int *total);
/* "0:22:01.346" (H+:MM:SS[.F]) to milliseconds; -1 when unreadable. */
long long upnp_parse_duration(const char *text);
