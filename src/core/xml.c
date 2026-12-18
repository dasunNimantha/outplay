#include "xml.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

/* The local name of the tag starting right after '<' (or "</"): pointer and length. */
static const char *tag_name(const char *p, size_t *length) {
    const char *name = p;
    while (*p && !isspace((unsigned char)*p) && *p != '>' && *p != '/') p++;
    *length = (size_t)(p - name);
    const char *colon = memchr(name, ':', *length);
    if (colon) {
        *length -= (size_t)(colon + 1 - name);
        name = colon + 1;
    }
    return name;
}

static bool name_is(const char *p, const char *name) {
    size_t length;
    const char *local = tag_name(p, &length);
    return length == strlen(name) && strncmp(local, name, length) == 0;
}

/* The '>' closing the tag that starts at p ('<'), skipping quoted attribute values. */
static const char *tag_close(const char *p) {
    char quote = 0;
    for (; *p; p++) {
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '>') {
            return p;
        }
    }
    return NULL;
}

bool xml_find(const char *from, const char *limit, const char *name, XmlElement *out) {
    for (const char *p = from; (p = strchr(p, '<')) && (!limit || p < limit); p++) {
        if (p[1] == '/' || p[1] == '?' || p[1] == '!' || !name_is(p + 1, name)) continue;
        const char *close = tag_close(p);
        if (!close) return false;
        out->start = p;
        if (close[-1] == '/') {
            out->content = NULL;
            out->end = out->after = close + 1;
            return true;
        }
        out->content = close + 1;
        /* match nested elements of the same name */
        int depth = 1;
        for (const char *q = out->content; (q = strchr(q, '<'));) {
            if (q[1] == '/' && name_is(q + 2, name)) {
                if (--depth == 0) {
                    const char *end_close = strchr(q, '>');
                    out->end = q;
                    out->after = end_close ? end_close + 1 : q + strlen(q);
                    return true;
                }
            } else if (q[1] != '/' && q[1] != '?' && q[1] != '!' && name_is(q + 1, name)) {
                const char *nested_close = tag_close(q);
                if (nested_close && nested_close[-1] != '/') depth++;
            }
            q++;
        }
        return false;
    }
    return false;
}

void xml_unescape(char *s) {
    char *out = s;
    for (const char *p = s; *p;) {
        if (*p != '&') {
            *out++ = *p++;
            continue;
        }
        const char *semicolon = strchr(p, ';');
        if (!semicolon || semicolon - p > 10) {
            *out++ = *p++;
            continue;
        }
        size_t length = (size_t)(semicolon - p - 1);
        const char *entity = p + 1;
        uint32_t code = 0;
        if (length == 2 && strncmp(entity, "lt", 2) == 0) code = '<';
        else if (length == 2 && strncmp(entity, "gt", 2) == 0) code = '>';
        else if (length == 3 && strncmp(entity, "amp", 3) == 0) code = '&';
        else if (length == 4 && strncmp(entity, "quot", 4) == 0) code = '"';
        else if (length == 4 && strncmp(entity, "apos", 4) == 0) code = '\'';
        else if (entity[0] == '#') code = (uint32_t)(entity[1] == 'x' ? strtoul(entity + 2, NULL, 16) : strtoul(entity + 1, NULL, 10));
        if (!code) {
            *out++ = *p++;
            continue;
        }
        if (code < 0x80) {
            *out++ = (char)code;
        } else if (code < 0x800) {
            *out++ = (char)(0xC0 | code >> 6);
            *out++ = (char)(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            *out++ = (char)(0xE0 | code >> 12);
            *out++ = (char)(0x80 | (code >> 6 & 0x3F));
            *out++ = (char)(0x80 | (code & 0x3F));
        } else {
            *out++ = (char)(0xF0 | code >> 18);
            *out++ = (char)(0x80 | (code >> 12 & 0x3F));
            *out++ = (char)(0x80 | (code >> 6 & 0x3F));
            *out++ = (char)(0x80 | (code & 0x3F));
        }
        p = semicolon + 1;
    }
    *out = 0;
}

char *xml_text(const XmlElement *e) {
    if (!e->content) return strdup("");
    char *text = xstrndup(e->content, (size_t)(e->end - e->content));
    xml_unescape(text);
    char *trimmed = str_trim(text);
    if (trimmed != text) memmove(text, trimmed, strlen(trimmed) + 1);
    return text;
}

char *xml_attr(const XmlElement *e, const char *name) {
    const char *close = tag_close(e->start);
    size_t name_length = strlen(name);
    for (const char *p = e->start + 1; p && p < close; p++) {
        if (!isspace((unsigned char)p[-1]) || strncmp(p, name, name_length) != 0) continue;
        const char *q = p + name_length;
        while (isspace((unsigned char)*q)) q++;
        if (*q != '=') continue;
        q++;
        while (isspace((unsigned char)*q)) q++;
        if (*q != '"' && *q != '\'') continue;
        const char *value_end = strchr(q + 1, *q);
        if (!value_end) return NULL;
        char *value = xstrndup(q + 1, (size_t)(value_end - q - 1));
        xml_unescape(value);
        return value;
    }
    return NULL;
}

char *xml_child_text(const XmlElement *e, const char *name) {
    XmlElement child;
    if (!e->content || !xml_find(e->content, e->end, name, &child)) return NULL;
    return xml_text(&child);
}

char *xml_escape(const char *s) {
    Buf out = {0};
    for (; *s; s++) {
        switch (*s) {
        case '<': buf_puts(&out, "&lt;"); break;
        case '>': buf_puts(&out, "&gt;"); break;
        case '&': buf_puts(&out, "&amp;"); break;
        case '"': buf_puts(&out, "&quot;"); break;
        case '\'': buf_puts(&out, "&apos;"); break;
        default: buf_append(&out, s, 1);
        }
    }
    if (!out.data) return strdup("");
    return buf_cstr(&out);
}
