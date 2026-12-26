#include "sources.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../third_party/cJSON.h"
#include "../core/util.h"

static const char *const TYPE_KEYS[SOURCE_PROTOCOL_COUNT] = {"dlna", "smb", "nfs"};
/* The JSON key the path is saved under, per protocol. */
static const char *const PATH_KEYS[SOURCE_PROTOCOL_COUNT] = {NULL, "share", "export"};

static char *json_string(const cJSON *object, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) && item->valuestring[0] ? strdup(item->valuestring) : NULL;
}

void sources_load(const char *path, NetSourceList *out) {
    *out = (NetSourceList){0};
    char *text = file_read(path, NULL);
    cJSON *root = text ? cJSON_Parse(text) : NULL;
    free(text);
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "sources")) {
        char *type = json_string(item, "type");
        int protocol = -1;
        for (int i = 0; type && i < SOURCE_PROTOCOL_COUNT; i++)
            if (strcmp(type, TYPE_KEYS[i]) == 0) protocol = i;
        free(type);
        if (protocol < 0) continue;
        NetSource source = {
            .protocol = (SourceProtocol)protocol,
            .name = json_string(item, "name"),
            .host = json_string(item, protocol == SOURCE_DLNA ? "url" : "host"),
            .path = PATH_KEYS[protocol] ? json_string(item, PATH_KEYS[protocol]) : NULL,
            .user = json_string(item, "user"),
            .password = json_string(item, "password"),
        };
        if (source.host) sources_append(out, &source);
        net_source_free(&source);
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "servers")) {
        if (!cJSON_IsString(item) || !item->valuestring[0]) continue;
        NetSource source = {.protocol = SOURCE_DLNA, .host = item->valuestring};
        sources_append(out, &source);
    }
    cJSON_Delete(root);
}

static void add_string(cJSON *object, const char *key, const char *value) {
    if (key && value && value[0]) cJSON_AddStringToObject(object, key, value);
}

bool sources_save(const char *path, const NetSourceList *list) {
    cJSON *root = cJSON_CreateObject();
    cJSON *array = cJSON_AddArrayToObject(root, "sources");
    for (int i = 0; i < list->count; i++) {
        const NetSource *source = &list->items[i];
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "type", TYPE_KEYS[source->protocol]);
        add_string(item, "name", source->name);
        add_string(item, source->protocol == SOURCE_DLNA ? "url" : "host", source->host);
        add_string(item, PATH_KEYS[source->protocol], source->path);
        add_string(item, "user", source->user);
        add_string(item, "password", source->password);
        cJSON_AddItemToArray(array, item);
    }
    char *text = cJSON_Print(root);
    bool ok = text && file_write_atomic(path, text, strlen(text));
    if (ok) chmod(path, 0600); /* it holds share passwords */
    free(text);
    cJSON_Delete(root);
    return ok;
}

static char *nonempty_copy(const char *text) { return text && text[0] ? strdup(text) : NULL; }

NetSource net_source_copy(const NetSource *source) {
    return (NetSource){
        .protocol = source->protocol,
        .name = nonempty_copy(source->name),
        .host = nonempty_copy(source->host),
        .path = nonempty_copy(source->path),
        .user = nonempty_copy(source->user),
        .password = nonempty_copy(source->password),
    };
}

void net_source_free(NetSource *source) {
    free(source->name), free(source->host), free(source->path), free(source->user), free(source->password);
    *source = (NetSource){0};
}

void sources_append(NetSourceList *list, const NetSource *source) {
    list->items = realloc(list->items, sizeof *list->items * (size_t)(list->count + 1));
    list->items[list->count++] = net_source_copy(source);
}

void sources_replace(NetSourceList *list, int index, const NetSource *source) {
    if (index < 0 || index >= list->count) return;
    NetSource copy = net_source_copy(source);
    net_source_free(&list->items[index]);
    list->items[index] = copy;
}

void sources_remove(NetSourceList *list, int index) {
    if (index < 0 || index >= list->count) return;
    net_source_free(&list->items[index]);
    memmove(&list->items[index], &list->items[index + 1], sizeof *list->items * (size_t)(list->count - index - 1));
    list->count--;
}

void sources_free(NetSourceList *list) {
    for (int i = 0; i < list->count; i++) net_source_free(&list->items[i]);
    free(list->items);
    *list = (NetSourceList){0};
}

const char *source_protocol_name(SourceProtocol protocol) {
    static const char *const NAMES[SOURCE_PROTOCOL_COUNT] = {"DLNA", "SMB", "NFS"};
    return protocol < SOURCE_PROTOCOL_COUNT ? NAMES[protocol] : "";
}

void net_source_id(const NetSource *source, char *out, size_t size) {
    char *key = str_printf("%d|%s|%s|%s", source->protocol, source->host ? source->host : "", source->path ? source->path : "",
                           source->user ? source->user : "");
    snprintf(out, size, "%s-%08x", TYPE_KEYS[source->protocol], (unsigned)(fnv1a64(key) & 0xFFFFFFFFu));
    free(key);
}

/* "192.168.1.20:32469" from "http://192.168.1.20:32469/DeviceDescription.xml". */
static void url_authority(const char *url, char *out, size_t size) {
    const char *start = strstr(url, "://");
    start = start ? start + 3 : url;
    snprintf(out, size, "%.*s", (int)strcspn(start, "/"), start);
}

void net_source_address(const NetSource *source, char *out, size_t size) {
    const char *host = source->host ? source->host : "";
    const char *path = source->path ? source->path : "";
    switch (source->protocol) {
    case SOURCE_DLNA: url_authority(host, out, size); break;
    case SOURCE_SMB: snprintf(out, size, "%s/%s", host, path); break;
    case SOURCE_NFS: snprintf(out, size, "%s:%s", host, path); break;
    default: snprintf(out, size, "%s", host); break;
    }
}

void net_source_label(const NetSource *source, char *out, size_t size) {
    if (source->name && source->name[0]) {
        snprintf(out, size, "%s", source->name);
        return;
    }
    const char *host = source->host ? source->host : "";
    const char *path = source->path ? source->path : "";
    const char *last = strrchr(path, '/');
    const char *folder = last && last[1] ? last + 1 : path;
    if (source->protocol == SOURCE_DLNA) {
        char authority[128];
        url_authority(host, authority, sizeof authority);
        snprintf(out, size, "%.*s", (int)strcspn(authority, ":"), authority);
    } else if (folder[0]) {
        snprintf(out, size, "%s on %s", folder, host);
    } else {
        snprintf(out, size, "%s", host);
    }
}

char *shell_quote(const char *text) {
    Buf quoted = {0};
    buf_puts(&quoted, "'");
    for (const char *p = text ? text : ""; *p; p++) {
        if (*p == '\'') buf_puts(&quoted, "'\\''");
        else buf_append(&quoted, p, 1);
    }
    buf_puts(&quoted, "'");
    return buf_cstr(&quoted); /* the buffer is the string */
}

/* cifs reads ",," in a password as one comma. */
static char *smb_credentials(const NetSource *source) {
    if (!source->user || !source->user[0]) return strdup("username=guest,password=");
    Buf options = {0};
    buf_printf(&options, "username=%s,password=", source->user);
    for (const char *p = source->password ? source->password : ""; *p; p++) buf_append(&options, *p == ',' ? ",," : p, *p == ',' ? 2 : 1);
    char *text = strdup(buf_cstr(&options));
    buf_free(&options);
    return text;
}

static bool has_any(const char *text, const char *characters) {
    for (const char *p = text ? text : ""; *p; p++)
        if ((unsigned char)*p < 0x20 || strchr(characters, *p)) return true;
    return false;
}

bool net_source_check(const NetSource *source, char *problem, size_t size) {
    if (source->protocol == SOURCE_DLNA) return true;
    if (has_any(source->host, ", /\\\"'")) {
        snprintf(problem, size, "A server name can't contain commas, spaces, slashes or quotes");
        return false;
    }
    if (source->protocol == SOURCE_SMB && has_any(source->user, ",")) {
        snprintf(problem, size, "A user name can't contain a comma");
        return false;
    }
    return true;
}

char *share_mount_script(const NetSource *source, const char *mount_dir) {
    char problem[96];
    if (!net_source_check(source, problem, sizeof problem)) return str_printf("printf 'error\\t%%s\\n' %s\nexit 0\n", "'bad name'");
    char *dir = shell_quote(mount_dir), *host = shell_quote(source->host);
    char *path = shell_quote(source->path ? source->path : "");
    Buf script = {0};
    buf_printf(&script,
               "D=%s; H=%s\n"
               "if awk -v d=\"$D\" '$2==d{f=1}END{exit !f}' /proc/mounts; then echo ok; exit 0; fi\n"
               "mkdir -p \"$D\" || { printf 'error\\tno folder to mount on\\n'; exit 0; }\n"
               /* the kernel needs an address; without mount.cifs or mount.nfs nobody resolves names for it */
               "A=$(getent ahostsv4 \"$H\" 2>/dev/null | awk 'NR==1{print $1}')\n"
               "UNKNOWN=; [ -n \"$A\" ] || { A=$H; case \"$H\" in *:*) ;; *[!0-9.]*) UNKNOWN='Can not resolve the name. ' ;; esac; }\n"
               "try() { E=$(timeout 20 mount \"$@\" 2>&1); r=$?; [ $r -eq 124 ] && E=\"$E timed out\"; return $r; }\n",
               dir, host);
    if (source->protocol == SOURCE_SMB) {
        char *credentials = smb_credentials(source);
        char *quoted = shell_quote(credentials);
        /* utf8 names need the kernel's nls_utf8, which a TV kernel may lack: then without it.
           rsize: with the kernel's 4 MB default, decrypting one reply from a server that encrypts
           (SMB3) needs a large contiguous block the TV's fragmented memory often lacks; the reply
           is then dropped and the read waits for ever. soft and echo_interval make a lost reply
           fail the read instead of hanging the player. */
        buf_printf(&script,
                   "U=%s; O=ro,soft,echo_interval=10,rsize=1048576,noserverino\n"
                   "try -t cifs \"//$H/\"%s \"$D\" -o \"$O,$U,ip=$A,iocharset=utf8\" || "
                   /* not again after a refused login: that only doubles the failed attempts on the server */
                   "{ case \"$E\" in *read-only*|*ermission*) false ;; *) try -t cifs \"//$H/\"%s \"$D\" -o \"$O,$U,ip=$A\" ;; esac; }\n",
                   quoted, path, path);
        free(quoted), free(credentials);
    } else {
        /* soft: a server that goes away makes reads fail instead of hanging the player */
        buf_printf(&script,
                   "try -t nfs \"$A:\"%s \"$D\" -o \"ro,soft,timeo=100,retrans=2,vers=4.1,addr=$A\" || "
                   "try -t nfs \"$A:\"%s \"$D\" -o \"ro,soft,timeo=100,retrans=2,vers=3,nolock,proto=tcp,mountproto=tcp,addr=$A,mountaddr=$A\"\n",
                   path, path);
    }
    buf_puts(&script,
             "if [ $? -eq 0 ]; then echo ok; else rmdir \"$D\" 2>/dev/null\n"
             "  K=$(dmesg | tail -n 8 | grep -iE 'cifs|nfs' | tr '\\n' ' ')\n"
             "  printf 'error\\t%s%s %s\\n' \"$UNKNOWN\" \"$(printf %s \"$E\" | tr '\\n' ' ')\" \"$K\"; fi\n"
             "exit 0\n");
    char *text = strdup(buf_cstr(&script));
    buf_free(&script);
    free(dir), free(host), free(path);
    return text;
}

char *share_release_script(const char *root_dir) {
    char *root = shell_quote(root_dir);
    char *script = str_printf("R=%s\n"
                              /* a mount still starting would finish after this and outlive the app */
                              "pkill -f \"mount .*$R/\" 2>/dev/null && sleep 0.3\n"
                              "for m in $(awk -v r=\"$R/\" 'index($2,r)==1{print $2}' /proc/mounts); do umount -l \"$m\"; rmdir \"$m\" 2>/dev/null; done\n"
                              "exit 0\n",
                              root);
    free(root);
    return script;
}

static bool mentions(const char *text, const char *const *needles) {
    for (; *needles; needles++)
        if (strstr(text, *needles)) return true;
    return false;
}

void share_error_text(const char *output, SourceProtocol protocol, const char *host, char *out, size_t size) {
    static const char *const REFUSED[] = {"= -13", "Permission denied", "read-only", "access denied", "LOGON_FAILURE",
                                          "ACCESS_DENIED", "ACCES", "AUTH", NULL};
    static const char *const MISSING[] = {"= -2", "BAD_NETWORK_NAME", "No such file", "does not exist", "NOENT",
                                          "OBJECT_NAME_NOT_FOUND", NULL};
    static const char *const NO_SERVICE[] = {"= -111", "Connection refused", NULL};
    static const char *const SILENT[] = {"timed out", "= -110", "= -112", "= -113", "No route", "Host is down", "TIMEOUT",
                                         "Failed to connect", "unreachable", NULL};
    static const char *const MISMATCH[] = {"= -95", "= -22", "not supported", "Invalid argument", "bad option", NULL};
    static const char *const UNKNOWN_NAME[] = {"Can not resolv", NULL}; /* libsmb2, libnfs ("resolv") and the mount script */
    bool smb = protocol == SOURCE_SMB;
    if (mentions(output, UNKNOWN_NAME))
        snprintf(out, size, "Couldn't find a server called %.80s. Try its IP address instead.", host);
    else if (mentions(output, REFUSED))
        /* an NFS server lets non-root clients (ports above 1023) in only with the export's insecure option */
        snprintf(out, size, smb ? "The server refused the user name or password"
                                : "The server doesn't let this TV in (the export may need the insecure option)");
    else if (mentions(output, MISSING))
        snprintf(out, size, smb ? "The server has no share with that name" : "The server has no export at that path");
    else if (mentions(output, NO_SERVICE))
        snprintf(out, size, smb ? "That computer isn't sharing files over SMB" : "That computer isn't running an NFS server");
    else if (mentions(output, SILENT))
        snprintf(out, size, "The server didn't answer");
    else if (mentions(output, MISMATCH))
        snprintf(out, size, smb ? "The server and the TV couldn't agree on an SMB version" : "The server and the TV couldn't agree on an NFS version");
    else
        snprintf(out, size, "Couldn't connect (%.80s)", output && output[0] ? output : "no answer");
}
