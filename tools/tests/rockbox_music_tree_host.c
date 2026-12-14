/* SPDX-License-Identifier: GPL-3.0-only */
/* Use the actual legacy path layout on the host, not the unrelated
 * MediaItem types that contain device-sized pointer fields. */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#include "payload/rvx/internal.h"
#undef _Static_assert
#include "payload/rvx/directory.h"
#include "payload/rvx/shared_path.h"
#include "payload/usb_mode.h"
#include "rvx-sdk/rv_libc.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct listing {
    const char *path;
    const char *names[10];
    unsigned directories;
};

static struct listing tree[] = {
    {"", {"Music", "DaTaBaSe.IgNoRe"}, 1},
    {"/Music", {"root.mp3", "Both", "Open", "Persist", ".", ".."}, 14},
    {"/Music/Both", {"hidden.flac", "database.ignore", "DATABASE.UNIGNORE", "Visible"}, 12},
    {"/Music/Both/DATABASE.UNIGNORE", {NULL}, 0},
    {"/Music/Both/Visible", {"雪.Été.MP3", "database.unignore"}, 0},
    {"/Music/Open", {"mix.m4a", ".DATABASE.UNIGNORE", "Closed", "README",
                    "../escape.mp3", "bad\\path.mp3", "bad:volume.mp3", "\xc0\xaf.mp3"}, 6},
    {"/Music/Open/Closed", {"song.flac", ".database.ignore"}, 0},
    {"/Music/Persist", {"after.FLAC"}, 0},
    {NULL, {NULL}, 0},
};

static struct listing bounds[20];
static const struct listing *fixture = tree;
static unsigned next_calls, open_handles, path_objects;
static const char *entry_name, *fail_stat;
static struct shared_scan *running;
static struct directory_ref current;
static uint32_t fat_data[0x12c / 4];
static int fallback, stale;
static unsigned stat_files, hints;
static uint32_t now = UINT32_MAX - 1, timed_dirs, directory_us, timed_stats, stat_us;
static int refuse_pages;
static enum usb_active_mode usb_mode = USB_STORAGE;
struct usb_mode_status cfw_usb_mode_status(void)
{
    return (struct usb_mode_status){.current = usb_mode};
}
static unsigned mkdir_calls, stat_calls, lose_disk;
static const char *fail_create;

static uint32_t clock_us(void) { return now; }
#undef ADDR_Clock_GetMicroseconds
#define ADDR_Clock_GetMicroseconds clock_us

static void *mock_alloc(uint32_t size)
{
    return running && refuse_pages ? NULL : malloc(size);
}

void cfw_reprise_scan(struct shared_scan *scan, int enable)
{
    assert(enable ? !running : running == scan);
    running = enable ? scan : NULL;
}
void rvx_boot_log_pair(const char *prefix, uint32_t count, uint32_t elapsed)
{
    if (!strcmp(prefix, "TREE: DIR COUNT US")) {
        timed_dirs = count;
        directory_us = elapsed;
    } else if (!strcmp(prefix, "TREE: STAT COUNT US")) {
        timed_stats = count;
        stat_us = elapsed;
    }
}

static int mock_stat(void *location, void *stat, uint16_t *unused)
{
    const struct osos_path *path = location;
    now += 13;
    assert(!path->volume && !unused);
    if (++stat_calls == lose_disk)
        usb_mode = USB_STORAGE;
    if (fail_stat && !strcmp(path->text, fail_stat))
        return -35;
    const char *slash = strrchr(path->text, '/');
    assert(slash);
    for (const struct listing *dir = fixture; dir->path; dir++) {
        if (strlen(dir->path) != (size_t)(slash - path->text) ||
            memcmp(dir->path, path->text, slash - path->text))
            continue;
        for (unsigned i = 0; dir->names[i]; i++) {
            if (!strcasecmp(dir->names[i], slash + 1)) {
                ((uint8_t *)stat)[0] = (dir->directories >> i) & 1;
                if (!((uint8_t *)stat)[0] && strstr(path->text, ".mp3")) {
                    stat_files++;
                    ((uint32_t *)stat)[6] = 100;
                    ((uint32_t *)stat)[2] = 200;
                }
                return 0;
            }
        }
    }
    return -43;
}

static void mock_directory_init(struct osos_directory_iterator *iterator,
                                const char *path, int recursive)
{
    assert(!recursive && running);
    if (stale)
        running->stale = 1;
    if (running->depth) {
        const struct shared_hint *h = &running->path[running->depth - 1];
        if (h->position.start) {
            assert(!strcmp(h->name, strrchr(path, '/') + 1));
            /* Ignored markers can sit between the two retained entries. */
            assert(h->position.start < h->position.sector);
            assert((h->position.sector - h->position.start) % 73 == 0);
            if (!strcmp(path, "/Music"))
                assert(h->position.start == 333 && h->position.sector == 406);
            assert(h->position.slot == 1);
            hints++;
        }
    }
    if (!strcmp(path, "/"))
        path = "";
    const struct listing *dir = fixture;
    while (dir->path && strcmp(path, dir->path))
        dir++;
    assert(dir->path);
    iterator->state[0] = dir - fixture;
    iterator->state[1] = 0;
    open_handles++;
}

static int mock_directory_next(struct osos_directory_iterator *iterator,
                               struct osos_native_path_string *entry, uint8_t *directory,
                               uint8_t *hidden, uint32_t *a, uint32_t *b, uint32_t *c)
{
    (void)entry;
    assert(path_objects == 1 && open_handles);
    next_calls++;
    now += 11;
    const struct listing *dir = &fixture[iterator->state[0]];
    unsigned index = iterator->state[1]++;
    entry_name = dir->names[index];
    *directory = (dir->directories >> index) & 1;
    *hidden = 0;
    *a = 100;
    *b = *c = 0;
    current.sector = 333 + index * 73;
    current.slot = 1;
    if (entry_name) {
        uint8_t *bytes = (uint8_t *)fat_data;
        memcpy(bytes + 0x11, entry_name, strlen(entry_name) + 1);
        memcpy(bytes + 0x122, &(uint16_t){200}, 2);
        memcpy(bytes + 0x124, &(uint16_t){300}, 2);
        fat_data[0x128 / 4] = fallback ? 99 : *a;
    }
    return entry_name != NULL;
}

static void mock_directory_destroy(struct osos_directory_iterator *iterator)
{
    (void)iterator;
    assert(open_handles);
    open_handles--;
}

static void mock_path_init(struct osos_native_path_string *entry)
{
    (void)entry;
    path_objects++;
}

static const char *mock_path_text(struct osos_native_path_string *entry)
{
    (void)entry;
    return entry_name;
}

static void mock_path_destroy(struct osos_native_path_string *entry)
{
    (void)entry;
    assert(path_objects);
    path_objects--;
}

static const char *config;
static unsigned config_offset, config_size, config_open;
static int mock_file_open(const struct osos_path *path, uint32_t mode, void **handle)
{
    assert(!path->volume && mode == 1 && !strcmp(path->text, "/.rockbox/config.cfg"));
    if (!config)
        return -43;
    config_offset = 0;
    config_open++;
    *handle = &config_offset;
    return 0;
}

static int mock_file_size(void *handle, uint32_t *size)
{
    assert(handle == &config_offset);
    *size = config_size ? config_size : strlen(config);
    return 0;
}

static int mock_file_read(void *handle, void *data, uint32_t bytes, uint32_t *got)
{
    assert(handle == &config_offset &&
           config_offset + bytes <= (config_size ? config_size : strlen(config)));
    memcpy(data, config + config_offset, bytes);
    config_offset += bytes;
    *got = bytes;
    return 0;
}

static void mock_file_close(void *handle)
{
    assert(handle == &config_offset && config_open == 1);
    config_open--;
}
#define osos_file_open mock_file_open
#define osos_file_size mock_file_size
#define osos_file_read mock_file_read
#define osos_file_close mock_file_close

static int mock_mkdir(const char *path, uint32_t volume)
{
    assert(!volume && usb_mode == USB_INACTIVE && fixture == bounds && !running);
    assert(path[0] == '/' && !strchr(path + 1, '/'));
    mkdir_calls++;
    if (fail_create && !strcmp(fail_create, path))
        return -34;
    unsigned i = 0;
    while (bounds[0].names[i]) {
        assert(strcasecmp(bounds[0].names[i], path + 1));
        i++;
    }
    static char names[9][32];
    assert(i < 9 && strlen(path) <= sizeof names[i]);
    bounds[0].names[i] = strcpy(names[i], path + 1);
    bounds[0].directories |= 1u << i;
    return 0;
}
#undef OSOS_DIRECTORY_CREATE_WITH_PARENTS
#define OSOS_DIRECTORY_CREATE_WITH_PARENTS mock_mkdir
#undef ADDR_File_GetStat
#define ADDR_File_GetStat mock_stat
#define osos_directory_init mock_directory_init
#define MUSIC_TREE_NEXT mock_directory_next
#define fat_cursor(dir, hint) ((void)(hint), (struct fat_cursor){(uint8_t *)fat_data, &current})
#define osos_import_alloc mock_alloc
#define osos_import_free free
#define osos_directory_destroy mock_directory_destroy
#define osos_path_string_init mock_path_init
#define osos_path_string_text mock_path_text
#define osos_path_string_destroy mock_path_destroy
#include "payload/rvx/rockbox_music_tree.c"

struct expectation {
    const char *const *paths;
    unsigned count, stop_after, cancel_after;
};

static int visit_file(void *context, const struct osos_path *path, unsigned length,
                      unsigned name_offset, unsigned extension_offset, const uint32_t metadata[3])
{
    struct expectation *expected = context;
    assert(metadata[0] == 100 && metadata[1] == 200 &&
           metadata[2] == (fallback ? UINT32_MAX : 300));
    const char *text = expected->paths[expected->count++];
    assert(text && !path->volume && !strcmp(path->text, text) && strlen(text) == length);
    const char *name = strrchr(text, '/') + 1;
    const char *dot = strrchr(name, '.');
    assert(name_offset == (unsigned)(name - text));
    assert(extension_offset == (dot ? (unsigned)(dot + 1 - text) : length));
    return expected->count == expected->stop_after;
}

static int audio_candidate(void *context, const char *name, unsigned length, unsigned extension)
{
    assert(context && !strchr(name, '/') && strlen(name) == length);
    const char *dot = strrchr(name, '.');
    assert(extension == (dot ? (unsigned)(dot + 1 - name) : length));
    /* The predicate should never be asked about a directory or marker. */
    assert(dot || !strcmp(name, "README"));
    assert(strcasecmp(name + extension, "ignore") && strcasecmp(name + extension, "unignore"));
    return !strcasecmp(name + extension, "mp3") || !strcasecmp(name + extension, "m4a");
}

static void invalid_settings(struct expectation *expected)
{
    static const char *const malformed[] = {
        "database scan paths:",
        " \tDaTaBaSe ScAn PaThS:\t \r\n",
        "database scan paths",
        "database scan paths /Music\n",
        "database scan paths = /Music",
        "database scan paths: /Music\nDATABASE SCAN PATHS: /",
        "database scan paths: /Music:relative",
        "database scan paths: /Music::/Archive",
        "database scan paths: /Music: ",
        "database scan paths: /:/../Music",
        "database scan paths: /Music/./More",
        "database scan paths: /Music//Bad",
        "database scan paths: /Music//",
        "database scan paths: //",
        "database scan paths: /Bad\\Path",
        "database scan paths: /.rockbox:/iPod_Control",
        "database scan paths: /ReNeWoS/Data:/Reprise:/Revola",
        "database scan paths: /Music:/bad\x01",
        "database scan paths: /Music:/\xc0\xaf",
        "database scan paths: /a:/b:/c:/d:/e:/f:/g:/h:/i:/j:/k:/l:/m",
    };
    for (unsigned i = 0; i < sizeof malformed / sizeof *malformed; i++) {
        config = malformed[i];
        assert(rvx_music_tree_walk(visit_file, NULL, expected, NULL) == RVX_MUSIC_TREE_UNAVAILABLE);
        assert(!next_calls && !expected->count && !running && !config_open);
    }
    static const char embedded[] = "database scan paths: /\0Music\n";
    config = embedded;
    config_size = sizeof embedded - 1;
    assert(rvx_music_tree_walk(visit_file, NULL, expected, NULL) == RVX_MUSIC_TREE_UNAVAILABLE);
    config_size = CONFIG_LIMIT + 1;
    assert(rvx_music_tree_walk(visit_file, NULL, expected, NULL) == RVX_MUSIC_TREE_UNAVAILABLE);
    assert(!next_calls && !expected->count && !running && !config_open);
    config_size = 0;
}

static int should_cancel(void *context)
{
    return next_calls >= ((struct expectation *)context)->cancel_after;
}

static void provision(void)
{
    fixture = bounds;
    bounds[0] = (struct listing){"", {"mUsIc", "PODCASTS", ".rockbox", "iPod_Control"}, 13};
    rvx_prepare_media_folders();
    assert(!mkdir_calls && !stat_calls);
    usb_mode = USB_INACTIVE;
    lose_disk = 2;
    rvx_prepare_media_folders();
    assert(!mkdir_calls && stat_calls == 2);
    usb_mode = USB_INACTIVE;
    fail_stat = "/Audiobooks";
    fail_create = "/Playlists";
    rvx_prepare_media_folders();
    assert(mkdir_calls == 2 && !strcmp(bounds[0].names[4], "Recordings"));
    fail_stat = fail_create = NULL;
    rvx_prepare_media_folders();
    assert(mkdir_calls == 4 && !strcmp(bounds[0].names[5], "Audiobooks") &&
           !strcmp(bounds[0].names[6], "Playlists"));
    rvx_prepare_media_folders();
    assert(mkdir_calls == 4 && !strcmp(bounds[0].names[0], "mUsIc") &&
           !strcmp(bounds[0].names[1], "PODCASTS") && !(bounds[0].directories & 2));
    bounds[0] = (struct listing){"", {NULL}, 0};
    rvx_prepare_media_folders();
    static const char *const expected[] = {
        "Music", "Audiobooks", "Podcasts", "Playlists", "Recordings",
    };
    assert(mkdir_calls == 9 && bounds[0].directories == 31);
    for (unsigned i = 0; i < 5; i++)
        assert(!strcmp(bounds[0].names[i], expected[i]));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "provision")) {
        provision();
        return 0;
    }
    const char *const visible[] = {
        "/Music/Both/Visible/雪.Été.MP3", "/Music/Open/mix.m4a", "/Music/Open/README", NULL,
    };
    struct expectation expected = {visible, 0, 0, 0};
    enum rvx_music_tree_result want = RVX_MUSIC_TREE_COMPLETE;
    unsigned found = 3;
    rvx_music_tree_cancel_fn cancel = NULL;
    rvx_music_tree_filter_fn filter = NULL;
    char settings[1024];
    const char *const filtered[] = {visible[0], visible[1], NULL};
    const char *const nested[] = {visible[0], NULL};
    char long_names[2][244], long_dirs[2][258], deepest[18][41], allowed[266];
    const char *bounded[] = {allowed, NULL};
    static const struct listing custom[] = {
        {"", {"Archive", "Music", "iPod_Control", "ReNeWoS", "Reprise", "Revola"}, 63},
        {"/Archive", {"Live"}, 1},
        {"/Archive/Live", {"original.flac"}, 0},
        {"/Music", {"first.mp3"}, 0},
        {NULL, {NULL}, 0},
    };
    const char *const configured[] = {"/Archive/Live/original.flac", "/Music/first.mp3", NULL};
    if (!strcmp(argv[1], "invalid-settings")) {
        invalid_settings(&expected);
        memset(settings, ' ', 360);
        strcpy(settings + 360, "DATABASE SCAN PATHS: /");
        unsigned prefix = strlen(settings);
        memset(settings + prefix, 'x', sizeof settings - prefix - 1);
        settings[sizeof settings - 1] = 0;
        config = settings;
        want = RVX_MUSIC_TREE_UNAVAILABLE;
        found = 0;
    } else if (!strcmp(argv[1], "setting-bytes")) {
        fixture = custom;
        expected.paths = configured + 1;
        found = 1;
        /* Put the key across a block boundary. UTF-8 bytes, not characters,
         * determine whether the entire setting fits. */
        memset(settings, ' ', 184);
        strcpy(settings + 184, "DaTaBaSe ScAn PaThS \t: \t");
        char *value = settings + strlen(settings);
        strcpy(value, "/Music:/é");
        memset(value + strlen(value), 'a', 161 - strlen(value));
        value[161] = 0;
        config = settings;
        assert(rvx_music_tree_walk(visit_file, NULL, &expected, NULL) == RVX_MUSIC_TREE_UNAVAILABLE);
        assert(!next_calls && !expected.count && !running && !config_open);
        memset(value + 160, ' ', 250);
        strcpy(value + 410, "\t\r\nvolume: -12");
    } else if (!strcmp(argv[1], "configured-markers")) {
        /* Skip a long unrelated setting and inherit the volume exclusion
         * even though the configured roots bypass its directory listing. */
        memset(settings, 'x', 400);
        strcpy(settings + 400, "\r\nDATABASE SCAN PATHS: /Music/Both :\t/Music/Persist");
        config = settings;
        filter = audio_candidate;
        expected.paths = nested;
        found = 1;
    } else if (!strcmp(argv[1], "filtered-markers")) {
        filter = audio_candidate;
        expected.paths = filtered;
        found = 2;
    } else if (!strcmp(argv[1], "filtered-only")) {
        bounds[0] = (struct listing){"", {"cover.jpg", "README", "guide.pdf"}, 0};
        fixture = bounds;
        filter = audio_candidate;
        refuse_pages = 1;
        found = 0;
    } else if (!strcmp(argv[1], "filtered-cursor") || !strcmp(argv[1], "filtered-fallback")) {
        bounds[0] = (struct listing){"", {"cover.jpg", "Music"}, 2};
        bounds[1] = (struct listing){"/Music", {"first.mp3"}, 0};
        fixture = bounds;
        filter = audio_candidate;
        expected.paths = configured + 1;
        found = 1;
        fallback = !strcmp(argv[1], "filtered-fallback");
        fail_stat = "/cover.jpg";
    } else if (!strcmp(argv[1], "storage-changes")) {
        /* Reuse the same process for successive mounts. Keep the parent
         * listing and the surviving file unchanged while policy changes. */
        bounds[0] = (struct listing){"", {"Music", "Archive"}, 3};
        bounds[1] = (struct listing){"/Music", {"first.mp3"}, 0};
        bounds[2] = (struct listing){"/Archive", {"new.mp3"}, 0};
        fixture = bounds;
        expected.paths = configured + 1;
        config = "database scan paths: /Music";
        assert(rvx_music_tree_walk(visit_file, NULL, &expected, NULL) == RVX_MUSIC_TREE_COMPLETE);
        assert(expected.count == 1 && !running);
        config = "database scan paths: /Music:/Archive";
        bounds[1].names[1] = "database.ignore";
        const char *const changed[] = {"/Archive/new.mp3", NULL};
        expected.paths = changed;
        expected.count = 0;
        assert(rvx_music_tree_walk(visit_file, NULL, &expected, NULL) == RVX_MUSIC_TREE_COMPLETE);
        assert(expected.count == 1 && !running);
        bounds[1].names[1] = NULL;
        bounds[2].names[0] = NULL;
        expected.paths = configured + 1;
        expected.count = 0;
        found = 1;
    } else if (!strcmp(argv[1], "visitor-cancellation")) {
        expected.stop_after = found = 1;
        want = RVX_MUSIC_TREE_CANCELLED;
    } else if (!strcmp(argv[1], "poll-cancellation")) {
        expected.cancel_after = 3;
        cancel = should_cancel;
        found = 0;
        want = RVX_MUSIC_TREE_CANCELLED;
    } else if (!strcmp(argv[1], "unavailable")) {
        config = "database scan paths: /Music/Open/Closed";
        fail_stat = "/Music/Open/database.ignore";
        found = 0;
        want = RVX_MUSIC_TREE_UNAVAILABLE;
    } else if (!strcmp(argv[1], "path-bounds")) {
        for (unsigned i = 0; i < 2; i++) {
            memset(long_names[i], 'a' + i, 243);
            long_names[i][243] = 0;
            snprintf(long_dirs[i], sizeof long_dirs[i], "/Music/%s", long_names[i]);
        }
        bounds[0] = (struct listing){"", {"Music"}, 1};
        bounds[1] = (struct listing){"/Music", {long_names[0], long_names[1]}, 3};
        bounds[2] = (struct listing){long_dirs[0], {"xx.mp3", "DATABASE.IGNORE"}, 0};
        bounds[3] = (struct listing){long_dirs[1], {"xx.mp3", "xxx.mp3", "yyyyyy"}, 4};
        snprintf(allowed, sizeof allowed, "%s/xx.mp3", long_dirs[1]);
        fixture = bounds;
        expected.paths = bounded;
        found = 1;
    } else if (!strcmp(argv[1], "depth-bounds")) {
        config = "database scan paths: /Music";
        bounds[0] = (struct listing){"", {"Music"}, 1};
        strcpy(deepest[0], "/Music");
        for (unsigned i = 1; i <= 17; i++) {
            bounds[i] = (struct listing){deepest[i - 1], {"d", NULL}, 1};
            strcpy(deepest[i], deepest[i - 1]);
            strcat(deepest[i], "/d");
        }
        bounds[16].names[1] = "last.mp3";
        bounds[17].names[1] = "too-deep.mp3";
        snprintf(allowed, sizeof allowed, "%s/last.mp3", deepest[15]);
        fixture = bounds;
        expected.paths = bounded;
        found = 1;
    } else if (!strcmp(argv[1], "stat-fallback") || !strcmp(argv[1], "stale")) {
        fixture = custom;
        expected.paths = configured + 1;
        found = 1;
        config = "database scan paths: /Music";
        fallback = !strcmp(argv[1], "stat-fallback");
        stale = !fallback;
        if (stale)
            want = RVX_MUSIC_TREE_UNAVAILABLE;
    } else if (!strcmp(argv[1], "configured-roots") || !strcmp(argv[1], "volume-root") ||
               !strcmp(argv[1], "default-volume-root") || !strcmp(argv[1], "absent-key")) {
        fixture = custom;
        if (!strcmp(argv[1], "configured-roots"))
            config = "\xef\xbb\xbf \tDaTaBaSe ScAn PaThS \t: /Archive/Live : \t/Archive :"
                     " /Music/ : /mUSIC : /iPod_Control : /ReNeWoS/Data \t\rvolume: -12";
        else if (!strcmp(argv[1], "absent-key"))
            config = "# database scan paths: /Archive\nvolume: -12\r\n";
        else if (!strcmp(argv[1], "volume-root"))
            config = "database scan paths: /\n";
        expected.paths = configured;
        found = 2;
    } else {
        assert(!strcmp(argv[1], "marker-inheritance"));
    }
    assert(rvx_music_tree_walk(visit_file, cancel, &expected, filter) == want);
    assert(expected.count == found && !open_handles && !path_objects && !running && !config_open);
    assert(stat_files == (unsigned)fallback);
    assert(timed_stats == stat_files && stat_us == 13 * stat_files);
    if (!strcmp(argv[1], "filtered-cursor") || !strcmp(argv[1], "filtered-fallback"))
        assert(timed_dirs == 2 && directory_us == 11 * next_calls);
    if (!strcmp(argv[1], "default-volume-root") || !strcmp(argv[1], "filtered-cursor"))
        assert(hints == 1);
    if (cancel)
        assert(next_calls == expected.cancel_after);
    return 0;
}
