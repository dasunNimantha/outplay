#include <SDL2/SDL.h>
#include <luna-service2/lunaservice.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capabilities.h"
#include "core/util.h"
#include "library/picture.h"
#include "root_exec.h"
#include "../third_party/cJSON.h"

#define TAG "tv"

#define DOLBY_VISION_KEY "tv.model.supportDolbyVisionHDR"

static bool g_known, g_root;
static int g_dolby_vision = -1;
static void (*g_on_done)(void);

static void on_reply(void *context, bool ok, const char *output) {
    (void)context;
    g_root = ok && strncmp(output, "0", 1) == 0;
    g_known = true;
    LOGI(TAG, "root scripts %s", g_root ? "work (Homebrew Channel, rooted)" : "don't work: USB on webOS 9+ and SMB/NFS mounts are off");
    if (g_on_done) g_on_done();
}

void *platform_luna(void);

/* The model and webOS version, for the log (the jail hides /etc/starfish-release). */
static bool on_system_info(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle, (void)context;
    cJSON *root = cJSON_Parse(LSMessageGetPayload(message));
    const char *keys[] = {"modelName", "sdkVersion", "firmwareVersion"};
    const char *values[3] = {"?", "?", "?"};
    for (int i = 0; i < 3; i++) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, keys[i]);
        if (cJSON_IsString(value)) values[i] = value->valuestring;
    }
    SDL_version sdl;
    SDL_GetVersion(&sdl);
    LOGI(TAG, "%s, webOS %s (firmware %s), SDL %d.%d.%d, PDFs %s", values[0], values[1], values[2], sdl.major, sdl.minor,
         sdl.patch, pdf_available() ? "readable" : "not readable (no PDFium)");
    cJSON_Delete(root);
    return true;
}

static bool on_configs(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle, (void)context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload);
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "configs"), DOLBY_VISION_KEY);
    if (cJSON_IsBool(value)) {
        __atomic_store_n(&g_dolby_vision, cJSON_IsTrue(value) ? 1 : 0, __ATOMIC_RELEASE);
        LOGI(TAG, "Dolby Vision %s", cJSON_IsTrue(value) ? "supported" : "not supported");
    } else {
        __atomic_store_n(&g_dolby_vision, 0, __ATOMIC_RELEASE);
        LOGI(TAG, "Dolby Vision unknown, taken as not supported: %s", payload ? payload : "(no reply)");
    }
    cJSON_Delete(root);
    return true;
}

void capabilities_probe(void (*on_done)(void)) {
    g_on_done = on_done;
    LSHandle *handle = platform_luna();
    LSError error;
    LSErrorInit(&error);
    if (!handle || !LSCallOneReply(handle, "luna://com.webos.service.tv.systemproperty/getSystemInfo",
                                   "{\"keys\":[\"modelName\",\"sdkVersion\",\"firmwareVersion\"]}", on_system_info, NULL,
                                   NULL, &error)) {
        if (handle) LSErrorFree(&error);
    }
    LSErrorInit(&error);
    if (!handle || !LSCallOneReply(handle, "luna://com.webos.service.config/getConfigs",
                                   "{\"configNames\":[\"" DOLBY_VISION_KEY "\"]}", on_configs, NULL, NULL, &error)) {
        LOGI(TAG, "Dolby Vision unknown, taken as not supported: %s",
             handle && error.message ? error.message : "no luna handle");
        if (handle) LSErrorFree(&error);
        __atomic_store_n(&g_dolby_vision, 0, __ATOMIC_RELEASE);
    }
    /* the Homebrew Channel's exec runs as root only on a rooted TV; elsewhere it is refused or absent */
    if (!root_exec("id -u", on_reply, NULL)) on_reply(NULL, false, "");
}

bool capabilities_known(void) { return g_known; }
bool capability_root(void) { return g_root; }
int capability_dolby_vision(void) { return __atomic_load_n(&g_dolby_vision, __ATOMIC_ACQUIRE); }
void capability_dolby_vision_give_up(void) {
    int unanswered = -1;
    if (__atomic_compare_exchange_n(&g_dolby_vision, &unanswered, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        LOGI(TAG, "Dolby Vision: the TV didn't answer, taken as not supported");
}
