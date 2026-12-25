#include "hidden.h"

#include <dirent.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../third_party/cJSON.h"
#include "../core/util.h"
#include "local.h"

#define USB_KEY "usb:"

/* the slideshow's song search asks from its own thread */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static cJSON *g_keys; /* an array of folder keys; under g_lock */
static char *g_path;

/* The path on the drive ("" its top, else "/Films") of a location below /tmp/usb/<disk>/<partition>,
   or NULL when it isn't on a USB drive. */
static const char *path_on_drive(const char *location) {
    if (!str_starts(location, LOCAL_USB_ROOT "/")) return NULL;
    const char *partition = strchr(location + strlen(LOCAL_USB_ROOT "/"), '/');
    if (!partition) return NULL;
    const char *rest = strchr(partition + 1, '/');
    return rest ? rest : "";
}

char *folder_id(const char *location) {
    const char *on_drive = path_on_drive(location);
    return on_drive ? str_printf(USB_KEY "%s", on_drive) : strdup(location);
}

static bool is_folder(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

char *folder_from_id(const char *key, const char *usb_root) {
    if (!str_starts(key, USB_KEY)) return strdup(key);
    char *found = NULL;
    DIR *disks = opendir(usb_root);
    for (struct dirent *disk; disks && !found && (disk = readdir(disks));) {
        if (disk->d_name[0] == '.') continue;
        char *disk_path = str_printf("%s/%s", usb_root, disk->d_name);
        DIR *partitions = opendir(disk_path);
        for (struct dirent *partition; partitions && !found && (partition = readdir(partitions));) {
            if (partition->d_name[0] == '.') continue;
            char *candidate = str_printf("%s/%s%s", disk_path, partition->d_name, key + strlen(USB_KEY));
            if (is_folder(candidate)) found = candidate;
            else free(candidate);
        }
        if (partitions) closedir(partitions);
        free(disk_path);
    }
    if (disks) closedir(disks);
    return found;
}

void hidden_open(const char *path) {
    hidden_close();
    g_path = strdup(path);
    char *text = file_read(path, NULL);
    cJSON *keys = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!cJSON_IsArray(keys)) {
        cJSON_Delete(keys);
        keys = cJSON_CreateArray();
    }
    pthread_mutex_lock(&g_lock);
    g_keys = keys;
    pthread_mutex_unlock(&g_lock);
}

void hidden_close(void) {
    pthread_mutex_lock(&g_lock);
    cJSON_Delete(g_keys);
    free(g_path);
    g_keys = NULL, g_path = NULL;
    pthread_mutex_unlock(&g_lock);
}

static int index_of(const char *key) {
    int index = 0;
    for (const cJSON *item = g_keys ? g_keys->child : NULL; item; item = item->next, index++)
        if (cJSON_IsString(item) && strcmp(item->valuestring, key) == 0) return index;
    return -1;
}

bool hidden_has(const char *location) {
    char *key = folder_id(location);
    pthread_mutex_lock(&g_lock);
    bool has = index_of(key) >= 0;
    pthread_mutex_unlock(&g_lock);
    free(key);
    return has;
}

void hidden_set(const char *location, bool hide) {
    if (!g_keys) return;
    char *key = folder_id(location);
    pthread_mutex_lock(&g_lock);
    int index = index_of(key);
    if (hide && index < 0) cJSON_AddItemToArray(g_keys, cJSON_CreateString(key));
    if (!hide && index >= 0) cJSON_DeleteItemFromArray(g_keys, index);
    free(key);
    char *text = cJSON_PrintUnformatted(g_keys);
    pthread_mutex_unlock(&g_lock);
    if (text && g_path) file_write_atomic(g_path, text, strlen(text));
    free(text);
}

int hidden_count(void) { return g_keys ? cJSON_GetArraySize(g_keys) : 0; }
