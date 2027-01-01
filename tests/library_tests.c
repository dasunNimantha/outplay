/* Host tests for the browser's library: XML, UPnP parsing, URLs, sorting, local listing, resume points. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/core/resume.h"
#include "../src/core/url.h"
#include "../src/core/util.h"
#include "../src/core/xml.h"
#include "../src/library/entries.h"
#include "../src/library/hidden.h"
#include "../src/library/local.h"
#include "../src/library/lyrics.h"
#include "../src/library/sources.h"
#include "../src/library/upnp.h"

static int failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

#define CHECK_STR(actual, expected)                                                                            \
    do {                                                                                                       \
        const char *actual_value = (actual);                                                                   \
        if (!actual_value || strcmp(actual_value, (expected)) != 0) {                                          \
            fprintf(stderr, "%s:%d: got \"%s\", expected \"%s\"\n", __FILE__, __LINE__, actual_value ? actual_value : "(null)", (expected)); \
            failures++;                                                                                        \
        }                                                                                                      \
    } while (0)

static void test_folder_id(void) {
    char *id = folder_id("/tmp/usb/sda/sda1/Films/Old");
    CHECK_STR(id, "usb:/Films/Old"); /* the drive is sdb after the next plugging */
    free(id);
    id = folder_id("/tmp/usb/sda/sda1");
    CHECK_STR(id, "usb:");
    free(id);
    id = folder_id("smb://ab12/"); /* a share's top folder needs its slash */
    CHECK_STR(id, "smb://ab12/");
    free(id);

    char root[] = "/tmp/outplay-usb-XXXXXX";
    CHECK(mkdtemp(root) != NULL);
    char path[256], music[256];
    const char *folders[] = {"/sda", "/sda/sda1", "/sdb", "/sdb/sdb1", "/sdb/sdb1/Music"};
    for (int i = 0; i < 5; i++) {
        snprintf(path, sizeof path, "%s%s", root, folders[i]);
        CHECK(mkdir(path, 0755) == 0);
    }
    snprintf(music, sizeof music, "%s/sdb/sdb1/Music", root);
    char *found = folder_from_id("usb:/Music", root); /* on the drive that has it */
    CHECK_STR(found, music);
    free(found);
    CHECK(folder_from_id("usb:/Gone", root) == NULL);
    found = folder_from_id("/tmp/net/x/Music", root);
    CHECK_STR(found, "/tmp/net/x/Music");
    free(found);
    for (int i = 4; i >= 0; i--) snprintf(path, sizeof path, "%s%s", root, folders[i]), rmdir(path);
    rmdir(root);
}

static void test_hidden_folders(void) {
    char path[] = "/tmp/outplay-hidden-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    CHECK(write(fd, "not json", 8) == 8); /* a damaged file: nothing hidden */
    close(fd);
    hidden_open(path);
    CHECK(hidden_count() == 0 && !hidden_has("/tmp/net/nas/Private"));
    hidden_set("/tmp/net/nas/Private", true);
    hidden_set("/tmp/net/nas/Private", true); /* once */
    hidden_set("/tmp/usb/sda/sda1/System", true);
    CHECK(hidden_count() == 2);
    hidden_close();
    hidden_open(path); /* kept */
    CHECK(hidden_has("/tmp/net/nas/Private") && hidden_has("/tmp/usb/sdb/sdb1/System"));
    CHECK(!hidden_has("/tmp/net/nas/Private/Sub") && !hidden_has("/tmp/net/nas"));
    hidden_set("/tmp/net/nas/Private", false);
    CHECK(hidden_count() == 1 && !hidden_has("/tmp/net/nas/Private"));
    hidden_close();
    CHECK(!hidden_has("/tmp/usb/sdb/sdb1/System"));
    unlink(path);
}

static void test_entry_list_remove(void) {
    EntryList list = {0};
    entry_list_add(&list, ENTRY_FOLDER, "a", "/a");
    entry_list_add(&list, ENTRY_FOLDER, "b", "/b");
    entry_list_add(&list, ENTRY_AUDIO, "c", "/c");
    entry_list_remove(&list, 1);
    CHECK(list.count == 2 && strcmp(list.items[1].name, "c") == 0);
    entry_list_remove(&list, 1);
    entry_list_remove(&list, 0);
    CHECK(list.count == 0);
    entry_list_free(&list);
}

static void test_xml(void) {
    const char *doc = "<?xml version=\"1.0\"?><a:root xmlns:a=\"x\"><item id=\"1&amp;2\">one &lt;b&gt;</item>"
                      "<item id='two'><item>nested</item>tail</item><empty/></a:root>";
    XmlElement root, first, second, empty;
    CHECK(xml_find(doc, NULL, "root", &root));
    CHECK(xml_find(root.content, root.end, "item", &first));
    char *text = xml_text(&first), *id = xml_attr(&first, "id");
    CHECK_STR(text, "one <b>");
    CHECK_STR(id, "1&2");
    free(text), free(id);
    CHECK(xml_find(first.after, root.end, "item", &second));
    id = xml_attr(&second, "id");
    CHECK_STR(id, "two");
    free(id);
    text = xml_text(&second);
    CHECK_STR(text, "<item>nested</item>tail");
    free(text);
    CHECK(xml_find(second.after, root.end, "empty", &empty) && empty.content == NULL);
    char unicode[] = "caf&#233; &#x263A;";
    xml_unescape(unicode);
    CHECK_STR(unicode, "caf\xC3\xA9 \xE2\x98\xBA");
    char *escaped = xml_escape("a<b>&\"'");
    CHECK_STR(escaped, "a&lt;b&gt;&amp;&quot;&apos;");
    free(escaped);
}

static void test_url_resolve(void) {
    char *url = url_resolve("http://172.16.1.5:8200/rootDesc.xml", "/ctl/ContentDir");
    CHECK_STR(url, "http://172.16.1.5:8200/ctl/ContentDir");
    free(url);
    url = url_resolve("http://host:32469/dev/desc.xml?x=1", "control.xml");
    CHECK_STR(url, "http://host:32469/dev/control.xml");
    free(url);
    url = url_resolve("http://host:1234", "ctl");
    CHECK_STR(url, "http://host:1234/ctl");
    free(url);
    url = url_resolve("http://host/a", "https://other/b");
    CHECK_STR(url, "https://other/b");
    free(url);
}

static const char MINIDLNA_DESCRIPTION[] =
    "<?xml version=\"1.0\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\"><specVersion><major>1</major></specVersion>"
    "<device><deviceType>urn:schemas-upnp-org:device:MediaServer:1</deviceType>"
    "<friendlyName>Outplay test server</friendlyName><serviceList>"
    "<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType>"
    "<controlURL>/ctl/ConnectionMgr</controlURL></service>"
    "<service><serviceType>urn:schemas-upnp-org:service:ContentDirectory:1</serviceType>"
    "<controlURL>/ctl/ContentDir</controlURL></service></serviceList></device></root>";

static const char PLEX_DESCRIPTION[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?><root xmlns=\"urn:schemas-upnp-org:device-1-0\">"
    "<URLBase>http://192.168.1.20:32469/</URLBase><device><friendlyName>Plex Media Server: nas</friendlyName>"
    "<serviceList><service><serviceType>urn:schemas-upnp-org:service:ContentDirectory:1</serviceType>"
    "<controlURL>ContentDirectory/control.xml</controlURL></service></serviceList></device></root>";

static void test_description(void) {
    UpnpServer server;
    CHECK(upnp_parse_description(MINIDLNA_DESCRIPTION, "http://172.16.1.50:8200/rootDesc.xml", &server));
    CHECK_STR(server.name, "Outplay test server");
    CHECK_STR(server.control_url, "http://172.16.1.50:8200/ctl/ContentDir");
    upnp_server_free(&server);
    CHECK(upnp_parse_description(PLEX_DESCRIPTION, "http://192.168.1.20:32469/DeviceDescription.xml", &server));
    CHECK_STR(server.name, "Plex Media Server: nas");
    CHECK_STR(server.control_url, "http://192.168.1.20:32469/ContentDirectory/control.xml");
    upnp_server_free(&server);
    CHECK(!upnp_parse_description("<root><device><friendlyName>No CD</friendlyName></device></root>", "http://x/", &server));
}

static const char BROWSE_RESPONSE[] =
    "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\"><s:Body>"
    "<u:BrowseResponse xmlns:u=\"urn:schemas-upnp-org:service:ContentDirectory:1\"><Result>"
    "&lt;DIDL-Lite xmlns=&quot;urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/&quot; "
    "xmlns:dc=&quot;http://purl.org/dc/elements/1.1/&quot; xmlns:upnp=&quot;urn:schemas-upnp-org:metadata-1-0/upnp/&quot;&gt;"
    "&lt;container id=&quot;64$0&quot; parentID=&quot;64&quot; restricted=&quot;1&quot; childCount=&quot;12&quot;&gt;"
    "&lt;dc:title&gt;Friends &amp;amp; Co&lt;/dc:title&gt;&lt;upnp:class&gt;object.container.storageFolder&lt;/upnp:class&gt;"
    "&lt;/container&gt;"
    "&lt;item id=&quot;64$1&quot; parentID=&quot;64&quot; restricted=&quot;1&quot;&gt;&lt;dc:title&gt;test.mkv&lt;/dc:title&gt;"
    "&lt;dc:creator&gt;Len Wiseman&lt;/dc:creator&gt;&lt;dc:date&gt;2025-06-04&lt;/dc:date&gt;"
    "&lt;upnp:actor&gt;Ana de Armas&lt;/upnp:actor&gt;&lt;upnp:actor&gt;Keanu Reeves&lt;/upnp:actor&gt;"
    "&lt;upnp:genre&gt;Action&lt;/upnp:genre&gt;&lt;upnp:genre&gt;Thriller&lt;/upnp:genre&gt;"
    "&lt;upnp:albumArtURI dlna:profileID=&quot;JPEG_MED&quot;&gt;http://172.16.1.50:8200/art/1.jpg&lt;/upnp:albumArtURI&gt;"
    "&lt;dc:description&gt;test.mkv&lt;/dc:description&gt;"
    "&lt;upnp:longDescription&gt;An assassin trained in the traditions of the Ruska Roma.&lt;/upnp:longDescription&gt;"
    "&lt;upnp:class&gt;object.item.videoItem&lt;/upnp:class&gt;"
    "&lt;res size=&quot;70789747&quot; duration=&quot;0:03:00.042&quot; resolution=&quot;3840x2160&quot; "
    "protocolInfo=&quot;http-get:*:video/x-matroska:*&quot;&gt;http://172.16.1.50:8200/MediaItems/22.mkv&lt;/res&gt;"
    "&lt;/item&gt;"
    "&lt;item id=&quot;64$2&quot;&gt;&lt;dc:title&gt;cover&lt;/dc:title&gt;&lt;upnp:class&gt;object.item.imageItem.photo&lt;/upnp:class&gt;"
    "&lt;res&gt;http://172.16.1.50:8200/x.jpg&lt;/res&gt;&lt;/item&gt;"
    "&lt;/DIDL-Lite&gt;</Result><NumberReturned>3</NumberReturned><TotalMatches>3</TotalMatches>"
    "<UpdateID>1</UpdateID></u:BrowseResponse></s:Body></s:Envelope>";

static void test_browse_response(void) {
    EntryList list = {0};
    int returned = 0, total = 0;
    CHECK(upnp_parse_browse_response(BROWSE_RESPONSE, "http://172.16.1.50:8200/ctl/ContentDir", &list, &returned, &total));
    CHECK(returned == 3 && total == 3);
    CHECK(list.count == 2); /* the photo is skipped */
    if (list.count == 2) {
        CHECK(list.items[0].kind == ENTRY_FOLDER);
        CHECK_STR(list.items[0].name, "Friends & Co");
        CHECK_STR(list.items[0].location, "64$0");
        CHECK_STR(list.items[0].control_url, "http://172.16.1.50:8200/ctl/ContentDir");
        CHECK(list.items[0].child_count == 12);
        CHECK(list.items[1].kind == ENTRY_VIDEO);
        CHECK_STR(list.items[1].location, "http://172.16.1.50:8200/MediaItems/22.mkv");
        CHECK(list.items[1].size_bytes == 70789747);
        CHECK(list.items[1].duration_ms == 180042);
        CHECK(list.items[1].video_height == 2160);
        CHECK_STR(list.items[1].art, "http://172.16.1.50:8200/art/1.jpg");
        CHECK_STR(list.items[1].synopsis, "An assassin trained in the traditions of the Ruska Roma.");
        CHECK_STR(list.items[1].facts, "2025  ·  Action, Thriller  ·  Len Wiseman");
        CHECK_STR(list.items[1].cast, "Ana de Armas, Keanu Reeves");
        CHECK(list.items[0].art == NULL && list.items[0].synopsis == NULL);
    }
    entry_list_free(&list);
    CHECK(upnp_parse_duration("1:02:03") == 3723000);
    CHECK(upnp_parse_duration("bad") == -1);
}

static void test_natural_sort(void) {
    CHECK(natural_compare("Episode 2.mkv", "Episode 10.mkv") < 0);
    CHECK(natural_compare("episode 02", "Episode 2") == 0);
    CHECK(natural_compare("S01E09", "S01E10") < 0);
    CHECK(natural_compare("abc", "abcd") < 0);
    EntryList list = {0};
    entry_list_add(&list, ENTRY_VIDEO, "b 10.mkv", "/b10");
    entry_list_add(&list, ENTRY_FOLDER, "Zeta", "/z");
    entry_list_add(&list, ENTRY_VIDEO, "b 9.mkv", "/b9");
    entry_list_sort(&list);
    CHECK_STR(list.items[0].name, "Zeta");
    CHECK_STR(list.items[1].name, "b 9.mkv");
    CHECK_STR(list.items[2].name, "b 10.mkv");
    entry_list_free(&list);
    CHECK(media_type_of("Movie.MKV") == MEDIA_VIDEO);
    CHECK(media_type_of("song.flac") == MEDIA_AUDIO);
    CHECK(media_type_of("subs.srt") == MEDIA_NONE);
    CHECK(media_type_of(".mkv") == MEDIA_NONE);
    char size[32];
    format_size(1400000000, size, sizeof size);
    CHECK_STR(size, "1.4 GB");
    format_size(70789747, size, sizeof size);
    CHECK_STR(size, "71 MB");
}

static void check_display_name(const char *file, const char *title, const char *episode) {
    char got_title[256], got_episode[256];
    display_name(file, got_title, sizeof got_title, got_episode, sizeof got_episode);
    CHECK_STR(got_title, title);
    CHECK_STR(got_episode, episode);
}

static void test_display_name(void) {
    check_display_name("Friends.S01E05.The.One.With.The.East.German.Laundry.Detergent.1080p.BluRay.x265.mkv", "Friends",
                       "Season 1 · Episode 5 · The One With The East German Laundry Detergent");
    check_display_name("The Office (US) - S02E10 - Christmas Party.mkv", "The Office (US)",
                       "Season 2 · Episode 10 · Christmas Party");
    check_display_name("The Bear · S05E01", "The Bear", "Season 5 · Episode 1");
    check_display_name("Blade.Runner.2049.2017.2160p.UHD.BluRay.x265.mkv", "Blade Runner 2049 2017", "");
    check_display_name("holiday_video_2024.mp4", "holiday video 2024", "");
    check_display_name("Song Title.flac", "Song Title", "");
    check_display_name("test.mkv", "test", "");
    check_display_name("Movie Name [1080p].mkv", "Movie Name", "");
}

static void write_file(const char *path) {
    FILE *f = fopen(path, "w");
    if (f) fputs("x", f), fclose(f);
}

static void test_local(void) {
    char root[] = "/tmp/outplay-test-XXXXXX";
    CHECK(mkdtemp(root) != NULL);
    char *usb = str_printf("%s/usb", root), *partition = str_printf("%s/usb/sda/sda1", root);
    char *show = str_printf("%s/Show", partition);
    mkdirs(show);
    char *system_folder = str_printf("%s/System Volume Information", partition);
    mkdirs(system_folder);
    char *files[] = {str_printf("%s/Episode 10.mkv", partition), str_printf("%s/Episode 2.mp4", partition),
                     str_printf("%s/notes.txt", partition), str_printf("%s/.hidden.mkv", partition),
                     str_printf("%s/Episode 2-poster.jpg", partition), str_printf("%s/Show/folder.jpg", partition)};
    for (int i = 0; i < 6; i++) write_file(files[i]);

    EntryList drives = {0};
    local_add_drives(&drives, usb, "/nonexistent", "/nonexistent");
    CHECK(drives.count == 1 && drives.items[0].kind == ENTRY_DRIVE);
    CHECK(drives.count == 1 && drives.items[0].waiting); /* a plain folder, not a mounted drive */
    if (drives.count) CHECK_STR(drives.items[0].location, partition);
    entry_list_free(&drives);

    EntryList list = {0};
    char error[64];
    CHECK(local_list(partition, &list, error, sizeof error));
    CHECK(list.count == 3);
    if (list.count == 3) {
        CHECK_STR(list.items[0].name, "Show");
        CHECK_STR(list.items[1].name, "Episode 2.mp4");
        CHECK_STR(list.items[2].name, "Episode 10.mkv");
        CHECK_STR(list.items[0].art, files[5]);
        CHECK_STR(list.items[1].art, files[4]);
        CHECK(list.items[2].art && strncmp(list.items[2].art, "frame:", 6) == 0); /* no picture: a still from the file */
    }
    entry_list_free(&list);
    CHECK(!local_list("/nonexistent/dir", &list, error, sizeof error));

    char *command = str_printf("rm -rf '%s'", root);
    if (system(command) != 0) fprintf(stderr, "cleanup of %s failed\n", root);
    free(command);
    for (int i = 0; i < 6; i++) free(files[i]);
    free(usb), free(partition), free(show), free(system_folder);
}

static bool lists(const EntryList *list, const char *name) {
    for (int i = 0; i < list->count; i++)
        if (strcmp(list->items[i].name, name) == 0) return true;
    return false;
}

/* A picture named like a video is its artwork only when the video shows it; other photos stay listed. */
static void test_photos_beside_videos(void) {
    char folder[] = "/tmp/outplay-photos-XXXXXX";
    CHECK(mkdtemp(folder) != NULL);
    static const char *const FILES[] = {"IMG_0001.HEIC", "IMG_0001.MOV", "IMG_0002.JPG", "IMG_0002.MOV", "IMG_0003.jpg",
                                        "IMG_0003.MOV", "Film.mkv", "Film.jpg", "Other.mkv", "Other-poster.jpg", "cover.jpg"};
    char *paths[ARRAY_LEN(FILES)];
    for (size_t i = 0; i < ARRAY_LEN(FILES); i++) paths[i] = str_printf("%s/%s", folder, FILES[i]), write_file(paths[i]);
    EntryList list = {0};
    char error[64];
    CHECK(local_list(folder, &list, error, sizeof error));
    CHECK(lists(&list, "IMG_0001.HEIC") && lists(&list, "IMG_0002.JPG") && lists(&list, "IMG_0003.jpg"));
    CHECK(!lists(&list, "Film.jpg") && !lists(&list, "Other-poster.jpg") && !lists(&list, "cover.jpg"));
    CHECK(list.count == 8);
    entry_list_free(&list);
    for (size_t i = 0; i < ARRAY_LEN(FILES); i++) unlink(paths[i]), free(paths[i]);
    rmdir(folder);
}

static void test_drive_name(void) {
    char name[128];
    drive_display_name("SanDisk ", "Ultra Fit       ", name, sizeof name);
    CHECK_STR(name, "SanDisk Ultra Fit");
    drive_display_name("Generic ", "Flash Disk      ", name, sizeof name);
    CHECK_STR(name, "Flash Disk");
    drive_display_name("Seagate ", "Seagate Expansion", name, sizeof name);
    CHECK_STR(name, "Seagate Expansion");
    drive_display_name("", "", name, sizeof name);
    CHECK_STR(name, "");
    drive_display_name("VendorCo", "ProductCode     ", name, sizeof name);
    CHECK_STR(name, "");
    drive_card_name("Holidays", "SanDisk", "Ultra", 0, name, sizeof name);
    CHECK_STR(name, "Holidays");
    drive_card_name("New Volume", "SanDisk", "Ultra", 0, name, sizeof name);
    CHECK_STR(name, "SanDisk Ultra");
    drive_card_name("New Volume", "VendorCo", "ProductCode", 31440000000LL, name, sizeof name);
    CHECK_STR(name, "32 GB USB drive");
    drive_card_name(NULL, NULL, NULL, 1800000000000LL, name, sizeof name);
    CHECK_STR(name, "2 TB USB drive");
    drive_card_name("", "", "", -1, name, sizeof name);
    CHECK_STR(name, "USB drive");
}

static void test_resume(void) {
    char path[] = "/tmp/outplay-resume-XXXXXX";
    int fd = mkstemp(path);
    if (fd >= 0) close(fd);
    resume_open(path);
    ResumeDetails a = {"A", NULL, -1, -1}, b = {"B", "http://x/art.jpg", 2, -2}, other = {"E", NULL, -1, -1};
    resume_set("/a.mkv", &a, 600000, 1320000, 1);
    resume_set("/b.mkv", &b, 700000, 1320000, 5);
    resume_set("/early.mkv", &other, 10000, 1320000, 2);  /* too early: not kept */
    resume_set("/ended.mkv", &other, 1300000, 1320000, 3); /* nearly finished: not kept */
    int audio = 0, subtitle = 0;
    CHECK(resume_tracks("/b.mkv", &audio, &subtitle) && audio == 2 && subtitle == -2);
    CHECK(!resume_tracks("/early.mkv", &audio, &subtitle));
    ResumeItem recent[4];
    int count = resume_recent(recent, 4);
    CHECK(count == 2);
    if (count == 2) {
        CHECK_STR(recent[0].title, "B"); /* newest first */
        CHECK_STR(recent[0].art, "http://x/art.jpg");
        CHECK_STR(recent[1].location, "/a.mkv");
        CHECK(recent[1].position_ms == 600000 && recent[1].duration_ms == 1320000);
    }
    resume_items_free(recent, count);
    count = resume_recent(recent, 1);
    CHECK(count == 1 && strcmp(recent[0].title, "B") == 0);
    resume_items_free(recent, count);
    CHECK(resume_get("/a.mkv") == 600000);
    CHECK(resume_get("/early.mkv") == 0);
    CHECK(resume_get("/ended.mkv") == 0);
    resume_close();
    resume_open(path); /* persisted */
    CHECK(resume_get("/a.mkv") == 600000);
    resume_set("/a.mkv", &a, 700000, 1320000, 6); /* looked up again after a change */
    CHECK(resume_get("/a.mkv") == 700000);
    resume_set("/a.mkv", &a, 1310000, 1320000, 6); /* watched to the end: forgotten */
    CHECK(resume_get("/a.mkv") == 0);
    resume_close();
    unlink(path);
}


/* sh -n: the generated script at least parses. */
static bool script_parses(const char *script) {
    const char *path = "/tmp/outplay-test-script.sh";
    FILE *out = fopen(path, "w");
    if (!out) return false;
    fputs(script, out);
    fclose(out);
    char command[96];
    snprintf(command, sizeof command, "sh -n %s", path);
    bool ok = system(command) == 0;
    unlink(path);
    return ok;
}

static void test_sources(void) {
    const char *path = "/tmp/outplay-test-servers.json";
    const char *legacy = "{\"servers\":[\"http://192.168.1.20:32469/DeviceDescription.xml\"]}";
    file_write_atomic(path, legacy, strlen(legacy));
    NetSourceList list;
    sources_load(path, &list);
    CHECK(list.count == 1);
    CHECK(list.count == 1 && list.items[0].protocol == SOURCE_DLNA);
    CHECK_STR(list.count ? list.items[0].host : NULL, "http://192.168.1.20:32469/DeviceDescription.xml");

    NetSource smb = {.protocol = SOURCE_SMB, .host = "nas.local", .path = "Media", .user = "dasun", .password = "it's,a secret"};
    NetSource nfs = {.protocol = SOURCE_NFS, .host = "192.168.1.30", .path = "/srv/films", .name = "Films"};
    sources_append(&list, &smb);
    sources_append(&list, &nfs);
    CHECK(sources_save(path, &list));
    NetSourceList again;
    sources_load(path, &again);
    CHECK(again.count == 3);
    if (again.count == 3) {
        CHECK(again.items[1].protocol == SOURCE_SMB);
        CHECK_STR(again.items[1].password, "it's,a secret");
        CHECK_STR(again.items[2].path, "/srv/films");
        CHECK_STR(again.items[0].host, "http://192.168.1.20:32469/DeviceDescription.xml");
    }
    char text[160], other[160];
    net_source_label(&smb, text, sizeof text);
    CHECK_STR(text, "Media on nas.local");
    net_source_label(&nfs, text, sizeof text);
    CHECK_STR(text, "Films");
    net_source_label(&again.items[0], text, sizeof text);
    CHECK_STR(text, "192.168.1.20");
    net_source_address(&nfs, text, sizeof text);
    CHECK_STR(text, "192.168.1.30:/srv/films");
    net_source_id(&smb, text, sizeof text);
    net_source_id(&again.items[1], other, sizeof other);
    CHECK_STR(text, other);
    CHECK(strncmp(text, "smb-", 4) == 0);
    sources_remove(&again, 0);
    CHECK(again.count == 2 && again.items[0].protocol == SOURCE_SMB);
    sources_free(&list);
    sources_free(&again);
    unlink(path);

    char *quoted = shell_quote("it's");
    CHECK_STR(quoted, "'it'\\''s'");
    free(quoted);
    char *script = share_mount_script(&smb, "/var/palm/jail/x/tmp/net/smb-1");
    CHECK(strstr(script, "-t cifs") != NULL);
    CHECK(strstr(script, "soft,echo_interval=10,rsize=1048576") != NULL); /* a lost reply fails the read, not hangs it */
    CHECK(strstr(script, "password=it'\\''s,,a secret") != NULL); /* quoted for sh, comma doubled for cifs */
    CHECK(script_parses(script));
    free(script);
    NetSource guest = {.protocol = SOURCE_SMB, .host = "nas", .path = "Public Films"};
    script = share_mount_script(&guest, "/tmp/net/smb-2");
    CHECK(strstr(script, "username=guest,password=") != NULL);
    CHECK(strstr(script, "'Public Films'") != NULL);
    CHECK(script_parses(script));
    free(script);
    script = share_mount_script(&nfs, "/tmp/net/nfs-1");
    CHECK(strstr(script, "vers=4.1") != NULL && strstr(script, "vers=3") != NULL && strstr(script, "soft") != NULL);
    CHECK(script_parses(script));
    free(script);
    script = share_release_script("/var/palm/jail/x/tmp/net");
    CHECK(script_parses(script));
    free(script);

    NetSource sneaky_host = {.protocol = SOURCE_SMB, .host = "1.2.3.4,rw", .path = "Media"};
    NetSource sneaky_user = {.protocol = SOURCE_SMB, .host = "nas", .path = "Media", .user = "bob,sec=none"};
    CHECK(!net_source_check(&sneaky_host, text, sizeof text));
    CHECK(!net_source_check(&sneaky_user, text, sizeof text));
    CHECK(net_source_check(&smb, text, sizeof text));
    script = share_mount_script(&sneaky_host, "/tmp/net/smb-3");
    CHECK(strstr(script, "mount") == NULL);
    CHECK(script_parses(script));
    free(script);

    share_error_text("mount: /d: cannot mount //nas/Media read-only. CIFS VFS: cifs_mount failed w/return code = -13", SOURCE_SMB, "nas", text, sizeof text);
    CHECK_STR(text, "The server refused the user name or password");
    share_error_text("CIFS VFS: BAD_NETWORK_NAME: \\\\nas\\Films cifs_mount failed w/return code = -2", SOURCE_SMB, "nas", text, sizeof text);
    CHECK_STR(text, "The server has no share with that name");
    share_error_text(" timed out ", SOURCE_NFS, "nas", text, sizeof text);
    CHECK_STR(text, "The server didn't answer");
    share_error_text("mount(2) system call failed: Connection refused.", SOURCE_NFS, "nas", text, sizeof text);
    CHECK_STR(text, "That computer isn't running an NFS server");
    share_error_text("mount.nfs: access denied by server", SOURCE_NFS, "nas", text, sizeof text);
    CHECK_STR(text, "The server doesn't let this TV in (the export may need the insecure option)");
    share_error_text("Session setup failed with (0xc000006d) STATUS_LOGON_FAILURE", SOURCE_SMB, "nas", text, sizeof text);
    CHECK_STR(text, "The server refused the user name or password");
    share_error_text("Tree Connect failed with (0xc00000cc) STATUS_BAD_NETWORK_NAME", SOURCE_SMB, "nas", text, sizeof text);
    CHECK_STR(text, "The server has no share with that name");
    share_error_text("Invalid address:nas  Can not resolve into IPv4/v6.", SOURCE_SMB, "nas", text, sizeof text);
    CHECK_STR(text, "Couldn't find a server called nas. Try its IP address instead.");
    share_error_text("Invalid address:nas. Can not resolv into IPv4/v6 structure. getaddrinfo error -2", SOURCE_NFS, "nas", text, sizeof text);
    CHECK_STR(text, "Couldn't find a server called nas. Try its IP address instead.");
    share_error_text("Can not resolve the name. mount: mounting //nas/Media failed: Invalid argument", SOURCE_SMB, "nas", text, sizeof text);
    CHECK_STR(text, "Couldn't find a server called nas. Try its IP address instead.");
}

static void test_lyrics(void) {
    Lyrics lyrics;
    CHECK(!lyrics_parse("no time stamps\n", &lyrics));
    lyrics_free(&lyrics);
    CHECK(lyrics_parse("[ar:Someone]\n[offset:+500]\n[00:12.50]First line\n[00:05.00][00:30.1]Chorus\nno time\n[01:02.345] Last \n", &lyrics));
    CHECK(lyrics.count == 4);
    if (lyrics.count == 4) {
        CHECK(lyrics.lines[0].ms == 4500 && strcmp(lyrics.lines[0].text, "Chorus") == 0); /* sorted, offset applied */
        CHECK(lyrics.lines[1].ms == 12000);
        CHECK(lyrics.lines[2].ms == 29600);
        CHECK_STR(lyrics.lines[3].text, "Last");
        CHECK(lyrics.lines[3].ms == 61845);
    }
    CHECK(lyrics_line_at(&lyrics, 1000) == -1);
    CHECK(lyrics_line_at(&lyrics, 12000) == 1);
    CHECK(lyrics_line_at(&lyrics, 999999) == 3);
    lyrics_free(&lyrics);
    CHECK(!lyrics_parse("just words\n", &lyrics));
    lyrics_free(&lyrics);
}

int main(void) {
    test_lyrics();
    test_photos_beside_videos();
    test_folder_id();
    test_hidden_folders();
    test_entry_list_remove();
    test_xml();
    test_url_resolve();
    test_description();
    test_browse_response();
    test_natural_sort();
    test_display_name();
    test_local();
    test_drive_name();
    test_resume();
    test_sources();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("library tests passed\n");
    return 0;
}
