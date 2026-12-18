#pragma once
/* Files on SMB shares and NFS exports read without mounting them, for TVs that aren't rooted (libsmb2,
 * libnfs). Addresses are "smb://<source id>/<path in the share>" and "nfs://<source id>/<path in the
 * export>"; the id (net_source_id) names a saved source, registered with vfs_register, which holds
 * the server, share and credentials. Connections are pooled per source: a folder's thumbnails don't
 * each log in again. All calls block; use them off the UI thread. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sources.h"

bool vfs_is_remote(const char *location);
/* Makes a source's files reachable (a copy is kept; registering again replaces it). */
void vfs_register(const NetSource *source);
/* "smb://<id>/": the source's top folder. malloc'd. */
char *vfs_root(const NetSource *source);
/* Connects and lists the top folder: whether the source works, with a sentence when it doesn't. */
bool vfs_check(const NetSource *source, char *error, size_t error_size);

typedef struct VfsFile VfsFile;

VfsFile *vfs_open(const char *url, char *error, size_t error_size);
int64_t vfs_size(VfsFile *file);
/* Bytes read, 0 at the end, -1 on an error. */
int vfs_pread(VfsFile *file, void *buffer, int size, int64_t offset);
void vfs_close(VfsFile *file);
/* The whole file (NUL-terminated, malloc'd), or NULL; for small files (artwork, lyrics, PDFs). */
char *vfs_read_all(const char *url, size_t *length);

typedef struct {
    char *name;
    bool is_folder;
    int64_t size, mtime; /* mtime in seconds */
} VfsEntry;

bool vfs_list(const char *url, VfsEntry **entries, int *count, char *error, size_t error_size);
void vfs_entries_free(VfsEntry *entries, int count);

/* file_read for both kinds of path. */
char *any_file_read(const char *path, size_t *length);
