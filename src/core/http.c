#include "http.h"

#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cancel_callback(void *opaque) {
    const volatile int *cancel = opaque;
    return cancel && *cancel;
}

/* libavformat's post_data option is binary: it is set as a hex string. */
static char *hex_encode(const char *text) {
    size_t length = strlen(text);
    char *hex = malloc(length * 2 + 1);
    for (size_t i = 0; i < length; i++) snprintf(hex + i * 2, 3, "%02x", (unsigned char)text[i]);
    hex[length * 2] = 0;
    return hex;
}

bool http_fetch(const char *url, const HttpRequest *request, Buf *out, char *error, size_t error_size) {
    AVDictionary *options = NULL;
    char timeout[32];
    snprintf(timeout, sizeof timeout, "%d", (request->timeout_ms > 0 ? request->timeout_ms : 8000) * 1000);
    av_dict_set(&options, "rw_timeout", timeout, 0);
    /* URLs come from devices on the LAN (SSDP locations, artwork): web addresses only, not file: and the like */
    if (!str_istarts(url, "http://") && !str_istarts(url, "https://")) {
        snprintf(error, error_size, "not a web address");
        av_dict_free(&options);
        return false;
    }
    av_dict_set(&options, "protocol_whitelist", "http,https,tcp,tls", 0);
    av_dict_set(&options, "user_agent", "Outplay/0.1 UPnP/1.0 DLNADOC/1.50", 0);
    if (request->extra_headers) av_dict_set(&options, "headers", request->extra_headers, 0);
    if (request->post_body) {
        char *hex = hex_encode(request->post_body);
        av_dict_set(&options, "method", "POST", 0);
        av_dict_set(&options, "post_data", hex, 0);
        free(hex);
    }
    AVIOInterruptCB interrupt = {cancel_callback, (void *)request->cancel};
    AVIOContext *io = NULL;
    int err = avio_open2(&io, url, AVIO_FLAG_READ, &interrupt, &options);
    av_dict_free(&options);
    if (err < 0) {
        av_strerror(err, error, error_size);
        return false;
    }
    int max_bytes = request->max_bytes > 0 ? request->max_bytes : 8 << 20;
    unsigned char chunk[16384];
    bool ok = true;
    for (;;) {
        int got = avio_read(io, chunk, sizeof chunk);
        if (got == AVERROR_EOF || got == 0) break;
        if (got < 0) {
            av_strerror(got, error, error_size);
            ok = false;
            break;
        }
        buf_append(out, chunk, (size_t)got);
        if ((int)out->len > max_bytes) {
            snprintf(error, error_size, "response too large");
            ok = false;
            break;
        }
    }
    avio_closep(&io);
    return ok;
}
