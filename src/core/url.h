#pragma once

/* Resolves a possibly relative reference against an absolute http(s) URL. malloc'd. */
char *url_resolve(const char *base, const char *reference);
