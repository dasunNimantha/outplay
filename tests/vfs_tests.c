/* Shares through the real vfs.c, with stand-ins for libsmb2 and libnfs: a server that dropped its idle
 * sessions, and a wrong password being tried. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nfsc/libnfs.h>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

#include "../src/core/util.h"
#include "../src/library/vfs.h"

static int failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

/* ---- the stand-in server: sessions opened before the last restart are dead */

#define PASSWORD "right"

static int g_restarts, g_logins, g_open_sessions;

struct smb2_context {
    int logged_in_at; /* g_restarts then */
    char password[32];
};
struct smb2fh { int unused; };
struct smb2dir { bool read; };

static bool alive(const struct smb2_context *smb) { return smb->logged_in_at == g_restarts; }

struct smb2_context *smb2_init_context(void) { return g_open_sessions++, calloc(1, sizeof(struct smb2_context)); }
void smb2_destroy_context(struct smb2_context *smb) { g_open_sessions--, free(smb); }
void smb2_set_timeout(struct smb2_context *smb, int seconds) { (void)smb, (void)seconds; }
void smb2_set_security_mode(struct smb2_context *smb, uint16_t mode) { (void)smb, (void)mode; }
void smb2_set_user(struct smb2_context *smb, const char *user) { (void)smb, (void)user; }
void smb2_set_password(struct smb2_context *smb, const char *password) { snprintf(smb->password, sizeof smb->password, "%s", password); }
int smb2_connect_share(struct smb2_context *smb, const char *server, const char *share, const char *user) {
    (void)server, (void)share, (void)user;
    g_logins++;
    smb->logged_in_at = g_restarts;
    return strcmp(smb->password, PASSWORD) == 0 ? 0 : -1;
}
int smb2_disconnect_share(struct smb2_context *smb) {
    CHECK(alive(smb)); /* a dead one would hang here */
    return 0;
}
static bool g_open_found_nothing;
const char *smb2_get_error(struct smb2_context *smb) {
    (void)smb;
    return g_open_found_nothing ? "Open failed with (0xc0000034) STATUS_OBJECT_NAME_NOT_FOUND." : "stand-in error";
}

struct smb2dir *smb2_opendir(struct smb2_context *smb, const char *path) {
    return alive(smb) && strcmp(path, "missing") != 0 ? calloc(1, sizeof(struct smb2dir)) : NULL;
}
struct smb2dirent *smb2_readdir(struct smb2_context *smb, struct smb2dir *dir) {
    static struct smb2dirent film = {.name = "Film.mkv"};
    (void)smb;
    if (dir->read) return NULL;
    dir->read = true;
    return &film;
}
void smb2_closedir(struct smb2_context *smb, struct smb2dir *dir) { (void)smb, free(dir); }

struct smb2fh *smb2_open(struct smb2_context *smb, const char *path, int flags) {
    (void)flags;
    g_open_found_nothing = alive(smb) && strcmp(path, "missing") == 0;
    return alive(smb) && !g_open_found_nothing ? calloc(1, sizeof(struct smb2fh)) : NULL;
}
int smb2_fstat(struct smb2_context *smb, struct smb2fh *file, struct smb2_stat_64 *st) {
    (void)smb, (void)file;
    memset(st, 0, sizeof *st);
    st->smb2_size = 1000;
    return 0;
}
int smb2_close(struct smb2_context *smb, struct smb2fh *file) { return free(file), alive(smb) ? 0 : -1; }
uint32_t smb2_get_max_read_size(struct smb2_context *smb) { return (void)smb, 65536; }
int smb2_pread(struct smb2_context *smb, struct smb2fh *file, uint8_t *buffer, uint32_t count, uint64_t offset) {
    return (void)smb, (void)file, (void)buffer, (void)count, (void)offset, -1;
}

/* NFS isn't tested here */
struct nfs_context *nfs_init_context(void) { return NULL; }
void nfs_destroy_context(struct nfs_context *nfs) { (void)nfs; }
void nfs_set_timeout(struct nfs_context *nfs, int ms) { (void)nfs, (void)ms; }
int nfs_mount(struct nfs_context *nfs, const char *server, const char *path) { return (void)nfs, (void)server, (void)path, -1; }
char *nfs_get_error(struct nfs_context *nfs) { return (void)nfs, ""; }
int nfs_opendir(struct nfs_context *nfs, const char *path, struct nfsdir **dir) { return (void)nfs, (void)path, (void)dir, -1; }
struct nfsdirent *nfs_readdir(struct nfs_context *nfs, struct nfsdir *dir) { return (void)nfs, (void)dir, NULL; }
void nfs_closedir(struct nfs_context *nfs, struct nfsdir *dir) { (void)nfs, (void)dir; }
int nfs_open(struct nfs_context *nfs, const char *path, int flags, struct nfsfh **file) {
    return (void)nfs, (void)path, (void)flags, (void)file, -1;
}
int nfs_fstat64(struct nfs_context *nfs, struct nfsfh *file, struct nfs_stat_64 *st) { return (void)nfs, (void)file, (void)st, -1; }
int nfs_pread(struct nfs_context *nfs, struct nfsfh *file, void *buffer, size_t count, uint64_t offset) {
    return (void)nfs, (void)file, (void)buffer, (void)count, (void)offset, -1;
}
int nfs_close(struct nfs_context *nfs, struct nfsfh *file) { return (void)nfs, (void)file, -1; }

/* ---- tests */

static bool lists(const char *url) {
    VfsEntry *entries;
    int count;
    char error[160];
    bool ok = vfs_list(url, &entries, &count, error, sizeof error);
    CHECK(!ok || count == 1);
    vfs_entries_free(entries, count);
    return ok;
}

int main(void) {
    NetSource share = {.protocol = SOURCE_SMB, .host = "nas", .path = "films", .user = "me", .password = PASSWORD};
    char error[160];
    vfs_register(&share);
    char *root = vfs_root(&share), *film = str_printf("%sFilm.mkv", root), *missing = str_printf("%smissing", root);

    CHECK(lists(root) && lists(root));
    CHECK(g_logins == 1); /* the second went over the idle connection */

    /* three idle connections, then the server restarts */
    VfsFile *files[3];
    for (int i = 0; i < 3; i++) CHECK((files[i] = vfs_open(film, error, sizeof error)) != NULL);
    for (int i = 0; i < 3; i++) vfs_close(files[i]);
    CHECK(g_open_sessions == 3);
    g_restarts++, g_logins = 0;
    CHECK(lists(root));
    CHECK(g_logins == 1 && g_open_sessions == 1); /* the other dead ones went too */
    g_restarts++;
    VfsFile *file = vfs_open(film, error, sizeof error);
    CHECK(file && vfs_size(file) == 1000);
    vfs_close(file);

    g_logins = 0;
    CHECK(!lists(missing)); /* a real failure is tried once more, not for ever */
    CHECK(g_logins == 1);

    /* the server saying a file isn't there costs no new login, and keeps the connection */
    CHECK(lists(root));
    g_logins = 0;
    int sessions = g_open_sessions;
    CHECK(!vfs_open(missing, error, sizeof error));
    CHECK(g_logins == 0 && g_open_sessions == sessions);
    /* a dead connection still gets a new one before the answer counts */
    g_restarts++;
    CHECK(!vfs_open(missing, error, sizeof error));
    CHECK(g_logins == 1);

    /* a wrong password in the form is noticed, and doesn't replace the one that works */
    CHECK(lists(root));
    NetSource mistyped = share;
    mistyped.password = "wrong";
    CHECK(!vfs_check(&mistyped, error, sizeof error));
    g_restarts++;
    CHECK(lists(root));
    CHECK(vfs_check(&share, error, sizeof error));

    free(root), free(film), free(missing);
    printf("%s\n", failures ? "vfs tests FAILED" : "vfs tests passed");
    return failures ? 1 : 0;
}
