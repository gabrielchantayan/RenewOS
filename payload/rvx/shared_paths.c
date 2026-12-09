/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "../osos.h"
#include "shared_path.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_sites.h"
#include "../../rvx-sdk/rv_libc.h"

/* Preserve the native record size. Its compact path modes 0 and 1 keep their
 * Apple meanings; our modes store the full original path outside the record. */
enum {
    COMPACT_MODE = MediaRecord_path_mode - MediaRecord_path, COMPACT_PRESENT = 37,
    NATIVE_BAD_PATH = -50, PAGE_BYTES = 4096, PAGE_COUNT = 2048, KEY_BYTES = 6,
};
_Static_assert(PAGE_BYTES * PAGE_COUNT <= (1 << (4 * KEY_BYTES)), "offset fits in key");

static struct paths {
    void *owner;
    unsigned end;
    char *pages[PAGE_COUNT];
} *live;

/* Called before the new record is added to the master list. The retained path
 * is copied once. Only pages that are used consume heap space. */
int rvx_shared_path_set(void *record, const char *path, int lossless)
{
    static const char hex[] = "0123456789abcdef";
    char native[] = ":iPod_Control:Music:000000";
    const unsigned key_at = sizeof native - 1 - KEY_BYTES;
    void *owner = RV_FIELD(record, MediaRecord_track_data, void *);
    unsigned len = strlen(path);
    if (!shared_path_valid((const uint8_t *)path, len))
        return 0;
    if (!live) {
        struct paths *pool = osos_import_alloc(sizeof *pool);
        if (!pool)
            return 0;
        memset(pool, 0, sizeof *pool);
        pool->owner = owner;
        live = pool;
    } else if (live->owner != owner) {
        return 0;
    }
    unsigned at = live->end;
    if (at % PAGE_BYTES + len + 1 > PAGE_BYTES)
        at = (at + PAGE_BYTES - 1) & ~(PAGE_BYTES - 1);
    unsigned page = at / PAGE_BYTES;
    if (page >= PAGE_COUNT)
        return 0;
    if (!live->pages[page] && !(live->pages[page] = osos_import_alloc(PAGE_BYTES)))
        return 0;
    for (unsigned i = 0; i < KEY_BYTES; i++)
        native[key_at + KEY_BYTES - 1 - i] = hex[(at >> (4 * i)) & 0xf];
    if (NATIVE_CALL(SongRecord_StorePath)(record, native, sizeof native - 1))
        return 0;
    uint8_t *compact = (uint8_t *)record + MediaRecord_path;
    if (!compact[COMPACT_PRESENT] || compact[COMPACT_MODE] != 1 || compact[KEY_BYTES] ||
        memcmp(compact, native + key_at, KEY_BYTES))
        return 0;
    memcpy(live->pages[page] + at % PAGE_BYTES, path, len + 1);
    live->end = at + len + 1;
    compact[COMPACT_MODE] = lossless ? RenewSharedLosslessPathMode : RenewSharedPathMode;
    return 1;
}

static const char *find_shared(const uint8_t *key)
{
    if (!live || key[KEY_BYTES])
        return NULL;
    unsigned offset = 0;
    for (unsigned i = 0; i < KEY_BYTES; i++) {
        unsigned c = key[i];
        if (c >= '0' && c <= '9')
            c -= '0';
        else if (c >= 'a' && c <= 'f')
            c -= 'a' - 10;
        else
            return NULL;
        offset = (offset << 4) | c;
    }
    if (offset >= live->end)
        return NULL;
    return live->pages[offset / PAGE_BYTES] + offset % PAGE_BYTES;
}

static u32 expand_shared(u32 compact, u32 legacy, const void *next)
{
    const uint8_t *key = (const void *)compact;
    if (!key || (key[COMPACT_MODE] != RenewSharedPathMode &&
                 key[COMPACT_MODE] != RenewSharedLosslessPathMode))
        return rvx_next(next, compact, legacy, 0, 0, 0, 0);
    if (!legacy)
        return NATIVE_BAD_PATH;
    uint32_t irq = cfw_rvx_lock();
    const char *path = find_shared(key);
    osos_path_init((struct osos_path *)legacy, path ? path : "");
    cfw_rvx_unlock(irq);
    return path ? 0 : NATIVE_BAD_PATH;
}

void rvx_shared_paths_clear(void *track_data)
{
    uint32_t irq = cfw_rvx_lock();
    struct paths *pool = live;
    if (!pool || pool->owner != track_data) {
        cfw_rvx_unlock(irq);
        return;
    }
    live = NULL;
    cfw_rvx_unlock(irq);
    for (unsigned i = 0; i < PAGE_COUNT && pool->pages[i]; i++)
        osos_import_free(pool->pages[i]);
    osos_import_free(pool);
}

static u32 release_paths(u32 track_data, const void *next)
{
    u32 result = rvx_next(next, track_data, 0, 0, 0, 0, 0);
    rvx_shared_paths_clear((void *)track_data);
    return result;
}

int rvx_shared_paths_bind(void)
{
    static const struct rvx_hook hooks[] = {
        {RV_SITE_TrackData_DestroyStorage_call, (u32)release_paths, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_LegacyMediaPath_Expand_entry, (u32)expand_shared, 0, RV_HOOK_MODE_FILTER, 0},
    };
    for (unsigned i = 0; i < sizeof hooks / sizeof *hooks; i++)
        if (rvx_bind_core(&hooks[i]) != OK)
            return 0;
    return 1;
}
