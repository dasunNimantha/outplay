#define _GNU_SOURCE
#include "vfs.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nfsc/libnfs.h>
#include <nfsc/libnfs-raw-nfs.h>
#include <smb2/smb2.h> /* before libsmb2.h, which uses its types */
#include <smb2/libsmb2.h>

#include "../core/util.h"

#define TIMEOUT_SECONDS 10
#define MAX_SOURCES 32
#define IDLE_CONNECTIONS 6
/* Servers drop sessions that stay idle (Windows after 15 minutes by default). */
#define IDLE_MAX_MS (5 * 60 * 1000)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char id[48];
    NetSource source;
} g_sources[MAX_SOURCES];
static int g_source_count;

bool vfs_is_remote(const char *location) { return location && (str_starts(location, "smb://") || str_starts(location, "nfs://")); }

void vfs_register(const NetSource *source) {
    if (source->protocol == SOURCE_DLNA) return;
    char id[48];
    net_source_id(source, id, sizeof id);
    pthread_mutex_lock(&g_lock);
    int slot = -1;
    for (int i = 0; i < g_source_count; i++)
        if (strcmp(g_sources[i].id, id) == 0) slot = i;
    if (slot < 0 && g_source_count < MAX_SOURCES) slot = g_source_count++;
    if (slot >= 0) {
        net_source_free(&g_sources[slot].source);
        snprintf(g_sources[slot].id, sizeof g_sources[slot].id, "%s", id);
        g_sources[slot].source = net_source_copy(source);
    }
    pthread_mutex_unlock(&g_lock);
}

char *vfs_root(const NetSource *source) {
    char id[48];
    net_source_id(source, id, sizeof id);
    return str_printf("%s://%s/", source->protocol == SOURCE_NFS ? "nfs" : "smb", id);
}

/* "smb://<id>/<path>": the source (copied) and the path in it, without slashes at either end. */
static bool parse(const char *url, NetSource *source, char *path, size_t path_size) {
    if (!vfs_is_remote(url)) return false;
    const char *id = url + 6, *slash = strchr(id, '/');
    size_t id_length = slash ? (size_t)(slash - id) : strlen(id);
    const char *rest = slash ? slash + 1 : "";
    while (*rest == '/') rest++;
    snprintf(path, path_size, "%s", rest);
    size_t length = strlen(path);
    while (length && path[length - 1] == '/') path[--length] = 0;
    bool found = false;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_source_count && !found; i++)
        if (strlen(g_sources[i].id) == id_length && strncmp(g_sources[i].id, id, id_length) == 0) {
            *source = net_source_copy(&g_sources[i].source);
            found = true;
        }
    pthread_mutex_unlock(&g_lock);
    return found;
}

/* ---- connections */

typedef struct {
    char id[48];
    SourceProtocol protocol;
    struct smb2_context *smb;
    struct nfs_context *nfs;
    bool pooled;           /* it was idle before this use, so the server may have dropped it */
    int64_t idle_since_ms;
} Connection;

static Connection g_idle[IDLE_CONNECTIONS];
static int g_idle_count;

/* Not healthy: closed without telling the server, which would wait for an answer that may never come. */
static void disconnect(Connection *connection, bool healthy) {
    if (connection->smb) {
        if (healthy) smb2_disconnect_share(connection->smb);
        smb2_destroy_context(connection->smb);
    }
    if (connection->nfs) nfs_destroy_context(connection->nfs);
    *connection = (Connection){0};
}

/* An idle connection to the source, if there is a recent one. */
static bool take_idle(const char *id, Connection *out) {
    Connection stale[IDLE_CONNECTIONS];
    int stale_count = 0;
    bool found = false;
    pthread_mutex_lock(&g_lock);
    for (int i = g_idle_count - 1; i >= 0 && !found; i--) {
        if (strcmp(g_idle[i].id, id) != 0) continue;
        found = mono_ms() - g_idle[i].idle_since_ms < IDLE_MAX_MS;
        if (found) *out = g_idle[i], out->pooled = true;
        else stale[stale_count++] = g_idle[i];
        g_idle[i] = g_idle[--g_idle_count];
    }
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < stale_count; i++) disconnect(&stale[i], false);
    return found;
}

/* One idle connection found dead: the others to that server were most likely dropped with it. */
static void drop_idle(const NetSource *source) {
    char id[48];
    net_source_id(source, id, sizeof id);
    Connection dropped[IDLE_CONNECTIONS];
    int count = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = g_idle_count - 1; i >= 0; i--) {
        if (strcmp(g_idle[i].id, id) != 0) continue;
        dropped[count++] = g_idle[i];
        g_idle[i] = g_idle[--g_idle_count];
    }
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < count; i++) disconnect(&dropped[i], false);
}

static bool connect_to(const NetSource *source, bool reuse_idle, Connection *out, char *error, size_t error_size) {
    *out = (Connection){.protocol = source->protocol};
    net_source_id(source, out->id, sizeof out->id);
    if (reuse_idle && take_idle(out->id, out)) return true; /* logging in costs a few round trips */
    if (source->protocol == SOURCE_SMB) {
        out->smb = smb2_init_context();
        if (!out->smb) return snprintf(error, error_size, "out of memory"), false;
        smb2_set_timeout(out->smb, TIMEOUT_SECONDS);
        smb2_set_security_mode(out->smb, SMB2_NEGOTIATE_SIGNING_ENABLED);
        const char *user = source->user && source->user[0] ? source->user : "Guest";
        smb2_set_user(out->smb, user);
        smb2_set_password(out->smb, source->password ? source->password : "");
        if (smb2_connect_share(out->smb, source->host, source->path ? source->path : "", user) < 0) {
            snprintf(error, error_size, "%s", smb2_get_error(out->smb));
            disconnect(out, false);
            return false;
        }
        return true;
    }
    out->nfs = nfs_init_context();
    if (!out->nfs) return snprintf(error, error_size, "out of memory"), false;
    nfs_set_timeout(out->nfs, TIMEOUT_SECONDS * 1000);
    if (nfs_mount(out->nfs, source->host, source->path ? source->path : "/") < 0) {
        snprintf(error, error_size, "%s", nfs_get_error(out->nfs));
        disconnect(out, false);
        return false;
    }
    return true;
}

/* Back to the pool when it worked; closed when something went wrong on it. */
static void release(Connection *connection, bool healthy) {
    if (!connection->smb && !connection->nfs) return;
    pthread_mutex_lock(&g_lock);
    bool kept = healthy && g_idle_count < IDLE_CONNECTIONS;
    if (kept) connection->idle_since_ms = mono_ms(), g_idle[g_idle_count++] = *connection;
    pthread_mutex_unlock(&g_lock);
    if (!kept) disconnect(connection, healthy);
    *connection = (Connection){0};
}

/* ---- listing */

static bool list_with(Connection *connection, const char *path, VfsEntry **entries, int *count, char *error, size_t error_size) {
    *entries = NULL, *count = 0;
    int capacity = 0;
    if (connection->smb) {
        struct smb2dir *dir = smb2_opendir(connection->smb, path);
        if (!dir) return snprintf(error, error_size, "%s", smb2_get_error(connection->smb)), false;
        for (struct smb2dirent *item; (item = smb2_readdir(connection->smb, dir));) {
            if (strcmp(item->name, ".") == 0 || strcmp(item->name, "..") == 0) continue;
            if (*count == capacity) capacity = capacity ? capacity * 2 : 64, *entries = realloc(*entries, sizeof **entries * (size_t)capacity);
            (*entries)[(*count)++] = (VfsEntry){strdup(item->name), item->st.smb2_type == SMB2_TYPE_DIRECTORY,
                                                (int64_t)item->st.smb2_size, (int64_t)item->st.smb2_mtime};
        }
        smb2_closedir(connection->smb, dir);
        return true;
    }
    char *absolute = str_printf("/%s", path);
    struct nfsdir *dir = NULL;
    int failed = nfs_opendir(connection->nfs, absolute, &dir);
    free(absolute);
    if (failed) return snprintf(error, error_size, "%s", nfs_get_error(connection->nfs)), false;
    for (struct nfsdirent *item; (item = nfs_readdir(connection->nfs, dir));) {
        if (strcmp(item->name, ".") == 0 || strcmp(item->name, "..") == 0) continue;
        if (*count == capacity) capacity = capacity ? capacity * 2 : 64, *entries = realloc(*entries, sizeof **entries * (size_t)capacity);
        (*entries)[(*count)++] = (VfsEntry){strdup(item->name), item->type == NF3DIR, (int64_t)item->size, (int64_t)item->mtime.tv_sec};
    }
    nfs_closedir(connection->nfs, dir);
    return true;
}

/* was_pooled: it ran on an idle connection, so a failure may only mean that one was dead. */
static bool list_source(const NetSource *source, const char *path, bool reuse_idle, bool *was_pooled, VfsEntry **entries,
                        int *count, char *error, size_t error_size) {
    Connection connection;
    bool ok = connect_to(source, reuse_idle, &connection, error, error_size);
    *was_pooled = ok && connection.pooled;
    if (!ok) return false;
    ok = list_with(&connection, path, entries, count, error, error_size);
    release(&connection, ok);
    return ok;
}

bool vfs_list(const char *url, VfsEntry **entries, int *count, char *error, size_t error_size) {
    NetSource source;
    char path[1024];
    *entries = NULL, *count = 0;
    if (!parse(url, &source, path, sizeof path)) return snprintf(error, error_size, "unknown network source"), false;
    bool pooled;
    bool ok = list_source(&source, path, true, &pooled, entries, count, error, error_size);
    if (!ok && pooled) {
        drop_idle(&source);
        ok = list_source(&source, path, false, &pooled, entries, count, error, error_size);
    }
    net_source_free(&source);
    return ok;
}

void vfs_entries_free(VfsEntry *entries, int count) {
    for (int i = 0; i < count; i++) free(entries[i].name);
    free(entries);
}

bool vfs_check(const NetSource *source, char *error, size_t error_size) {
    VfsEntry *entries = NULL;
    int count = 0;
    bool pooled;
    /* a new connection: an idle one would answer whatever password is being checked */
    bool ok = list_source(source, "", false, &pooled, &entries, &count, error, error_size);
    vfs_entries_free(entries, count);
    if (ok) vfs_register(source); /* only now: a wrong password mustn't replace the one that works */
    return ok;
}

/* ---- files */

struct VfsFile {
    Connection connection;
    struct smb2fh *smb_file;
    struct nfsfh *nfs_file;
    int64_t size;
    uint32_t max_read; /* SMB: the server's largest read */
    bool missing;      /* the server answered that there is no such file: the connection is fine */
};

/* libsmb2 gives the status only in its message; a lost connection leaves another one. */
static bool smb_says_missing(struct smb2_context *smb) {
    const char *message = smb2_get_error(smb);
    return strncmp(message, "Open failed with", 16) == 0 &&
           (strstr(message, "OBJECT_NAME_NOT_FOUND") || strstr(message, "OBJECT_PATH_NOT_FOUND"));
}

/* worth_retrying: it failed on an idle connection, which may only have been dead. */
static VfsFile *open_on_source(const NetSource *source, const char *path, bool reuse_idle, bool *worth_retrying, char *error,
                               size_t error_size) {
    VfsFile *file = calloc(1, sizeof *file);
    bool ok = connect_to(source, reuse_idle, &file->connection, error, error_size);
    bool pooled = ok && file->connection.pooled;
    if (ok && file->connection.smb) {
        file->smb_file = smb2_open(file->connection.smb, path, O_RDONLY);
        file->missing = !file->smb_file && smb_says_missing(file->connection.smb);
        struct smb2_stat_64 st;
        ok = file->smb_file && smb2_fstat(file->connection.smb, file->smb_file, &st) == 0;
        if (ok) file->size = (int64_t)st.smb2_size, file->max_read = smb2_get_max_read_size(file->connection.smb);
        else snprintf(error, error_size, "%s", smb2_get_error(file->connection.smb));
    } else if (ok) {
        char *absolute = str_printf("/%s", path);
        struct nfs_stat_64 st;
        int opened = nfs_open(file->connection.nfs, absolute, O_RDONLY, &file->nfs_file);
        file->missing = opened == -ENOENT;
        ok = opened == 0 && nfs_fstat64(file->connection.nfs, file->nfs_file, &st) == 0;
        free(absolute);
        if (ok) file->size = (int64_t)st.nfs_size;
        else snprintf(error, error_size, "%s", nfs_get_error(file->connection.nfs));
    }
    *worth_retrying = !ok && pooled && !file->missing;
    if (!ok) {
        vfs_close(file);
        return NULL;
    }
    return file;
}

VfsFile *vfs_open(const char *url, char *error, size_t error_size) {
    NetSource source;
    char path[1024];
    if (!parse(url, &source, path, sizeof path)) {
        snprintf(error, error_size, "unknown network source");
        return NULL;
    }
    bool worth_retrying;
    VfsFile *file = open_on_source(&source, path, true, &worth_retrying, error, error_size);
    if (worth_retrying) {
        drop_idle(&source);
        file = open_on_source(&source, path, false, &worth_retrying, error, error_size);
    }
    net_source_free(&source);
    return file;
}

int64_t vfs_size(VfsFile *file) { return file->size; }

int vfs_pread(VfsFile *file, void *buffer, int size, int64_t offset) {
    int done = 0;
    while (done < size && offset + done < file->size) {
        int want = size - done;
        int got;
        if (file->smb_file) {
            if (file->max_read && (uint32_t)want > file->max_read) want = (int)file->max_read;
            got = smb2_pread(file->connection.smb, file->smb_file, (uint8_t *)buffer + done, (uint32_t)want, (uint64_t)(offset + done));
        } else {
            got = nfs_pread(file->connection.nfs, file->nfs_file, (uint8_t *)buffer + done, (size_t)want, (uint64_t)(offset + done));
        }
        if (got < 0) return done ? done : -1;
        if (got == 0) break;
        done += got;
    }
    return done;
}

void vfs_close(VfsFile *file) {
    if (!file) return;
    bool healthy = true;
    if (file->smb_file) healthy = smb2_close(file->connection.smb, file->smb_file) == 0;
    if (file->nfs_file) healthy = nfs_close(file->connection.nfs, file->nfs_file) == 0;
    release(&file->connection, healthy && (file->smb_file || file->nfs_file || file->missing));
    free(file);
}

char *vfs_read_all(const char *url, size_t *length) {
    char error[160];
    VfsFile *file = vfs_open(url, error, sizeof error);
    if (!file) return NULL;
    char *bytes = NULL;
    if (file->size >= 0 && file->size < (256LL << 20)) {
        bytes = malloc((size_t)file->size + 1);
        int got = vfs_pread(file, bytes, (int)file->size, 0);
        if (got != file->size) {
            free(bytes);
            bytes = NULL;
        } else {
            bytes[got] = 0;
            if (length) *length = (size_t)got;
        }
    }
    vfs_close(file);
    return bytes;
}

char *any_file_read(const char *path, size_t *length) { return vfs_is_remote(path) ? vfs_read_all(path, length) : file_read(path, length); }
