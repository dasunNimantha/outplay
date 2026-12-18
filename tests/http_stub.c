/* The host tests don't link FFmpeg: http_fetch always fails. */
#include <stdio.h>

#include "../src/core/http.h"

bool http_fetch(const char *url, const HttpRequest *request, Buf *out, char *error, size_t error_size) {
    (void)url, (void)request, (void)out;
    snprintf(error, error_size, "no network in tests");
    return false;
}
