#include <glib.h>
#include <luna-service2/lunaservice.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/cJSON.h"
#include "core/util.h"
#include "root_exec.h"

#define TAG "root"
#define EXEC "luna://org.webosbrew.hbchannel.service/exec"

void *platform_luna(void);

typedef struct {
    RootExecReply on_reply;
    void *context;
} Call;

static bool on_luna_reply(LSHandle *handle, LSMessage *message, void *context) {
    (void)handle;
    Call *call = context;
    const char *payload = LSMessageGetPayload(message);
    cJSON *root = cJSON_Parse(payload ? payload : "");
    const cJSON *out = cJSON_GetObjectItemCaseSensitive(root, "stdoutString");
    bool ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "returnValue"));
    if (!ok) LOGI(TAG, "exec refused: %.200s", payload ? payload : "no reply");
    if (call->on_reply) call->on_reply(call->context, ok, cJSON_IsString(out) ? out->valuestring : "");
    cJSON_Delete(root);
    free(call);
    return true;
}

bool root_exec(const char *script, RootExecReply on_reply, void *context) {
    LSHandle *handle = platform_luna();
    if (!handle) return false;
    cJSON *payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "command", script);
    char *text = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    Call *call = malloc(sizeof *call);
    *call = (Call){on_reply, context};
    LSError error;
    LSErrorInit(&error);
    bool ok = LSCallOneReply(handle, EXEC, text, on_luna_reply, call, NULL, &error);
    if (!ok) {
        LOGI(TAG, "exec: %s", error.message ? error.message : "call failed");
        LSErrorFree(&error);
        free(call);
    }
    free(text);
    return ok;
}

void root_exec_wait(const volatile bool *done, int timeout_ms) {
    int64_t deadline = mono_ms() + timeout_ms;
    while (!*done && mono_ms() < deadline) g_main_context_iteration(NULL, FALSE), g_usleep(10000);
}
