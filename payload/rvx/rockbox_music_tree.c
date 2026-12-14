/* SPDX-License-Identifier: GPL-3.0-only */
#include "rockbox_music_tree.h"
#include "../osos.h"
#include "../usb_mode.h"
#include "directory.h"
#include "internal.h"
#include "shared_path.h"
#include "../../rvx-sdk/rv_libc.h"

enum { LEGACY_NOT_FOUND = -43 };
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

struct music_tree_walk {
    rvx_music_tree_visit_fn visit;
    rvx_music_tree_cancel_fn cancelled;
    rvx_music_tree_filter_fn filter;
    void *context;
    uint32_t directories, directory_us, stats, stat_us;
};

static int cancelled_now(const struct music_tree_walk *walk)
{
    return walk->cancelled && walk->cancelled(walk->context);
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

/* cfw_settings_boot has read the runtime from volume 0 and blocks SCSI
 * yields until cfw_usb_mode_ready, after this synchronous call. DiskClient
 * isn't published during bootstrap. Never grant this exception after boot. */
static int boot_volume_available(void)
{
    return cfw_usb_mode_status().current == USB_INACTIVE;
}

/* FAT and HFS+ resolve these names case-insensitively. Never touch an
 * existing entry (even a regular file), or infer absence from an I/O error.
 * No completion marker: upgrades and failed creates retry on the next boot. */
void rvx_prepare_media_folders(void)
{
    static const char *const roots[] = {
        "/Music", "/Audiobooks", "/Podcasts", "/Playlists", "/Recordings",
    };
    typedef int (*directory_fn)(const char *, uint32_t);
    unsigned checked = 0, created = 0;
    for (unsigned i = 0; i < sizeof roots / sizeof *roots && boot_volume_available(); i++) {
        struct osos_path path;
        osos_path_init(&path, roots[i]);
        int status = legacy_stat(&path, NULL);
        if (status == LEGACY_NOT_FOUND && boot_volume_available()) {
            status = ((directory_fn)OSOS_DIRECTORY_CREATE_WITH_PARENTS)(roots[i], 0);
            if (!status)
                created |= 1u << i;
        }
        if (status)
            rvx_boot_log_pair("MEDIA: ROOT STATUS", i, (uint32_t)status);
        checked++;
    }
    rvx_boot_log_pair("MEDIA: CHECKED CREATED-MASK", checked, created);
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

struct fat_cursor {
    const uint8_t *entry;
    const struct directory_ref *current;
};

/* DirectoryIterator_Next (0x081e54e8) discards size and the two other
 * filesystem outputs. Use its underlying overload, as at 0x080891a8. */
#ifndef MUSIC_TREE_NEXT
#define MUSIC_TREE_NEXT 0x081e5520

/* Resolve the sole handle in this nonrecursive iterator's deque (081e5520,
 * 083d4dfc) exactly as FAT Next does at 081b2ec0/08392658. Unlike the last
 * cursor at fs+0x60, this object belongs to this iterator until close. */
static struct fat_cursor fat_cursor(const struct osos_directory_iterator *dir,
                                    struct shared_hint *hint)
{
    struct fat_cursor cursor = {0};
    if (dir->state[0x2c / 4] != 1)
        return cursor;
    int32_t handle = *(const int32_t *)(uintptr_t)dir->state[0xc / 4];
    uint32_t state = cfw_rvx_lock();
    const uint32_t *volume = (const uint32_t *)(uintptr_t)dir->state[1];
    const uint32_t *fs = (const uint32_t *)(uintptr_t)volume[2];
    if (fs && fs[0] == 0x089947e0u) {
        const uint32_t *header = (const uint32_t *)(uintptr_t)fs[0x54 / 4];
        const uint32_t *node = (const uint32_t *)(uintptr_t)header[1];
        while (node && (int32_t)node[4] != handle)
            node = (const uint32_t *)(uintptr_t)node[(int32_t)node[4] < handle ? 3 : 2];
        if (node) {
            const uint32_t *entry = (const uint32_t *)(uintptr_t)node[5];
            const struct directory_ref *parent =
                (const struct directory_ref *)(uintptr_t)entry[0x248 / 4];
            cursor.entry = (const uint8_t *)entry;
            cursor.current = (const struct directory_ref *)(uintptr_t)entry[0x244 / 4];
            hint->volume = parent->volume;
            hint->parent_sector = parent->sector;
            hint->parent_slot = parent->slot;
        }
    }
    cfw_rvx_unlock(state);
    return cursor;
}
#endif

struct dir_entry {
    union {
        uint32_t metadata[3];
        struct shared_position position;
    };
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
                                                 struct shared_hint *hint,
                                                 const struct music_tree_walk *walk)
{
    typedef int (*next_fn)(struct osos_directory_iterator *, struct osos_native_path_string *,
                           uint8_t *, uint8_t *, uint32_t *, uint32_t *, uint32_t *);
    struct osos_directory_iterator dir;
    struct dir_page *last = NULL;
    int ignore = 0, unignore = 0;
    enum rvx_music_tree_result result = RVX_MUSIC_TREE_COMPLETE;
    osos_directory_init(&dir, path, 0);
    struct fat_cursor cursor = fat_cursor(&dir, hint);
    uint32_t previous = 0;
    for (;;) {
        if (cancelled_now(walk)) {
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
        /* 082db3a4 copies the time/date and size from the actual short entry.
         * The previous short entry precedes *all* LFN slots for this one,
         * even across noncontiguous sectors. Never guess sector - 1. */
        struct shared_position position = {0};
        if (cursor.entry && *(const uint32_t *)(cursor.entry + 0x128) == metadata[0] &&
            !memcmp(cursor.entry + 0x11, name, n + 1)) {
            metadata[1] = *(const uint16_t *)(cursor.entry + 0x122);
            metadata[2] = *(const uint16_t *)(cursor.entry + 0x124);
            if (cursor.current) {
                if (directory && previous && previous != cursor.current->first_sector)
                    position = (struct shared_position){
                        previous, cursor.current->sector, cursor.current->slot};
                previous = cursor.current->sector;
            }
        } else {
            metadata[2] = UINT32_MAX;
        }
        /* Even rejected files can anchor the next directory's long name. */
        if (!directory && walk->filter && !walk->filter(walk->context, name, n, extension))
            continue;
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
        if (directory)
            e->position = position;
        else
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

static enum rvx_music_tree_result walk_root(const char *root, struct music_tree_walk *walk,
                                            struct shared_scan *scan)
{
    if (cancelled_now(walk))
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
    struct music_tree_frame frames[SHARED_MAX_DIRECTORIES];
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
        scan->depth = depth - 1;
        uint32_t start_us = NATIVE_CALL(Clock_GetMicroseconds)();
        result = list_directory(frame, length ? path.text : "/", &entry,
                                &scan->path[depth - 1], walk);
        walk->directory_us += NATIVE_CALL(Clock_GetMicroseconds)() - start_us;
        walk->directories++;
        if (result != RVX_MUSIC_TREE_COMPLETE)
            break;

        while (depth) {
            if (cancelled_now(walk)) {
                result = RVX_MUSIC_TREE_CANCELLED;
                goto done;
            }
            frame = &frames[depth - 1];
            scan->depth = depth - 1;
            if (frame->first && frame->pos == frame->first->used)
                pop_page(frame);
            if (!frame->first) {
                --depth;
                continue;
            }
            const struct dir_entry *e = (void *)((uint8_t *)frame->first->data + frame->pos);
            unsigned n = e->length, start = frame->length + 1;
            frame->pos += entry_bytes(n);
            if (e->directory ? depth == SHARED_MAX_DIRECTORIES : !frame->include)
                continue;
            path.text[start - 1] = '/';
            memcpy(path.text + start, e->name, n + 1);
            length = start + n;
            if (!frame->length && shared_reserved_root((const uint8_t *)path.text, length))
                continue;
            if (e->directory) {
                if (length + 2 > SHARED_PATH_MAX)
                    continue;
                scan->path[depth - 1].name = e->name;
                scan->path[depth - 1].position = e->position;
                include = frame->include;
                break;
            }
            uint32_t fallback[3];
            const uint32_t *metadata = e->metadata;
            if (metadata[2] == UINT32_MAX) {
                uint32_t stat[0x48 / 4];
                start_us = NATIVE_CALL(Clock_GetMicroseconds)();
                int status = NATIVE_CALL(File_GetStat)(&path, stat, NULL);
                walk->stat_us += NATIVE_CALL(Clock_GetMicroseconds)() - start_us;
                walk->stats++;
                if (status) {
                    result = RVX_MUSIC_TREE_UNAVAILABLE;
                    goto done;
                }
                fallback[0] = stat[6];
                fallback[1] = stat[2];
                fallback[2] = UINT32_MAX;
                metadata = fallback;
            }
            if (walk->visit(walk->context, &path, length, start, start + e->extension, metadata)) {
                result = RVX_MUSIC_TREE_CANCELLED;
                goto done;
            }
        }
        if (!depth)
            break;
    }
done:
    scan->depth = 0;
    while (depth) {
        struct music_tree_frame *frame = &frames[--depth];
        while (frame->first)
            pop_page(frame);
    }
    osos_path_string_destroy(&entry);
    return result;
}

static int setting_space(unsigned c)
{
    return c == ' ' || c == '\t';
}

/* Match the key across read boundaries. Only the trimmed value is bounded:
 * neither a long unrelated line nor extra indentation may hide a setting. */
static int read_root_setting(void *file, char *out)
{
    static const char key[] = "database scan paths";
    enum { KEY, VALUE, OTHER } state = KEY;
    unsigned matched = 0, length = 0, end = 0;
    int found = 0;
    uint32_t size;
    if (osos_file_size(file, &size) || size > CONFIG_LIMIT)
        return -1;
    for (uint32_t left = size; left;) {
        uint8_t block[192];
        uint32_t bytes = left < sizeof block ? left : sizeof block, got;
        if (osos_file_read(file, block, bytes, &got) || got != bytes)
            return -1;
        unsigned i = left == size && got >= 3 && !memcmp(block, "\xef\xbb\xbf", 3) ? 3 : 0;
        left -= got;
        for (; i < got; i++) {
            unsigned c = block[i];
            if (c == '\n' || c == '\r') {
                if (state == KEY && !key[matched])
                    return -1; /* explicit key without a colon */
                state = KEY;
                matched = 0;
            } else if (state == KEY) {
                if (setting_space(c) && (!matched || !key[matched]))
                    continue;
                if (!key[matched]) {
                    if (c != ':' || found)
                        return -1;
                    found = 1;
                    state = VALUE;
                } else if (shared_ascii_lower(c) == (unsigned)key[matched]) {
                    matched++;
                } else {
                    state = OTHER;
                }
            } else if (state == VALUE) {
                if (!length && setting_space(c))
                    continue;
                if (length < ROOT_TEXT)
                    out[length] = c;
                length++;
                if (!setting_space(c)) {
                    if (!c || length > ROOT_TEXT)
                        return -1;
                    end = length;
                }
            }
        }
    }
    if ((state == KEY && !key[matched]) || (found && !end))
        return -1;
    out[end] = 0;
    return found;
}

static int configured_roots(char *setting, const char **roots)
{
    struct osos_path path;
    osos_path_init(&path, "/.rockbox/config.cfg");
    void *file;
    int status = osos_file_open(&path, 1, &file);
    int configured = 0;
    if (!status) {
        configured = read_root_setting(file, setting);
        osos_file_close(file);
    } else if (status != LEGACY_NOT_FOUND) {
        return -1;
    }
    if (configured < 0)
        return -1;
    if (!configured) {
        roots[0] = "/"; /* Rockbox's default on the Classic */
        return 1;
    }

    /* Validate the whole list before starting any walk, even if it includes
     * the volume root. Reserved system folders are exclusions, not syntax errors. */
    int count = 0;
    unsigned entries = 0;
    for (char *root = setting; root;) {
        if (++entries > ROOT_COUNT)
            return -1;
        while (setting_space(*root))
            root++;
        char *end = root;
        while (*end && *end != ':')
            end++;
        char *next = *end ? end + 1 : NULL;
        while (end > root && setting_space(end[-1]))
            end--;
        if (end == root || root[0] != '/' || root[1] == '/')
            return -1;
        if (end > root + 1 && end[-1] == '/')
            end--;
        *end = 0;
        unsigned bytes = end - root;
        const uint8_t *p = (const uint8_t *)root;
        if (bytes != 1 && !shared_path_syntax(p, bytes))
            return -1;
        if (!shared_reserved_root(p, bytes))
            roots[count++] = root;
        root = next;
    }
    return count;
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
                                              void *context, rvx_music_tree_filter_fn filter)
{
    struct music_tree_walk walk = {
        .visit = visit, .cancelled = cancelled, .filter = filter, .context = context,
    };
    if (cancelled_now(&walk))
        return RVX_MUSIC_TREE_CANCELLED;
    char setting[ROOT_TEXT + 1];
    const char *roots[ROOT_COUNT];
    int count = configured_roots(setting, roots);
    if (count <= 0)
        return RVX_MUSIC_TREE_UNAVAILABLE;
    struct shared_scan *scan = osos_import_alloc(sizeof *scan);
    if (!scan)
        return RVX_MUSIC_TREE_UNAVAILABLE;
    memset(scan, 0, sizeof *scan);
    cfw_reprise_scan(scan, 1);
    enum rvx_music_tree_result result = RVX_MUSIC_TREE_COMPLETE;
    for (int i = 0; i < count; i++) {
        int redundant = 0;
        for (int j = 0; j < count && !redundant; j++)
            if (i != j && covers(roots[j], roots[i]) &&
                (j < i || !covers(roots[i], roots[j])))
                redundant = 1;
        if (!redundant) {
            result = walk_root(roots[i], &walk, scan);
            if (result != RVX_MUSIC_TREE_COMPLETE || scan->stale)
                break;
        }
    }
    cfw_reprise_scan(scan, 0);
    if (scan->stale)
        result = RVX_MUSIC_TREE_UNAVAILABLE;
    rvx_boot_log_pair("TREE: DIR COUNT US", walk.directories, walk.directory_us);
    rvx_boot_log_pair("TREE: STAT COUNT US", walk.stats, walk.stat_us);
    rvx_boot_log_pair("TREE: FAT HIT COUNT US", scan->seeded, scan->seeded_us);
    rvx_boot_log_pair("TREE: FAT MISS COUNT US", scan->missed, scan->missed_us);
    osos_import_free(scan);
    return result;
}
