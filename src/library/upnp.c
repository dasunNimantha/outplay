#define _GNU_SOURCE
#include "upnp.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../core/http.h"
#include "../core/url.h"
#include "../core/util.h"
#include "../core/xml.h"

#define SSDP_ADDRESS "239.255.255.250"
#define SSDP_PORT 1900
#define BROWSE_PAGE 200
#define BROWSE_LIMIT 10000 /* items per folder */

void upnp_server_free(UpnpServer *server) {
    free(server->name);
    free(server->control_url);
    *server = (UpnpServer){0};
}

/* Sends an SSDP search to target (the multicast group, or one host) and collects distinct LOCATIONs. */
static int ssdp_search(const struct sockaddr_in *target, int timeout_ms, char ***locations) {
    *locations = NULL;
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return 0;
    unsigned char ttl = 2;
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    static const char SEARCH[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\n"
                                 "ST: urn:schemas-upnp-org:device:MediaServer:1\r\n\r\n";
    /* UDP: a second copy covers a dropped first one */
    for (int i = 0; i < 2; i++) sendto(sock, SEARCH, sizeof SEARCH - 1, 0, (const struct sockaddr *)target, sizeof *target);
    int count = 0;
    int64_t deadline = mono_ms() + timeout_ms;
    for (int64_t now; (now = mono_ms()) < deadline;) {
        struct pollfd waiting = {.fd = sock, .events = POLLIN};
        if (poll(&waiting, 1, (int)(deadline - now)) <= 0) continue;
        char reply[2048];
        ssize_t got = recv(sock, reply, sizeof reply - 1, 0);
        if (got <= 0) continue;
        reply[got] = 0;
        char *save = NULL;
        for (char *line = strtok_r(reply, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
            if (strncasecmp(line, "LOCATION:", 9) != 0) continue;
            char *location = str_trim(line + 9);
            bool known = false;
            for (int i = 0; i < count; i++) known |= strcmp((*locations)[i], location) == 0;
            if (!known) {
                *locations = realloc(*locations, sizeof **locations * (size_t)(count + 1));
                (*locations)[count++] = strdup(location);
            }
        }
    }
    close(sock);
    return count;
}

int upnp_discover(int timeout_ms, char ***locations) {
    struct sockaddr_in group = {.sin_family = AF_INET, .sin_port = htons(SSDP_PORT)};
    inet_pton(AF_INET, SSDP_ADDRESS, &group.sin_addr);
    return ssdp_search(&group, timeout_ms, locations);
}

static void free_locations(char **locations, int count) {
    for (int i = 0; i < count; i++) free(locations[i]);
    free(locations);
}

bool upnp_find_server(const char *address, char **location, char *error, size_t error_size) {
    *location = NULL;
    UpnpServer server;
    if (str_istarts(address, "http://") || str_istarts(address, "https://")) {
        if (!upnp_describe(address, &server, NULL, error, error_size)) return false;
        upnp_server_free(&server);
        *location = strdup(address);
        return true;
    }
    char host[256];
    snprintf(host, sizeof host, "%.*s", (int)strcspn(address, ":/"), address);
    const char *port_text = address + strlen(host);
    int port = *port_text == ':' ? atoi(port_text + 1) : 0;
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *found = NULL;
    if (getaddrinfo(host, NULL, &hints, &found) != 0 || !found) {
        snprintf(error, error_size, "no computer called %s", host);
        return false;
    }
    struct sockaddr_in target = *(struct sockaddr_in *)found->ai_addr;
    freeaddrinfo(found);
    target.sin_port = htons(SSDP_PORT);
    char **locations;
    int count = ssdp_search(&target, 1500, &locations);
    for (int i = 0; i < count && !*location; i++)
        if (upnp_describe(locations[i], &server, NULL, error, error_size)) {
            upnp_server_free(&server);
            *location = strdup(locations[i]);
        }
    free_locations(locations, count);
    /* servers that don't answer a search sent to them alone: their usual description addresses */
    static const struct {
        int port;
        const char *path;
    } USUAL[] = {{32469, "/DeviceDescription.xml"}, {8200, "/rootDesc.xml"}};
    for (size_t i = 0; i < ARRAY_LEN(USUAL) && !*location; i++) {
        /* a port typed with the address is the server's: its usual paths are tried there */
        char *candidate = str_printf("http://%s:%d%s", host, port > 0 ? port : USUAL[i].port, USUAL[i].path);
        if (upnp_describe(candidate, &server, NULL, error, error_size)) {
            upnp_server_free(&server);
            *location = candidate;
        } else {
            free(candidate);
        }
    }
    if (!*location) snprintf(error, error_size, "no media server answered at %s", host);
    return *location != NULL;
}

bool upnp_parse_description(const char *xml, const char *location, UpnpServer *out) {
    *out = (UpnpServer){0};
    XmlElement device, service;
    if (!xml_find(xml, NULL, "device", &device)) return false;
    out->name = xml_child_text(&device, "friendlyName");
    for (const char *p = device.content; p && xml_find(p, device.end, "service", &service); p = service.after) {
        char *type = xml_child_text(&service, "serviceType");
        bool content_directory = type && strstr(type, ":ContentDirectory:");
        free(type);
        if (!content_directory) continue;
        char *control = xml_child_text(&service, "controlURL");
        XmlElement url_base;
        char *base = xml_find(xml, NULL, "URLBase", &url_base) ? xml_text(&url_base) : NULL;
        out->control_url = url_resolve(base && *base ? base : location, control);
        free(base);
        free(control);
        break;
    }
    if (!out->name) out->name = strdup("Media server");
    if (!out->control_url) {
        upnp_server_free(out);
        return false;
    }
    return true;
}

bool upnp_describe(const char *location, UpnpServer *out, const volatile int *cancel, char *error, size_t error_size) {
    Buf body = {0};
    HttpRequest request = {.timeout_ms = 4000, .max_bytes = 1 << 20, .cancel = cancel};
    bool ok = http_fetch(location, &request, &body, error, error_size);
    if (ok) {
        ok = upnp_parse_description(buf_cstr(&body), location, out);
        if (!ok) snprintf(error, error_size, "not a media server");
    }
    buf_free(&body);
    return ok;
}

long long upnp_parse_duration(const char *text) {
    if (!text) return -1;
    unsigned hours = 0, minutes = 0;
    double seconds = 0;
    if (sscanf(text, "%u:%u:%lf", &hours, &minutes, &seconds) != 3) return -1;
    return (long long)hours * 3600000LL + (long long)minutes * 60000LL + (long long)(seconds * 1000);
}

/* The best <res> of an item: the first one with an http URL. */
static char *item_resource(const XmlElement *item, long long *size, long long *duration, int *height) {
    XmlElement resource;
    for (const char *p = item->content; p && xml_find(p, item->end, "res", &resource); p = resource.after) {
        char *url = xml_text(&resource);
        if (strncmp(url, "http", 4) != 0) {
            free(url);
            continue;
        }
        char *size_text = xml_attr(&resource, "size");
        char *duration_text = xml_attr(&resource, "duration");
        char *resolution = xml_attr(&resource, "resolution");
        *size = size_text ? atoll(size_text) : -1;
        *duration = upnp_parse_duration(duration_text);
        unsigned width = 0, rows = 0;
        *height = resolution && sscanf(resolution, "%ux%u", &width, &rows) == 2 ? (int)rows : 0;
        free(size_text), free(duration_text), free(resolution);
        return url;
    }
    return NULL;
}

/* Appends up to max texts of child elements `name`, joined by separator. */
static void join_children(const XmlElement *element, const char *name, int max, const char *separator, Buf *out) {
    XmlElement child;
    int count = 0;
    for (const char *p = element->content; p && count < max && xml_find(p, element->end, name, &child); p = child.after) {
        char *text = xml_text(&child);
        if (*text) {
            if (out->len) buf_puts(out, separator);
            buf_puts(out, text);
            count++;
        }
        free(text);
    }
}

/* Poster, synopsis, "year · genres · director" and the first cast members, as Plex sends them. */
static void read_metadata(const XmlElement *element, Entry *entry) {
    entry->art = xml_child_text(element, "albumArtURI");
    /* a server's artwork is a web address; a path or frame: would make Outplay read files on the TV */
    if (entry->art && !str_istarts(entry->art, "http://") && !str_istarts(entry->art, "https://")) free(entry->art), entry->art = NULL;
    entry->synopsis = xml_child_text(element, "longDescription");
    if (!entry->synopsis || !*entry->synopsis) {
        free(entry->synopsis);
        char *description = xml_child_text(element, "description");
        /* Plex repeats the title as the short description: only keep a real one */
        entry->synopsis = description && *description && strcmp(description, entry->name) != 0 ? description : NULL;
        if (!entry->synopsis) free(description);
    }
    Buf facts = {0};
    char *date = xml_child_text(element, "date");
    if (date && strlen(date) >= 4) buf_printf(&facts, "%.4s", date);
    free(date);
    Buf genres = {0};
    join_children(element, "genre", 3, ", ", &genres);
    if (genres.len) {
        if (facts.len) buf_puts(&facts, "  ·  ");
        buf_puts(&facts, buf_cstr(&genres));
    }
    buf_free(&genres);
    char *director = xml_child_text(element, "creator");
    if (director && *director) {
        if (facts.len) buf_puts(&facts, "  ·  ");
        buf_puts(&facts, director);
    }
    free(director);
    entry->facts = facts.len ? buf_cstr(&facts) : NULL;
    if (!facts.len) buf_free(&facts);
    Buf cast = {0};
    join_children(element, "actor", 4, ", ", &cast);
    entry->cast = cast.len ? buf_cstr(&cast) : NULL;
    if (!cast.len) buf_free(&cast);
}

static void parse_didl(const char *didl, const char *control_url, EntryList *list) {
    XmlElement element;
    for (const char *p = didl; xml_find(p, NULL, "container", &element); p = element.after) {
        char *id = xml_attr(&element, "id");
        char *title = xml_child_text(&element, "title");
        char *child_count = xml_attr(&element, "childCount");
        if (id) {
            Entry *entry = entry_list_add(list, ENTRY_FOLDER, title ? title : id, id);
            entry->control_url = strdup(control_url);
            entry->child_count = child_count ? atoi(child_count) : -1;
            read_metadata(&element, entry);
        }
        free(id), free(title), free(child_count);
    }
    for (const char *p = didl; xml_find(p, NULL, "item", &element); p = element.after) {
        char *title = xml_child_text(&element, "title");
        char *upnp_class = xml_child_text(&element, "class");
        long long size = -1, duration = -1;
        int height = 0;
        char *url = item_resource(&element, &size, &duration, &height);
        bool video = upnp_class && strstr(upnp_class, "object.item.videoItem");
        bool audio = upnp_class && strstr(upnp_class, "object.item.audioItem");
        if (url && (video || audio)) {
            Entry *entry = entry_list_add(list, video ? ENTRY_VIDEO : ENTRY_AUDIO, title ? title : url, url);
            entry->size_bytes = size;
            entry->duration_ms = duration;
            entry->video_height = height;
            read_metadata(&element, entry);
        }
        free(title), free(upnp_class), free(url);
    }
}

bool upnp_parse_browse_response(const char *xml, const char *control_url, EntryList *list, int *returned, int *total) {
    XmlElement result, number;
    if (!xml_find(xml, NULL, "Result", &result)) return false;
    char *didl = xml_text(&result); /* the DIDL-Lite document arrives escaped inside Result */
    parse_didl(didl, control_url, list);
    free(didl);
    *returned = xml_find(xml, NULL, "NumberReturned", &number) ? atoi(number.content ? number.content : "0") : 0;
    *total = xml_find(xml, NULL, "TotalMatches", &number) ? atoi(number.content ? number.content : "0") : *returned;
    return true;
}

bool upnp_browse(const char *control_url, const char *object_id, EntryList *list, const volatile int *cancel, char *error,
                 size_t error_size) {
    char *escaped_id = xml_escape(object_id);
    bool ok = true;
    for (int start = 0; ok && start < BROWSE_LIMIT;) {
        char *body = str_printf(
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
            "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
            "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
            "<u:Browse xmlns:u=\"urn:schemas-upnp-org:service:ContentDirectory:1\">"
            "<ObjectID>%s</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag><Filter>*</Filter>"
            "<StartingIndex>%d</StartingIndex><RequestedCount>%d</RequestedCount><SortCriteria></SortCriteria>"
            "</u:Browse></s:Body></s:Envelope>",
            escaped_id, start, BROWSE_PAGE);
        HttpRequest request = {
            .post_body = body,
            .extra_headers = "Content-Type: text/xml; charset=\"utf-8\"\r\n"
                             "SOAPACTION: \"urn:schemas-upnp-org:service:ContentDirectory:1#Browse\"\r\n",
            .timeout_ms = 10000,
            .max_bytes = 16 << 20,
            .cancel = cancel};
        Buf response = {0};
        ok = http_fetch(control_url, &request, &response, error, error_size);
        int returned = 0, total = 0;
        if (ok && !upnp_parse_browse_response(buf_cstr(&response), control_url, list, &returned, &total)) {
            snprintf(error, error_size, "the server's reply couldn't be read");
            ok = false;
        }
        buf_free(&response);
        free(body);
        if (!ok || returned <= 0) break;
        start += returned;
        if (start >= total) break;
    }
    free(escaped_id);
    return ok;
}
