#pragma once
/* Just enough XML for UPnP: find elements by local name (namespace prefixes ignored), read their
 * text and attributes, unescape entities. Works on a NUL-terminated buffer without building a tree. */
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *start;   /* '<' of the start tag */
    const char *content; /* first byte after the start tag ('>' + 1); NULL for <x/> */
    const char *end;     /* the '<' of the matching end tag, or content for <x/> */
    const char *after;   /* first byte after the whole element */
} XmlElement;

/* Next element named `name` (local name) at or after from, before limit (NULL = end of string). */
bool xml_find(const char *from, const char *limit, const char *name, XmlElement *out);
/* The element's text, unescaped and trimmed. malloc'd; "" when empty. */
char *xml_text(const XmlElement *e);
/* Value of an attribute on the element's start tag, unescaped. malloc'd, NULL when absent. */
char *xml_attr(const XmlElement *e, const char *name);
/* Text of the first child element `name` inside e. malloc'd, NULL when absent. */
char *xml_child_text(const XmlElement *e, const char *name);
/* Replaces &lt; &gt; &amp; &quot; &apos; and numeric references, in place. */
void xml_unescape(char *s);
/* For building requests: s with < > & " ' escaped. malloc'd. */
char *xml_escape(const char *s);
