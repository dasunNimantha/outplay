#pragma once
/* Network sources the owner added by hand: DLNA servers by address, SMB shares and NFS exports.
 * Saved in servers.json as {"sources":[{"type":"smb","host":...,"share":...}, ...]}; the older
 * {"servers":["http://.../description.xml"]} list is read as DLNA sources. */
#include <stdbool.h>
#include <stddef.h>

typedef enum { SOURCE_DLNA, SOURCE_SMB, SOURCE_NFS, SOURCE_PROTOCOL_COUNT } SourceProtocol;

typedef struct {
    SourceProtocol protocol;
    char *name;     /* the card's name; NULL = made from the address */
    char *host;     /* SMB/NFS: server name or address; DLNA: its description URL */
    char *path;     /* SMB: share name; NFS: export path */
    char *user;     /* SMB; NULL = guest */
    char *password; /* SMB */
} NetSource;

typedef struct {
    NetSource *items;
    int count;
} NetSourceList;

void sources_load(const char *path, NetSourceList *out);
bool sources_save(const char *path, const NetSourceList *list);
void sources_append(NetSourceList *list, const NetSource *source); /* copies */
void sources_replace(NetSourceList *list, int index, const NetSource *source);
void sources_remove(NetSourceList *list, int index);
void sources_free(NetSourceList *list);

NetSource net_source_copy(const NetSource *source);
void net_source_free(NetSource *source);
const char *source_protocol_name(SourceProtocol protocol); /* "DLNA", "SMB", "NFS" */
/* Stable across launches: "smb-1f3a9c0e", used as the mount folder's name. */
void net_source_id(const NetSource *source, char *out, size_t size);
/* The name, or "Media on 192.168.1.20" / "192.168.1.20" when there is none. */
void net_source_label(const NetSource *source, char *out, size_t size);
/* "192.168.1.20/Media", "nas:/srv/media", the DLNA host. */
void net_source_address(const NetSource *source, char *out, size_t size);

/* False, with a sentence for the owner, when the server or user name holds characters that would
   change the mount's options (a comma adds an option) or its address. */
bool net_source_check(const NetSource *source, char *problem, size_t size);
/* The root shell script that mounts an SMB or NFS source read-only on mount_dir. It prints "ok", or
 * "error<TAB>what mount and the kernel said". */
char *share_mount_script(const NetSource *source, const char *mount_dir);
/* The script that unmounts everything under root_dir. */
char *share_release_script(const char *root_dir);
/* A sentence for the owner from the script's (or the built-in clients') error output. */
void share_error_text(const char *output, SourceProtocol protocol, const char *host, char *out, size_t size);
/* 'it'\''s' quoting for sh. */
char *shell_quote(const char *text);
