#define _GNU_SOURCE
#include "local.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include "../core/util.h"
#include "vfs.h"

static bool is_directory(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void read_trimmed(const char *path, char *out, size_t size) {
    out[0] = 0;
    char *text = file_read(path, NULL);
    if (text) snprintf(out, size, "%s", str_trim(text));
    free(text);
    size_t length = strlen(out);
    while (length && (out[length - 1] == ' ' || out[length - 1] == '\n')) out[--length] = 0;
}

void drive_display_name(const char *vendor, const char *model, char *out, size_t size) {
    char clean_vendor[64], clean_model[96];
    snprintf(clean_vendor, sizeof clean_vendor, "%s", vendor);
    snprintf(clean_model, sizeof clean_model, "%s", model);
    char *v = str_trim(clean_vendor), *m = str_trim(clean_model);
    for (size_t n = strlen(v); n && v[n - 1] == ' '; n--) v[n - 1] = 0;
    for (size_t n = strlen(m); n && m[n - 1] == ' '; n--) m[n - 1] = 0;
    /* generic and placeholder strings say nothing */
    static const char *const PLACEHOLDERS[] = {"Generic", "USB", "Mass", "VendorCo", "ProductCode", "USB DISK", "Disk"};
    for (size_t i = 0; i < ARRAY_LEN(PLACEHOLDERS); i++) {
        if (strcasecmp(v, PLACEHOLDERS[i]) == 0) *v = 0;
        if (strcasecmp(m, PLACEHOLDERS[i]) == 0) *m = 0;
    }
    if (*v && *m && strncasecmp(m, v, strlen(v)) != 0) snprintf(out, size, "%s %s", v, m);
    else snprintf(out, size, "%s", *m ? m : v);
}

void drive_card_name(const char *label, const char *vendor, const char *model, int64_t size_bytes, char *out, size_t size) {
    static const char *const DEFAULT_LABELS[] = {"New Volume", "NO NAME", "Untitled", "USB DISK", "Removable Disk", "UNTITLED"};
    char clean[96] = "";
    if (label) snprintf(clean, sizeof clean, "%s", label);
    char *trimmed = str_trim(clean);
    bool useful_label = *trimmed != 0;
    for (size_t i = 0; useful_label && i < ARRAY_LEN(DEFAULT_LABELS); i++) useful_label = strcasecmp(trimmed, DEFAULT_LABELS[i]) != 0;
    if (useful_label) {
        snprintf(out, size, "%s", trimmed);
        return;
    }
    drive_display_name(vendor ? vendor : "", model ? model : "", out, size);
    if (*out) return;
    if (size_bytes > 0) {
        /* sold sizes are round: 31.4 GB formatted reads as "32 GB" */
        static const int64_t SOLD[] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1000, 2000, 4000, 8000};
        int64_t gb = size_bytes / 1000000000;
        for (size_t i = 0; i < ARRAY_LEN(SOLD); i++)
            if (gb <= SOLD[i]) {
                if (SOLD[i] >= 1000) snprintf(out, size, "%lld TB USB drive", (long long)(SOLD[i] / 1000));
                else snprintf(out, size, "%lld GB USB drive", (long long)SOLD[i]);
                return;
            }
    }
    snprintf(out, size, "USB drive");
}

/* A folder that isn't a mount point (same device as its parent) is webOS's empty placeholder. */
static bool is_mount_point(const char *path) {
    struct stat self, parent;
    char *up = str_printf("%s/..", path);
    bool mounted = stat(path, &self) == 0 && stat(up, &parent) == 0 && self.st_dev != parent.st_dev;
    free(up);
    return mounted;
}

void local_add_drives(EntryList *list, const char *usb_root, const char *sys_block, const char *test_folder) {
    DIR *disks = opendir(usb_root);
    int drive_number = 0;
    while (disks) {
        struct dirent *disk = readdir(disks);
        if (!disk) break;
        if (disk->d_name[0] == '.') continue;
        char *disk_path = str_printf("%s/%s", usb_root, disk->d_name);
        DIR *partitions = opendir(disk_path);
        while (partitions) {
            struct dirent *partition = readdir(partitions);
            if (!partition) break;
            if (partition->d_name[0] == '.') continue;
            char *partition_path = str_printf("%s/%s", disk_path, partition->d_name);
            if (is_directory(partition_path)) {
                char vendor[64], model[96], name[128];
                char *vendor_path = str_printf("%s/%s/device/vendor", sys_block, disk->d_name);
                char *model_path = str_printf("%s/%s/device/model", sys_block, disk->d_name);
                read_trimmed(vendor_path, vendor, sizeof vendor);
                read_trimmed(model_path, model, sizeof model);
                free(vendor_path), free(model_path);
                drive_display_name(vendor, model, name, sizeof name);
                if (!name[0]) snprintf(name, sizeof name, drive_number ? "USB drive %d" : "USB drive", drive_number + 1);
                Entry *entry = entry_list_add(list, ENTRY_DRIVE, name, partition_path);
                entry->waiting = !is_mount_point(partition_path);
                struct statvfs fs;
                if (!entry->waiting && statvfs(partition_path, &fs) == 0) {
                    entry->size_bytes = (int64_t)fs.f_blocks * (int64_t)fs.f_frsize;
                    entry->free_bytes = (int64_t)fs.f_bavail * (int64_t)fs.f_frsize;
                }
                drive_number++;
            }
            free(partition_path);
        }
        if (partitions) closedir(partitions);
        free(disk_path);
    }
    if (disks) closedir(disks);
    if (test_folder && is_directory(test_folder)) {
        Entry *entry = entry_list_add(list, ENTRY_DRIVE, "TV storage", test_folder);
        struct statvfs fs;
        if (statvfs(test_folder, &fs) == 0) entry->free_bytes = (int64_t)fs.f_bavail * (int64_t)fs.f_frsize;
    }
}

static bool is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* The first existing "<prefix><suffix>" of the candidates, malloc'd; NULL when none. */
static char *first_existing(const char *prefix, const char *const *suffixes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        char *candidate = str_printf("%s%s", prefix, suffixes[i]);
        if (is_file(candidate)) return candidate;
        free(candidate);
    }
    return NULL;
}

/* Artwork the way Kodi and Plex libraries keep it: poster.jpg/folder.jpg/cover.jpg in a folder,
   <name>.jpg or <name>-poster.jpg next to a video. */
static char *folder_art(const char *folder) {
    static const char *const NAMES[] = {"/poster.jpg", "/folder.jpg", "/cover.jpg", "/poster.png", "/folder.png"};
    return first_existing(folder, NAMES, ARRAY_LEN(NAMES));
}

/* names: the folder's file names, read once, so a video's artwork is looked up without asking the
   file system (each question is a round trip on an SMB or NFS share). */
static const char *const ART_SUFFIXES[] = {"-poster.jpg", ".jpg", "-poster.png", ".png", "-thumb.jpg"};

static char *file_art(const char *folder, const char *name, const StrMap *names) {
    const char *dot = strrchr(name, '.');
    if (!dot) return NULL;
    for (size_t i = 0; i < ARRAY_LEN(ART_SUFFIXES); i++) {
        char *candidate = str_printf("%.*s%s", (int)(dot - name), name, ART_SUFFIXES[i]);
        bool found = strmap_has(names, candidate);
        char *path = found ? str_printf("%s/%s", folder, candidate) : NULL;
        free(candidate);
        if (found) return path;
    }
    return NULL;
}

/* Folders operating systems keep on drives for themselves. */
static bool is_system_folder(const char *name) {
    static const char *const NAMES[] = {"System Volume Information", "$RECYCLE.BIN", "RECYCLER", "lost+found", "LOST.DIR",
                                        "Android", "FOUND.000"};
    for (size_t i = 0; i < ARRAY_LEN(NAMES); i++)
        if (strcasecmp(name, NAMES[i]) == 0) return true;
    return false;
}

/* The name without its extension, malloc'd. */
static char *base_name(const char *name) {
    const char *dot = strrchr(name, '.');
    return xstrndup(name, dot ? (size_t)(dot - name) : strlen(name));
}

/* Named by a camera or phone: a photo beside a video of that name is one too (iPhone Live Photos). */
static bool is_camera_name(const char *name) {
    static const char *const PREFIXES[] = {"IMG_", "DSC", "PXL_"};
    for (size_t i = 0; i < ARRAY_LEN(PREFIXES); i++)
        if (strncasecmp(name, PREFIXES[i], strlen(PREFIXES[i])) == 0) return true;
    return false;
}

/* Artwork of the folder's videos and songs, which they show instead of being listed as photos: what
   file_art finds, and poster/folder/cover/fanart in a folder that has any. */
static bool is_artwork(const char *name, const StrMap *media_bases) {
    if (!media_bases->count) return false;
    static const char *const FOLDER_ART[] = {"poster", "folder", "cover", "fanart"};
    char *base = base_name(name);
    bool artwork = false;
    for (size_t i = 0; i < ARRAY_LEN(FOLDER_ART) && !artwork; i++) artwork = strcasecmp(base, FOLDER_ART[i]) == 0;
    free(base);
    for (size_t i = 0; i < ARRAY_LEN(ART_SUFFIXES) && !artwork; i++) {
        if (!str_ends(name, ART_SUFFIXES[i]) || (ART_SUFFIXES[i][0] == '.' && is_camera_name(name))) continue;
        char *media_base = xstrndup(name, strlen(name) - strlen(ART_SUFFIXES[i]));
        artwork = strmap_has(media_bases, media_base);
        free(media_base);
    }
    return artwork;
}

/* What a folder holds, read from the disk or (vfs.h) from a share. */
typedef struct {
    char *name;
    bool is_folder, is_file;
    int64_t size, mtime;
} FolderItem;

static bool read_folder(const char *path, FolderItem **items, int *count, char *error, size_t error_size) {
    *items = NULL, *count = 0;
    if (vfs_is_remote(path)) {
        VfsEntry *entries;
        int entry_count;
        if (!vfs_list(path, &entries, &entry_count, error, error_size)) return false;
        *items = calloc((size_t)entry_count + 1, sizeof **items);
        for (int i = 0; i < entry_count; i++)
            (*items)[(*count)++] = (FolderItem){entries[i].name, entries[i].is_folder, !entries[i].is_folder, entries[i].size,
                                                entries[i].mtime};
        for (int i = 0; i < entry_count; i++) entries[i].name = NULL; /* now the items' */
        vfs_entries_free(entries, entry_count);
        return true;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        snprintf(error, error_size, "%s", strerror(errno));
        return false;
    }
    int capacity = 0;
    for (struct dirent *item; (item = readdir(dir));) {
        if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0) continue;
        char *child = str_printf("%s/%s", path, item->d_name);
        struct stat st;
        if (stat(child, &st) == 0) {
            if (*count == capacity) capacity = capacity ? capacity * 2 : 64, *items = realloc(*items, sizeof **items * (size_t)capacity);
            (*items)[(*count)++] = (FolderItem){strdup(item->d_name), S_ISDIR(st.st_mode), S_ISREG(st.st_mode), (int64_t)st.st_size,
                                                (int64_t)st.st_mtime};
        }
        free(child);
    }
    closedir(dir);
    return true;
}

/* An album's cover in the folder itself (cover.jpg, folder.jpg...), from its file names. */
static char *album_cover(const char *path, const StrMap *names) {
    static const char *const NAMES[] = {"cover.jpg", "folder.jpg", "poster.jpg", "Cover.jpg", "Folder.jpg", "cover.png", "folder.png"};
    for (size_t i = 0; i < ARRAY_LEN(NAMES); i++)
        if (strmap_has(names, NAMES[i])) return str_printf("%s/%s", path, NAMES[i]);
    return NULL;
}

bool local_list(const char *location, EntryList *list, char *error, size_t error_size) {
    FolderItem *items;
    int count;
    if (!read_folder(location, &items, &count, error, error_size)) return false;
    bool remote = vfs_is_remote(location);
    /* joined with one slash: a share's top folder ends with one ("smb://id/") */
    char *path = xstrndup(location, strlen(location) - (str_ends(location, "/") ? 1 : 0));
    char *cover = NULL; /* an album's cover.jpg / folder.jpg, for its songs */
    bool cover_checked = false;
    StrMap names = {0};
    StrMap media_bases = {0}; /* the folder's videos and songs, without extensions */
    for (int i = 0; i < count; i++) {
        strmap_put(&names, items[i].name, NULL);
        MediaType type = media_type_of(items[i].name);
        if (type == MEDIA_VIDEO || type == MEDIA_AUDIO) {
            char *base = base_name(items[i].name);
            strmap_put(&media_bases, base, NULL);
            free(base);
        }
    }
    for (int i = 0; i < count; i++) {
        const FolderItem *item = &items[i];
        if (item->name[0] == '.' || is_system_folder(item->name)) continue;
        char *child = str_printf("%s/%s", path, item->name);
        if (item->is_folder) {
            Entry *entry = entry_list_add(list, ENTRY_FOLDER, item->name, child);
            /* a share's subfolders would each cost a listing: they keep the plain folder picture */
            if (!remote) entry->art = folder_art(child);
        } else if (item->is_file) {
            MediaType type = media_type_of(item->name);
            if (type == MEDIA_PHOTO && is_artwork(item->name, &media_bases)) type = MEDIA_NONE;
            if (type != MEDIA_NONE) {
                static const EntryKind KINDS[] = {[MEDIA_VIDEO] = ENTRY_VIDEO, [MEDIA_AUDIO] = ENTRY_AUDIO, [MEDIA_PHOTO] = ENTRY_PHOTO,
                                                  [MEDIA_DOCUMENT] = ENTRY_DOCUMENT};
                Entry *entry = entry_list_add(list, KINDS[type], item->name, child);
                entry->size_bytes = item->size;
                /* a photo is its own picture (thumbnailed like a still); a PDF shows its first page */
                entry->art = type == MEDIA_VIDEO || type == MEDIA_AUDIO ? file_art(path, item->name, &names) : NULL;
                if (!entry->art && type == MEDIA_AUDIO) {
                    if (!cover_checked) cover = album_cover(path, &names), cover_checked = true;
                    entry->art = xstrdup(cover);
                }
                /* no picture next to it: a still from the file itself (images.h "frame:") */
                if (!entry->art) entry->art = str_printf("frame:%s|%lld|%lld", child, (long long)item->mtime, (long long)item->size);
            }
        }
        free(child);
    }
    for (int i = 0; i < count; i++) free(items[i].name);
    free(items);
    free(path);
    strmap_free(&names, NULL);
    strmap_free(&media_bases, NULL);
    free(cover);
    entry_list_sort(list);
    return true;
}
