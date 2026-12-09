/* SPDX-License-Identifier: GPL-3.0-only */
/* Use the actual legacy path layout on the host, not the unrelated
 * MediaItem types that contain device-sized pointer fields. */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#undef _Static_assert
#include "payload/rvx/directory.h"
#include "rvx-sdk/rv_libc.h"

#include <assert.h>
#include <stdio.h>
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
    {"/Music/Open", {"mix.m4a", "DATABASE.UNIGNORE", "Closed", "README",
                    "../escape.mp3", "bad\\path.mp3", "bad:volume.mp3", "\xc0\xaf.mp3"}, 6},
    {"/Music/Open/DATABASE.UNIGNORE", {NULL}, 0},
    {"/Music/Open/Closed", {"song.flac", "database.ignore"}, 0},
    {"/Music/Persist", {"after.FLAC"}, 0},
    {NULL, {NULL}, 0},
};

static struct listing bounds[20];
static struct listing *fixture = tree;
static unsigned next_calls, open_handles, path_objects;
static const char *entry_name, *fail_stat;

static int mock_stat(void *location, void *stat, uint16_t *unused)
{
    const struct osos_path *path = location;
    assert(!path->volume && !unused);
    if (fail_stat && !strcmp(path->text, fail_stat))
        return -35;
    const char *slash = strrchr(path->text, '/');
    assert(slash);
    for (struct listing *dir = fixture; dir->path; dir++) {
        if (strlen(dir->path) != (size_t)(slash - path->text) ||
            memcmp(dir->path, path->text, slash - path->text))
            continue;
        for (unsigned i = 0; dir->names[i]; i++) {
            if (!strcasecmp(dir->names[i], slash + 1)) {
                ((uint8_t *)stat)[0] = (dir->directories >> i) & 1;
                return 0;
            }
        }
    }
    return -43;
}

static void mock_directory_init(struct osos_directory_iterator *iterator,
                                const char *path, int recursive)
{
    assert(!recursive && !strncmp(path, "/Music", 6));
    struct listing *dir = fixture;
    while (dir->path && strcmp(path, dir->path))
        dir++;
    assert(dir->path);
    iterator->state[0] = dir - fixture;
    iterator->state[1] = 0;
    open_handles++;
}

static int mock_directory_next(struct osos_directory_iterator *iterator,
                               struct osos_native_path_string *entry, uint8_t *directory)
{
    (void)entry;
    assert(path_objects == 1 && open_handles);
    next_calls++;
    const struct listing *dir = &fixture[iterator->state[0]];
    unsigned index = iterator->state[1]++;
    entry_name = dir->names[index];
    *directory = (dir->directories >> index) & 1;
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

#undef ADDR_File_GetStat
#define ADDR_File_GetStat mock_stat
#define osos_directory_init mock_directory_init
#define osos_directory_next mock_directory_next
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
                      unsigned name_offset, unsigned extension_offset)
{
    struct expectation *expected = context;
    const char *text = expected->paths[expected->count++];
    assert(text && !path->volume && !strcmp(path->text, text) && strlen(text) == length);
    const char *name = strrchr(text, '/') + 1;
    const char *dot = strrchr(name, '.');
    assert(name_offset == (unsigned)(name - text));
    assert(extension_offset == (dot ? (unsigned)(dot + 1 - text) : length));
    return expected->count == expected->stop_after;
}

static int should_cancel(void *context)
{
    return next_calls >= ((struct expectation *)context)->cancel_after;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *const visible[] = {
        "/Music/Both/Visible/雪.Été.MP3", "/Music/Open/mix.m4a", "/Music/Open/README", NULL,
    };
    struct expectation expected = {visible, 0, 0, 0};
    enum rvx_music_tree_result want = RVX_MUSIC_TREE_COMPLETE;
    unsigned found = 3;
    rvx_music_tree_cancel_fn cancel = NULL;
    char long_names[2][244], long_dirs[2][258], deepest[18][41], allowed[266];
    const char *bounded[] = {allowed, NULL};
    if (!strcmp(argv[1], "visitor-cancellation")) {
        expected.stop_after = found = 1;
        want = RVX_MUSIC_TREE_CANCELLED;
    } else if (!strcmp(argv[1], "poll-cancellation")) {
        expected.cancel_after = 3;
        cancel = should_cancel;
        found = 0;
        want = RVX_MUSIC_TREE_CANCELLED;
    } else if (!strcmp(argv[1], "unavailable")) {
        fail_stat = "/Music/Open/database.ignore";
        found = 1;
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
    } else {
        assert(!strcmp(argv[1], "marker-inheritance"));
    }
    assert(rvx_music_tree_walk(visit_file, cancel, &expected) == want);
    assert(expected.count == found && !open_handles && !path_objects);
    if (cancel)
        assert(next_calls == expected.cancel_after);
    return 0;
}
