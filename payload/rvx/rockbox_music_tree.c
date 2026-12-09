/* SPDX-License-Identifier: GPL-3.0-only */
#include "rockbox_music_tree.h"
#include "../osos.h"
#include "directory.h"
#include "shared_path.h"
#include "../../rvx-sdk/rv_libc.h"

enum { MAX_DIRECTORIES = 16, LEGACY_NOT_FOUND = -43 };
_Static_assert(sizeof(((struct osos_path *)0)->text) == SHARED_PATH_MAX + 1,
               "legacy path size");

static const char ignore_marker[] = "/database.ignore";
static const char unignore_marker[] = "/database.unignore";

static int marker_name(const char *name, const char *lower)
{
    if (!name)
        return 0;
    while (*lower) {
        unsigned c = (unsigned char)*name++;
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if (c != (unsigned char)*lower++)
            return 0;
    }
    return !*name;
}

static int cancelled_now(rvx_music_tree_cancel_fn cancelled, void *context)
{
    return cancelled && cancelled(context);
}

static int legacy_stat(struct osos_path *path, int *directory)
{
    /* Pinned File_GetStat clears a 0x48-byte result and sets byte 0 for a
     * directory. No data fork is opened, and the optional third output is unused. */
    uint32_t stat[0x48 / 4];
    typedef int (*fn)(void *, void *, uint16_t *);
    int status = ((fn)ADDR_File_GetStat)(path, stat, NULL);
    if (!status && directory)
        *directory = ((const uint8_t *)stat)[0] != 0;
    return status;
}

/* Rockbox's file_exists recognizes either a directory or a regular marker.
 * Both markers or neither preserve the inherited policy. */
static void inherit_markers(int *include, int ignore, int unignore)
{
    if (ignore != unignore)
        *include = unignore;
}

static enum rvx_music_tree_result markers(struct osos_path *path, unsigned length,
                                         int *include,
                                         struct osos_native_path_string *entry,
                                         rvx_music_tree_cancel_fn cancelled, void *context)
{
    char *end = path->text + length;
    int ignore, unignore;
    if (length + sizeof unignore_marker <= sizeof path->text) {
        memcpy(end, ignore_marker, sizeof ignore_marker);
        ignore = legacy_stat(path, NULL);
        memcpy(end, unignore_marker, sizeof unignore_marker);
        unignore = legacy_stat(path, NULL);
        *end = 0;
        if ((ignore && ignore != LEGACY_NOT_FOUND) ||
            (unignore && unignore != LEGACY_NOT_FOUND))
            return RVX_MUSIC_TREE_UNAVAILABLE;
        ignore = !ignore;
        unignore = !unignore;
    } else {
        /* These directories can still contain eligible names. Inspect marker
         * basenames via the iterator instead of truncating their stat paths. */
        struct osos_directory_iterator dir;
        uint8_t is_directory;
        ignore = unignore = 0;
        osos_directory_init(&dir, path->text, 0);
        while (!(ignore && unignore)) {
            if (cancelled_now(cancelled, context)) {
                osos_directory_destroy(&dir);
                return RVX_MUSIC_TREE_CANCELLED;
            }
            if (!osos_directory_next(&dir, entry, &is_directory))
                break;
            const char *name = osos_path_string_text(entry);
            ignore |= marker_name(name, ignore_marker + 1);
            unignore |= marker_name(name, unignore_marker + 1);
        }
        osos_directory_destroy(&dir);
    }
    inherit_markers(include, ignore, unignore);
    return RVX_MUSIC_TREE_COMPLETE;
}

static unsigned name_length(const char *name, unsigned limit, unsigned *extension)
{
    if (!name)
        return 0;
    unsigned n = 0, suffix = 0;
    for (; name[n]; n++) {
        if (n == limit || name[n] == '/' || name[n] == '\\' || name[n] == ':')
            return 0;
        if (name[n] == '.')
            suffix = n + 1;
    }
    if ((n == 1 && name[0] == '.') || (n == 2 && name[0] == '.' && name[1] == '.') ||
        !shared_utf8((const uint8_t *)name, n))
        return 0;
    *extension = suffix ? suffix : n;
    return n;
}

struct music_tree_frame {
    struct osos_directory_iterator dir;
    uint16_t length;
    uint8_t include;
};

enum rvx_music_tree_result rvx_music_tree_walk(rvx_music_tree_visit_fn visit,
                                              rvx_music_tree_cancel_fn cancelled,
                                              void *context)
{
    if (cancelled_now(cancelled, context))
        return RVX_MUSIC_TREE_CANCELLED;

    struct osos_path path;
    osos_path_init(&path, "/Music");
    int directory;
    if (legacy_stat(&path, &directory) || !directory)
        return RVX_MUSIC_TREE_UNAVAILABLE;

    struct osos_native_path_string entry;
    osos_path_string_init(&entry);
    struct music_tree_frame frames[MAX_DIRECTORIES];
    unsigned depth = 0, length = sizeof "/Music" - 1;
    int include = 1;
    /* Rockbox's default scan root is /. Inherit its markers without walking
     * the rest of the volume. */
    enum rvx_music_tree_result result = markers(&path, 0, &include, &entry,
                                                cancelled, context);
    if (result != RVX_MUSIC_TREE_COMPLETE)
        goto done;
    osos_path_init(&path, "/Music");

    for (;;) {
        result = markers(&path, length, &include, &entry, cancelled, context);
        if (result != RVX_MUSIC_TREE_COMPLETE)
            break;
        struct music_tree_frame *frame = &frames[depth++];
        frame->length = length;
        frame->include = include;
        osos_directory_init(&frame->dir, path.text, 0);

        while (depth) {
            if (cancelled_now(cancelled, context)) {
                result = RVX_MUSIC_TREE_CANCELLED;
                goto done;
            }
            frame = &frames[depth - 1];
            uint8_t is_directory;
            if (!osos_directory_next(&frame->dir, &entry, &is_directory)) {
                osos_directory_destroy(&frame->dir);
                --depth;
                continue;
            }
            if (is_directory ? depth == MAX_DIRECTORIES : !frame->include)
                continue;
            const char *name = osos_path_string_text(&entry);
            unsigned start = frame->length + 1, extension;
            unsigned n = name_length(name, SHARED_PATH_MAX - start, &extension);
            if (!n || (!is_directory &&
                       (marker_name(name, ignore_marker + 1) ||
                        marker_name(name, unignore_marker + 1))))
                continue;
            path.text[start - 1] = '/';
            memcpy(path.text + start, name, n + 1);
            length = start + n;
            if (is_directory) {
                if (length + 2 > SHARED_PATH_MAX)
                    continue;
                include = frame->include;
                break;
            }
            if (visit(context, &path, length, start, start + extension)) {
                result = RVX_MUSIC_TREE_CANCELLED;
                goto done;
            }
        }
        if (!depth)
            break;
    }
done:
    while (depth)
        osos_directory_destroy(&frames[--depth].dir);
    osos_path_string_destroy(&entry);
    return result;
}
