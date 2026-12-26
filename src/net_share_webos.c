#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/util.h"
#include "net_share.h"
#include "root_exec.h"

#define TAG "share"

typedef struct {
    NetShareDone done;
    void *context;
    SourceProtocol protocol;
    char host[96];
    char path[160];
    char label[160];
} Mount;

static const char *jail_dir(void) {
    static char dir[160];
    const char *id = getenv("APPID");
    snprintf(dir, sizeof dir, "/var/palm/jail/%s", id && *id ? id : "com.dasun.outplay");
    return dir;
}

static void on_mounted(void *context, bool ok, const char *output) {
    Mount *mount = context;
    char error[192] = "";
    bool mounted = ok && strncmp(output, "ok", 2) == 0;
    if (!mounted) {
        const char *detail = strncmp(output, "error\t", 6) == 0 ? output + 6 : output;
        if (ok) share_error_text(detail, mount->protocol, mount->host, error, sizeof error);
        else snprintf(error, sizeof error, "Outplay needs the Homebrew Channel to open network shares");
        LOGI(TAG, "%s: %s (%.300s)", mount->label, error, detail);
    } else {
        LOGI(TAG, "%s mounted at %s", mount->label, mount->path);
    }
    mount->done(mount->context, mounted, mount->path, error);
    free(mount);
}

void net_share_mount(const NetSource *source, NetShareDone done, void *context) {
    Mount *mount = calloc(1, sizeof *mount);
    *mount = (Mount){.done = done, .context = context, .protocol = source->protocol};
    snprintf(mount->host, sizeof mount->host, "%s", source->host);
    char id[48];
    net_source_id(source, id, sizeof id);
    snprintf(mount->path, sizeof mount->path, NET_SHARE_ROOT "/%s", id);
    net_source_address(source, mount->label, sizeof mount->label);
    char *mount_dir = str_printf("%s%s", jail_dir(), mount->path);
    char *script = share_mount_script(source, mount_dir);
    bool started = root_exec(script, on_mounted, mount);
    free(script), free(mount_dir);
    if (!started) {
        done(context, false, mount->path, "Outplay needs the Homebrew Channel to open network shares");
        free(mount);
    }
}

static volatile bool g_released;

static void on_released(void *context, bool ok, const char *output) {
    (void)context, (void)ok, (void)output;
    g_released = true;
}

void net_share_release(void) {
    char *root = str_printf("%s%s", jail_dir(), NET_SHARE_ROOT);
    char *script = share_release_script(root);
    g_released = false;
    if (root_exec(script, on_released, NULL)) root_exec_wait(&g_released, 1000);
    free(script), free(root);
}
