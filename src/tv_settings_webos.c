#include <luna-service2/lunaservice.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/cJSON.h"
#include "core/util.h"
#include "tv_settings.h"

#define TAG "tv"

void *platform_luna(void);

static char g_picture_key[32], g_sound_key[48];
static bool g_can_power_off;
static void (*g_on_change)(void);

/* webOS's keys, in the order the picture mode steps through them, with the names LG's menus use. */
static const struct {
    const char *key, *name;
} PICTURE_MODES[] = {{"normal", "Standard"}, {"vivid", "Vivid"},       {"eco", "Eco"},
                     {"cinema", "Cinema"},   {"filmMaker", "Filmmaker"}, {"expert1", "Expert (bright)"},
                     {"expert2", "Expert (dark)"}, {"sports", "Sports"}, {"game", "Game"}};

static const struct {
    const char *prefix, *name;
} SOUND_OUTPUTS[] = {{"tv_speaker", "TV speaker"}, {"external_optical", "Optical"}, {"external_arc", "HDMI ARC"},
                     {"bt_soundbar", "Bluetooth"}, {"tv_external_speaker", "TV speaker + external"},
                     {"headphone", "Headphones"}, {"lineout", "Line out"}};

const char *tv_picture_mode(void) {
    for (size_t i = 0; i < ARRAY_LEN(PICTURE_MODES); i++)
        if (strcmp(g_picture_key, PICTURE_MODES[i].key) == 0) return PICTURE_MODES[i].name;
    return g_picture_key;
}

const char *tv_sound_output(void) {
    for (size_t i = 0; i < ARRAY_LEN(SOUND_OUTPUTS); i++)
        if (strncmp(g_sound_key, SOUND_OUTPUTS[i].prefix, strlen(SOUND_OUTPUTS[i].prefix)) == 0) return SOUND_OUTPUTS[i].name;
    return g_sound_key;
}

static void call(const char *uri, const char *payload, LSFilterFunc reply, void *context) {
    LSHandle *handle = platform_luna();
    if (!handle) return;
    LSError error;
    LSErrorInit(&error);
    if (!LSCallOneReply(handle, uri, payload, reply, context, NULL, &error)) {
        LOGI(TAG, "%s: %s", uri, error.message ? error.message : "call failed");
        LSErrorFree(&error);
    }
}

/* {"settings":{"pictureMode":"cinema"}} or {"soundOutput":"tv_speaker"} */
static bool on_reply(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle;
    const char *wanted = context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload ? payload : "");
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(settings ? settings : root, wanted);
    if (cJSON_IsString(value)) {
        if (strcmp(wanted, "pictureMode") == 0) snprintf(g_picture_key, sizeof g_picture_key, "%s", value->valuestring);
        else snprintf(g_sound_key, sizeof g_sound_key, "%s", value->valuestring);
        if (g_on_change) g_on_change();
    } else {
        LOGI(TAG, "%s: %.160s", wanted, payload ? payload : "no reply");
    }
    cJSON_Delete(root);
    return true;
}

/* tvpower's methods are all in webOS's private group: if reading the power state is allowed, so is
   turning the TV off. */
static bool on_power_state(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle, (void)context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload ? payload : "");
    g_can_power_off = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "returnValue"));
    cJSON_Delete(root);
    if (!g_can_power_off) LOGI(TAG, "power: %.160s", payload ? payload : "no reply");
    if (g_on_change) g_on_change();
    return true;
}

void tv_settings_refresh(void (*on_change)(void)) {
    g_on_change = on_change;
    call("luna://com.webos.settingsservice/getSystemSettings", "{\"category\":\"picture\",\"keys\":[\"pictureMode\"]}", on_reply,
         "pictureMode");
    call("luna://com.webos.service.audio/getSoundOutput", "{}", on_reply, "soundOutput");
    call("luna://com.webos.service.tvpower/power/getPowerState", "{}", on_power_state, NULL);
}

bool tv_can_power_off(void) { return g_can_power_off; }

/* Reads the mode back once the TV has answered the change (reading earlier returns the old one). */
static bool on_set_reply(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle, (void)context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload ? payload : "");
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "returnValue")))
        LOGI(TAG, "picture mode not changed: %.160s", payload ? payload : "no reply");
    cJSON_Delete(root);
    call("luna://com.webos.settingsservice/getSystemSettings", "{\"category\":\"picture\",\"keys\":[\"pictureMode\"]}", on_reply,
         "pictureMode");
    return true;
}

bool tv_next_picture_mode(int direction) {
    int current = -1, count = (int)ARRAY_LEN(PICTURE_MODES);
    for (int i = 0; i < count; i++)
        if (strcmp(g_picture_key, PICTURE_MODES[i].key) == 0) current = i;
    if (current < 0) return false;
    int next = (current + (direction >= 0 ? 1 : -1) + count) % count;
    char payload[128];
    snprintf(payload, sizeof payload, "{\"category\":\"picture\",\"settings\":{\"pictureMode\":\"%s\"}}", PICTURE_MODES[next].key);
    snprintf(g_picture_key, sizeof g_picture_key, "%s", PICTURE_MODES[next].key);
    call("luna://com.webos.settingsservice/setSystemSettings", payload, on_set_reply, NULL);
    return true;
}

void tv_power_off(void) {
    call("luna://com.webos.service.tvpower/power/powerOff", "{\"reason\":\"remoteKey\"}", NULL, NULL);
}

/* tvpower asks every registered client before the screen saver starts; answering ack:false keeps it
   away until it asks again. */
#define SCREEN_SAVER_CLIENT "com.dasun.outplay"

static LSMessageToken g_screen_saver_token;

static bool on_screen_saver_answer(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle, (void)context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload ? payload : "");
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "returnValue")))
        LOGI(TAG, "screen saver not refused: %.160s", payload ? payload : "no reply");
    cJSON_Delete(root);
    return true;
}

static bool on_screen_saver_request(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle, (void)context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload ? payload : "");
    const cJSON *timestamp = cJSON_GetObjectItemCaseSensitive(root, "timestamp");
    if (cJSON_IsString(timestamp) || cJSON_IsNumber(timestamp)) {
        /* sent back as it came: webOS 10 sends a string ("71476919") */
        char *echo = cJSON_PrintUnformatted(timestamp);
        char answer[200];
        snprintf(answer, sizeof answer, "{\"clientName\":\"%s\",\"ack\":false,\"timestamp\":%s}", SCREEN_SAVER_CLIENT, echo);
        free(echo);
        call("luna://com.webos.service.tvpower/power/responseScreenSaverRequest", answer, on_screen_saver_answer, NULL);
    } else if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "returnValue"))) {
        LOGI(TAG, "screen saver: %.160s", payload ? payload : "no reply");
    }
    cJSON_Delete(root);
    return true;
}

void tv_keep_screen_on(bool on) {
    LSHandle *handle = platform_luna();
    if (!handle || on == (g_screen_saver_token != 0)) return;
    LSError error;
    LSErrorInit(&error);
    if (on) {
        if (!LSCall(handle, "luna://com.webos.service.tvpower/power/registerScreenSaverRequest",
                    "{\"subscribe\":true,\"clientName\":\"" SCREEN_SAVER_CLIENT "\"}", on_screen_saver_request, NULL,
                    &g_screen_saver_token, &error)) {
            LOGI(TAG, "screen saver: %s", error.message ? error.message : "call failed");
            LSErrorFree(&error);
            g_screen_saver_token = 0;
        }
    } else {
        if (!LSCallCancel(handle, g_screen_saver_token, &error)) LSErrorFree(&error);
        g_screen_saver_token = 0;
    }
}
