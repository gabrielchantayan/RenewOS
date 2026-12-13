/* SPDX-License-Identifier: GPL-3.0-only */
#include "rockbox_music_tree.h"
#include "../osos.h"
#include "directory.h"
#include "internal.h"
#include "shared_path.h"
#include "../../rvx-sdk/rv_libc.h"

enum { MAX_DIRECTORIES = 16, LEGACY_NOT_FOUND = -43 };
/* Native Rockbox settings.h MAX_PATHLIST and tagcache.c MAX_STATIC_ROOTS. */
enum { ROOT_TEXT = 160, ROOT_COUNT = 12, CONFIG_LIMIT = 64 * 1024 };
_Static_assert(sizeof(((struct osos_path *)0)->text) == SHARED_PATH_MAX + 1,
               "legacy path size");

static const char ignore_marker[] = "database.ignore";
static const char unignore_marker[] = "database.unignore";

static int marker_name(const char *name, const char *lower)
{
    if (!name)
        return 0;
    if (*name == '.')
        name++;
    while (*lower) {
        if (shared_ascii_lower((unsigned char)*name++) != (unsigned char)*lower++)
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

/* Only configured roots skip their parents. Probe those ancestors explicitly;
 * inside the tree, find markers as part of the single directory read. */
static enum rvx_music_tree_result ancestor_markers(struct osos_path *path, unsigned length,
                                                   int *include)
{
    static const char *const markers[] = {
        "/database.ignore", "/database.unignore", "/.database.ignore", "/.database.unignore",
    };
    int found[2] = {0};
    for (unsigned i = 0; i < 4; i++) {
        if (found[i & 1])
            continue;
        memcpy(path->text + length, markers[i], strlen(markers[i]) + 1);
        int status = legacy_stat(path, NULL);
        if (status && status != LEGACY_NOT_FOUND)
            return RVX_MUSIC_TREE_UNAVAILABLE;
        found[i & 1] = !status;
    }
    inherit_markers(include, found[0], found[1]);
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

/* DirectoryIterator_Next (0x081e54e8) discards size and the two other
 * filesystem outputs. Use its underlying overload, as at 0x080891a8. */
#ifndef MUSIC_TREE_NEXT
#define MUSIC_TREE_NEXT 0x081e5520

/* The FAT driver returns only size (0x081b3010), but keeps the current
 * directory entry at +0x60 until next/close (0x081b2fe0 / 0x081b2d9c).
 * Its FAT time/date words at +4+0x11e are populated at 0x082db3fc.
 * Sample only while the iterator owns the volume and no task can advance
 * another cursor. If preempted between Next and here, use the stat path. */
static int fat_time(const struct osos_directory_iterator *dir, const char *name,
                    unsigned length, uint32_t metadata[3])
{
    uint32_t state = cfw_rvx_lock();
    const uint32_t *volume = (const uint32_t *)(uintptr_t)dir->state[1];
    const uint32_t *fs = (const uint32_t *)(uintptr_t)volume[2];
    int found = 0;
    if (fs && fs[0] == 0x089947e0u) {
        const uint8_t *entry = (const uint8_t *)(uintptr_t)fs[0x60 / 4];
        if (entry && *(const uint32_t *)(entry + 0x128) == metadata[0] &&
            !memcmp(entry + 0x11, name, length + 1)) {
            metadata[1] = *(const uint16_t *)(entry + 0x122);
            metadata[2] = *(const uint16_t *)(entry + 0x124);
            found = 1;
        }
    }
    cfw_rvx_unlock(state);
    return found;
}
#endif

struct dir_entry {
    uint32_t metadata[3];
    uint16_t length, extension;
    uint8_t directory;
    char name[];
};

struct dir_page {
    struct dir_page *next;
    unsigned used;
    uint32_t data[256];
};

struct music_tree_frame {
    struct dir_page *first;
    unsigned pos;
    uint16_t length;
    uint8_t include;
};

static void pop_page(struct music_tree_frame *frame)
{
    struct dir_page *page = frame->first;
    frame->first = page->next;
    frame->pos = 0;
    osos_import_free(page);
}

static unsigned entry_bytes(unsigned n)
{
    return (offsetof(struct dir_entry, name) + n + 1 + 3) & ~3u;
}

/* Marker files are not necessarily first. Buffer one listing per active
 * depth so no audio is opened before both marker decisions are known. */
static enum rvx_music_tree_result list_directory(struct music_tree_frame *frame,
                                                 const char *path,
                                                 struct osos_native_path_string *entry,
                                                 rvx_music_tree_cancel_fn cancelled,
                                                 void *context)
{
    typedef int (*next_fn)(struct osos_directory_iterator *, struct osos_native_path_string *,
                           uint8_t *, uint8_t *, uint32_t *, uint32_t *, uint32_t *);
    struct osos_directory_iterator dir;
    struct dir_page *last = NULL;
    int ignore = 0, unignore = 0;
    enum rvx_music_tree_result result = RVX_MUSIC_TREE_COMPLETE;
    osos_directory_init(&dir, path, 0);
    for (;;) {
        if (cancelled_now(cancelled, context)) {
            result = RVX_MUSIC_TREE_CANCELLED;
            break;
        }
        uint8_t directory, hidden;
        uint32_t metadata[3] = {0};
        if (!((next_fn)MUSIC_TREE_NEXT)(&dir, entry, &directory, &hidden, metadata,
                                        metadata + 1, metadata + 2))
            break;
        const char *name = osos_path_string_text(entry);
        if (marker_name(name, ignore_marker)) {
            ignore = 1;
            continue;
        }
        if (marker_name(name, unignore_marker)) {
            unignore = 1;
            continue;
        }
        unsigned extension;
        unsigned n = name_length(name, SHARED_PATH_MAX - frame->length - 1, &extension);
        if (!n)
            continue;
        if (!directory && !fat_time(&dir, name, n, metadata))
            metadata[2] = UINT32_MAX;
        unsigned bytes = entry_bytes(n);
        if (!last || bytes > sizeof last->data - last->used) {
            struct dir_page *page = osos_import_alloc(sizeof *page);
            if (!page) {
                result = RVX_MUSIC_TREE_UNAVAILABLE;
                break;
            }
            page->used = 0;
            page->next = NULL;
            if (last)
                last->next = page;
            else
                frame->first = page;
            last = page;
        }
        struct dir_entry *e = (void *)((uint8_t *)last->data + last->used);
        memcpy(e->metadata, metadata, sizeof metadata);
        e->directory = directory;
        e->length = n;
        e->extension = extension;
        memcpy(e->name, name, n + 1);
        last->used += bytes;
    }
    osos_directory_destroy(&dir);
    int include = frame->include;
    inherit_markers(&include, ignore, unignore);
    frame->include = include;
    return result;
}

static enum rvx_music_tree_result walk_root(const char *root, rvx_music_tree_visit_fn visit,
                                            rvx_music_tree_cancel_fn cancelled, void *context)
{
    if (cancelled_now(cancelled, context))
        return RVX_MUSIC_TREE_CANCELLED;

    unsigned length = root[1] ? strlen(root) : 0;
    struct osos_path path;
    osos_path_init(&path, length ? root : "");
    if (length) {
        int directory;
        int status = legacy_stat(&path, &directory);
        if (status)
            return status == LEGACY_NOT_FOUND ? RVX_MUSIC_TREE_COMPLETE : RVX_MUSIC_TREE_UNAVAILABLE;
        if (!directory)
            return RVX_MUSIC_TREE_COMPLETE;
    }

    struct osos_native_path_string entry;
    osos_path_string_init(&entry);
    struct music_tree_frame frames[MAX_DIRECTORIES];
    unsigned depth = 0;
    int include = 1;
    enum rvx_music_tree_result result;
    /* A configured subfolder still inherits the marker policy of its parents. */
    for (unsigned at = 0; at < length; at++) {
        if (path.text[at] != '/')
            continue;
        result = ancestor_markers(&path, at, &include);
        if (result != RVX_MUSIC_TREE_COMPLETE)
            goto done;
        memcpy(path.text + at, root + at, length - at + 1);
    }

    for (;;) {
        struct music_tree_frame *frame = &frames[depth++];
        *frame = (struct music_tree_frame){.length = length, .include = include};
        result = list_directory(frame, length ? path.text : "/", &entry, cancelled, context);
        if (result != RVX_MUSIC_TREE_COMPLETE)
            break;

        while (depth) {
            if (cancelled_now(cancelled, context)) {
                result = RVX_MUSIC_TREE_CANCELLED;
                goto done;
            }
            frame = &frames[depth - 1];
            if (frame->first && frame->pos == frame->first->used)
                pop_page(frame);
            if (!frame->first) {
                --depth;
                continue;
            }
            const struct dir_entry *e = (void *)((uint8_t *)frame->first->data + frame->pos);
            unsigned n = e->length, start = frame->length + 1;
            frame->pos += entry_bytes(n);
            if (e->directory ? depth == MAX_DIRECTORIES : !frame->include)
                continue;
            path.text[start - 1] = '/';
            memcpy(path.text + start, e->name, n + 1);
            length = start + n;
            if (!frame->length && shared_reserved_root((const uint8_t *)path.text, length))
                continue;
            if (e->directory) {
                if (length + 2 > SHARED_PATH_MAX)
                    continue;
                include = frame->include;
                break;
            }
            uint32_t fallback[3];
            const uint32_t *metadata = e->metadata;
            if (metadata[2] == UINT32_MAX) {
                uint32_t stat[0x48 / 4];
                if (NATIVE_CALL(File_GetStat)(&path, stat, NULL)) {
                    result = RVX_MUSIC_TREE_UNAVAILABLE;
                    goto done;
                }
                fallback[0] = stat[6];
                fallback[1] = stat[2];
                fallback[2] = UINT32_MAX;
                metadata = fallback;
            }
            if (visit(context, &path, length, start, start + e->extension, metadata)) {
                result = RVX_MUSIC_TREE_CANCELLED;
                goto done;
            }
        }
        if (!depth)
            break;
    }
done:
    while (depth) {
        struct music_tree_frame *frame = &frames[--depth];
        while (frame->first)
            pop_page(frame);
    }
    osos_path_string_destroy(&entry);
    return result;
}

static int copy_root_setting(char *out, const char *line, unsigned n)
{
    const char key[] = "database scan paths:";
    unsigned start = sizeof key - 1;
    if (n < start || memcmp(line, key, start))
        return 0;
    while (start < n && (line[start] == ' ' || line[start] == '\t'))
        start++;
    while (n > start && (line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t'))
        n--;
    if (n == start || n - start > ROOT_TEXT)
        return 0;
    memcpy(out, line + start, n - start);
    out[n - start] = 0;
    return 1;
}

static int configured_roots(char *out)
{
    struct osos_path path;
    osos_path_init(&path, "/.rockbox/config.cfg");
    void *file;
    int status = osos_file_open(&path, 1, &file);
    if (status)
        return status == LEGACY_NOT_FOUND ? 0 : -1;
    char line[ROOT_TEXT + 32], block[192];
    unsigned length = 0;
    uint32_t left;
    int found = -1;
    if (!osos_file_size(file, &left) && left <= CONFIG_LIMIT) {
        found = 0;
        while (left && !found) {
            uint32_t bytes = left < sizeof block ? left : sizeof block, got;
            if (osos_file_read(file, block, bytes, &got) || got != bytes) {
                found = -1;
                break;
            }
            left -= got;
            for (unsigned i = 0; i < got; i++) {
                if (block[i] == '\n') {
                    if (length < sizeof line && (found = copy_root_setting(out, line, length)))
                        break;
                    length = 0;
                } else if (length < sizeof line) {
                    line[length++] = block[i];
                }
            }
        }
        if (!found && !left && length < sizeof line)
            found = copy_root_setting(out, line, length);
    }
    osos_file_close(file);
    return found;
}

/* Match FAT's ASCII-insensitive directory spelling at a segment boundary. */
static int covers(const char *parent, const char *path)
{
    unsigned i = 0;
    while (parent[i] && shared_ascii_lower((uint8_t)parent[i]) ==
                        shared_ascii_lower((uint8_t)path[i]))
        i++;
    return !parent[i] && (i == 1 || !path[i] || path[i] == '/');
}

enum rvx_music_tree_result rvx_music_tree_walk(rvx_music_tree_visit_fn visit,
                                              rvx_music_tree_cancel_fn cancelled,
                                              void *context)
{
    if (cancelled_now(cancelled, context))
        return RVX_MUSIC_TREE_CANCELLED;
    char setting[ROOT_TEXT + 1];
    const char *roots[ROOT_COUNT];
    unsigned count = 0;
    int configured = configured_roots(setting);
    if (configured < 0)
        return RVX_MUSIC_TREE_UNAVAILABLE;
    if (configured) {
        for (char *path = setting; path && count < ROOT_COUNT;) {
            char *next = path;
            while (*next && *next != ':')
                next++;
            char *end = next;
            next = *next ? next + 1 : NULL;
            while (end > path + 1 && end[-1] == '/')
                end--;
            *end = 0;
            unsigned bytes = end - path;
            if ((bytes == 1 && path[0] == '/') ||
                shared_path_valid((const uint8_t *)path, bytes))
                roots[count++] = path;
            path = next;
        }
    } else {
        roots[count++] = "/"; /* Rockbox's default on the Classic */
    }
    for (unsigned i = 0; i < count; i++) {
        int redundant = 0;
        for (unsigned j = 0; j < count && !redundant; j++)
            if (i != j && covers(roots[j], roots[i]) &&
                (j < i || !covers(roots[i], roots[j])))
                redundant = 1;
        if (!redundant) {
            enum rvx_music_tree_result result = walk_root(roots[i], visit, cancelled, context);
            if (result != RVX_MUSIC_TREE_COMPLETE)
                return result;
        }
    }
    return RVX_MUSIC_TREE_COMPLETE;
}
