#pragma once
/* HTTP through FFmpeg's own client (the TV's libavformat has http/https): GET, or a POST with a
 * body and extra headers, for UPnP. */
#include <stdbool.h>

#include "util.h"

typedef struct {
    const char *post_body;     /* NULL for GET */
    const char *extra_headers; /* "Name: value\r\n" lines, or NULL */
    int timeout_ms;
    int max_bytes;
    const volatile int *cancel; /* non-zero aborts */
} HttpRequest;

/* Appends the response body to out. False on failure, with a reason in error. */
bool http_fetch(const char *url, const HttpRequest *request, Buf *out, char *error, size_t error_size);
