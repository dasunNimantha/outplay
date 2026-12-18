#include "url.h"

#include <string.h>

#include "util.h"

char *url_resolve(const char *base, const char *reference) {
    if (!reference || !*reference) return xstrdup(base);
    if (strstr(reference, "://")) return strdup(reference);
    const char *scheme_end = strstr(base, "://");
    if (!scheme_end) return strdup(reference);
    const char *path_start = strchr(scheme_end + 3, '/');
    size_t origin_length = path_start ? (size_t)(path_start - base) : strlen(base);
    if (reference[0] == '/') return str_printf("%.*s%s", (int)origin_length, base, reference);
    const char *query = strpbrk(path_start ? path_start : base + origin_length, "?#");
    size_t base_length = query ? (size_t)(query - base) : strlen(base);
    const char *last_slash = NULL;
    for (const char *p = base + origin_length; p < base + base_length; p++)
        if (*p == '/') last_slash = p;
    size_t directory_length = last_slash ? (size_t)(last_slash + 1 - base) : origin_length;
    return str_printf("%.*s%s%s", (int)directory_length, base, last_slash ? "" : "/", reference);
}
