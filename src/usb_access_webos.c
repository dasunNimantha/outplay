#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/util.h"
#include "root_exec.h"
#include "usb_access.h"

#define TAG "usb"
#define MAX_DRIVES 16

/* /proc/mounts is the truth on both sides: a drive is bound when it is mounted on the TV and its
   jail folder isn't yet; a bind goes when its drive is no longer mounted on the TV. Output lines:
   "label <TAB> sda/sda1 <TAB> label" and "model <TAB> sda <TAB> vendor <TAB> model". */
static const char SYNC_SCRIPT[] =
    "J=/var/palm/jail/%s/tmp/usb\n"
    "mounted() { awk -v p=\"$1\" '$2==p{f=1}END{exit !f}' /proc/mounts; }\n"
    "for m in $(awk -v j=\"$J/\" 'index($2,j)==1{print $2}' /proc/mounts); do mounted \"/tmp/usb/${m#$J/}\" || { umount -l \"$m\"; rmdir \"$m\" \"${m%%/*}\" 2>/dev/null; }; done\n"
    /* folders of drives that are gone: they would show as a drive that never gets ready */
    "for d in \"$J\"/*/*; do [ -d \"$d\" ] || continue; mounted \"$d\" || mounted \"/tmp/usb/${d#$J/}\" || "
    "rmdir \"$d\" \"${d%%/*}\" 2>/dev/null; done\n"
    "for s in /tmp/usb/*/*; do\n"
    "  [ -d \"$s\" ] && mounted \"$s\" || continue\n"
    "  p=${s#/tmp/usb/}; d=\"$J/$p\"\n"
    "  mounted \"$d\" || { mkdir -p \"$d\" && mount -o bind,ro \"$s\" \"$d\"; }\n"
    "  printf 'label\\t%%s\\t%%s\\n' \"$p\" \"$(blkid -s LABEL -o value /dev/${p##*/} 2>/dev/null)\"\n"
    "done\n"
    "for b in /tmp/usb/*; do n=${b##*/}; [ -e /sys/block/$n ] && printf 'model\\t%%s\\t%%s\\t%%s\\n' \"$n\" "
    "\"$(cat /sys/block/$n/device/vendor 2>/dev/null)\" \"$(cat /sys/block/$n/device/model 2>/dev/null)\"; done\n"
    "exit 0\n";

static const char RELEASE_SCRIPT[] =
    "J=/var/palm/jail/%s/tmp/usb\n"
    "for m in $(awk -v j=\"$J/\" 'index($2,j)==1{print $2}' /proc/mounts); do umount -l \"$m\"; done\n"
    "exit 0\n";

typedef struct {
    char key[64];   /* "sda/sda1" for labels, "sda" for models */
    char value[96];
} Name;

static Name g_labels[MAX_DRIVES], g_models[MAX_DRIVES];
static int g_label_count, g_model_count;
static bool g_busy;
static volatile bool g_released;
static void (*g_on_done)(void);

static const char *app_id(void) {
    const char *id = getenv("APPID");
    return id && *id ? id : "com.dasun.outplay";
}

static void parse_output(const char *out) {
    g_label_count = g_model_count = 0;
    char *copy = strdup(out), *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *fields[4] = {0};
        int count = 0;
        for (char *field = line; field && count < 4; count++) {
            fields[count] = field;
            field = strchr(field, '\t');
            if (field) *field++ = 0;
        }
        if (count == 3 && strcmp(fields[0], "label") == 0 && g_label_count < MAX_DRIVES) {
            Name *name = &g_labels[g_label_count++];
            snprintf(name->key, sizeof name->key, "%s", fields[1]);
            snprintf(name->value, sizeof name->value, "%s", str_trim(fields[2]));
        } else if (count == 4 && strcmp(fields[0], "model") == 0 && g_model_count < MAX_DRIVES) {
            Name *name = &g_models[g_model_count++];
            snprintf(name->key, sizeof name->key, "%s", fields[1]);
            snprintf(name->value, sizeof name->value, "%s\t%s", fields[2], fields[3]);
        }
    }
    free(copy);
}

static void on_sync_reply(void *context, bool ok, const char *output) {
    (void)context;
    if (ok) parse_output(output);
    g_busy = false;
    if (g_on_done) g_on_done();
}

static void on_release_reply(void *context, bool ok, const char *output) {
    (void)context, (void)ok, (void)output;
    g_released = true;
}

static bool run(const char *script_format, RootExecReply on_reply) {
    char *script = str_printf(script_format, app_id());
    bool ok = root_exec(script, on_reply, NULL);
    free(script);
    return ok;
}

void usb_access_sync(void (*on_done)(void)) {
    if (g_busy) return;
    g_on_done = on_done;
    g_busy = run(SYNC_SCRIPT, on_sync_reply);
}

bool usb_access_busy(void) { return g_busy; }

void usb_access_release(void) {
    g_released = false;
    /* the app is about to exit: wait for the answer so the binds are really gone */
    if (run(RELEASE_SCRIPT, on_release_reply)) root_exec_wait(&g_released, 1000);
}

const char *usb_access_label(const char *partition) {
    for (int i = 0; i < g_label_count; i++)
        if (strcmp(g_labels[i].key, partition) == 0) return g_labels[i].value;
    return NULL;
}

const char *usb_access_model(const char *disk) {
    for (int i = 0; i < g_model_count; i++)
        if (strcmp(g_models[i].key, disk) == 0) return g_models[i].value;
    return NULL;
}

bool usb_access_jailed(void) { return true; }
