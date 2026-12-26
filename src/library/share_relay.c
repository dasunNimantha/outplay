#define _GNU_SOURCE /* strcasestr */
#include "share_relay.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "../core/util.h"
#include "vfs.h"

#define TAG "relay"
#define MAX_CLIENTS 8
#define CHUNK_BYTES (256 * 1024)
#define REQUEST_MAX 8192
#define REQUEST_TIMEOUT_SECONDS 10

struct ShareRelay {
    pthread_mutex_t lock;
    int users; /* the player, the accepting thread and one per client: the last one frees it */
    bool stopping;
    int listener;
    int clients[MAX_CLIENTS]; /* -1: free */
    char *url;
    char path[80];
};

typedef struct {
    ShareRelay *relay;
    int slot, socket;
} Client;

static void release(ShareRelay *relay) {
    pthread_mutex_lock(&relay->lock);
    bool last = --relay->users == 0;
    pthread_mutex_unlock(&relay->lock);
    if (!last) return;
    pthread_mutex_destroy(&relay->lock);
    free(relay->url);
    free(relay);
}

static bool send_all(int socket, const void *data, size_t length) {
    const char *bytes = data;
    while (length > 0) {
        ssize_t sent = send(socket, bytes, length, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return false;
        bytes += sent, length -= (size_t)sent;
    }
    return true;
}

static bool read_request(int socket, char *request, size_t size) {
    size_t length = 0;
    while (length + 1 < size) {
        ssize_t got = recv(socket, request + length, size - length - 1, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        length += (size_t)got;
        request[length] = 0;
        if (strstr(request, "\r\n\r\n")) return true;
    }
    return false;
}

/* The bytes asked for, [*first, *last]. False when the range lies outside the file. */
static bool requested_range(const char *request, int64_t file_size, int64_t *first, int64_t *last, bool *partial) {
    *first = 0, *last = file_size - 1, *partial = false;
    const char *header = strcasestr(request, "\r\nRange:");
    if (!header) return true;
    long long from = -1, to = -1;
    const char *range = header + strlen("\r\nRange:");
    while (*range == ' ') range++;
    if (sscanf(range, "bytes=-%lld", &to) == 1) from = to < file_size ? file_size - to : 0, to = -1;
    else if (sscanf(range, "bytes=%lld-%lld", &from, &to) < 1) return true;
    if (from < 0 || from >= file_size || (to >= 0 && to < from)) return false;
    *partial = true;
    *first = from;
    if (to >= 0 && to < file_size) *last = to;
    return true;
}

static void send_file(int socket, const ShareRelay *relay, VfsFile **file, int64_t first, int64_t last) {
    char *chunk = malloc(CHUNK_BYTES), error[160];
    bool reopened = false;
    while (chunk && first <= last) {
        int wanted = (int)MIN((int64_t)CHUNK_BYTES, last - first + 1);
        int got = *file ? vfs_pread(*file, chunk, wanted, first) : -1;
        if (got <= 0) {
            /* a long pause can outlast the server's patience with an idle connection */
            if (reopened) break;
            reopened = true;
            vfs_close(*file);
            *file = vfs_open(relay->url, error, sizeof error);
            if (!*file) LOGI(TAG, "the share didn't answer again: %s", error);
            continue;
        }
        reopened = false;
        if (!send_all(socket, chunk, (size_t)got)) break;
        first += got;
    }
    free(chunk);
}

static void answer(int socket, const ShareRelay *relay) {
    char request[REQUEST_MAX], method[8], path[256], headers[320], error[160];
    if (!read_request(socket, request, sizeof request) || sscanf(request, "%7s %255s", method, path) != 2) return;
    bool head_only = strcmp(method, "HEAD") == 0;
    if ((!head_only && strcmp(method, "GET") != 0) || strcmp(path, relay->path) != 0) {
        const char *not_found = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(socket, not_found, strlen(not_found));
        return;
    }
    VfsFile *file = vfs_open(relay->url, error, sizeof error);
    if (!file) {
        LOGI(TAG, "couldn't open the file: %s", error);
        const char *unavailable = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(socket, unavailable, strlen(unavailable));
        return;
    }
    int64_t size = vfs_size(file), first, last;
    bool partial;
    if (requested_range(request, size, &first, &last, &partial)) {
        char range[96] = "";
        if (partial) snprintf(range, sizeof range, "Content-Range: bytes %lld-%lld/%lld\r\n", (long long)first, (long long)last, (long long)size);
        snprintf(headers, sizeof headers,
                 "HTTP/1.1 %s\r\nContent-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\nContent-Length: %lld\r\n%s"
                 "Connection: close\r\n\r\n",
                 partial ? "206 Partial Content" : "200 OK", (long long)(last - first + 1), range);
        if (send_all(socket, headers, strlen(headers)) && !head_only) send_file(socket, relay, &file, first, last);
    } else {
        snprintf(headers, sizeof headers,
                 "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                 (long long)size);
        send_all(socket, headers, strlen(headers));
    }
    vfs_close(file);
}

static void *client_thread(void *arg) {
    Client client = *(Client *)arg;
    free(arg);
    answer(client.socket, client.relay);
    pthread_mutex_lock(&client.relay->lock);
    client.relay->clients[client.slot] = -1;
    pthread_mutex_unlock(&client.relay->lock);
    close(client.socket);
    release(client.relay);
    return NULL;
}

static void accept_client(ShareRelay *relay, int socket) {
    struct timeval timeout = {.tv_sec = REQUEST_TIMEOUT_SECONDS};
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    int slot = -1;
    pthread_mutex_lock(&relay->lock);
    for (int i = 0; i < MAX_CLIENTS && slot < 0 && !relay->stopping; i++)
        if (relay->clients[i] < 0) slot = i;
    if (slot >= 0) relay->clients[slot] = socket, relay->users++;
    pthread_mutex_unlock(&relay->lock);
    if (slot < 0) {
        close(socket);
        return;
    }
    Client *client = malloc(sizeof *client);
    *client = (Client){relay, slot, socket};
    pthread_t thread;
    if (pthread_create(&thread, NULL, client_thread, client) == 0) {
        pthread_detach(thread);
        return;
    }
    free(client);
    pthread_mutex_lock(&relay->lock);
    relay->clients[slot] = -1;
    pthread_mutex_unlock(&relay->lock);
    close(socket);
    release(relay);
}

static void *accept_thread(void *arg) {
    ShareRelay *relay = arg;
    for (;;) {
        int socket = accept4(relay->listener, NULL, NULL, SOCK_CLOEXEC);
        if (socket >= 0) {
            accept_client(relay, socket);
            continue;
        }
        if (errno == EINTR || errno == ECONNABORTED) continue;
        break; /* share_relay_stop shut the listener down */
    }
    close(relay->listener);
    release(relay);
    return NULL;
}

static bool random_token(char *hex, size_t size) {
    unsigned char bytes[16];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && read(fd, bytes, sizeof bytes) == (ssize_t)sizeof bytes;
    if (fd >= 0) close(fd);
    for (size_t i = 0; ok && i < sizeof bytes && i * 2 + 2 < size; i++) snprintf(hex + i * 2, 3, "%02x", bytes[i]);
    return ok;
}

ShareRelay *share_relay_start(const char *url, char *address, size_t address_size) {
    char token[33];
    if (!random_token(token, sizeof token)) return NULL;
    int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t length = sizeof local;
    if (listener < 0 || bind(listener, (struct sockaddr *)&local, sizeof local) != 0 || listen(listener, MAX_CLIENTS) != 0 ||
        getsockname(listener, (struct sockaddr *)&local, &length) != 0) {
        LOGI(TAG, "couldn't listen: %s", strerror(errno));
        if (listener >= 0) close(listener);
        return NULL;
    }
    ShareRelay *relay = calloc(1, sizeof *relay);
    pthread_mutex_init(&relay->lock, NULL);
    relay->users = 2;
    relay->listener = listener;
    for (int i = 0; i < MAX_CLIENTS; i++) relay->clients[i] = -1;
    relay->url = strdup(url);
    const char *dot = strrchr(url, '.');
    bool plain_extension = dot && strlen(dot) <= 6 && strspn(dot + 1, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == strlen(dot + 1);
    snprintf(relay->path, sizeof relay->path, "/%s/video%s", token, plain_extension ? dot : "");
    snprintf(address, address_size, "http://127.0.0.1:%d%s", ntohs(local.sin_port), relay->path);
    pthread_t thread;
    if (pthread_create(&thread, NULL, accept_thread, relay) != 0) {
        close(listener);
        relay->users = 1;
        release(relay);
        return NULL;
    }
    pthread_detach(thread);
    return relay;
}

void share_relay_stop(ShareRelay *relay) {
    if (!relay) return;
    pthread_mutex_lock(&relay->lock);
    relay->stopping = true;
    shutdown(relay->listener, SHUT_RDWR);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (relay->clients[i] >= 0) shutdown(relay->clients[i], SHUT_RDWR);
    pthread_mutex_unlock(&relay->lock);
    release(relay);
}
