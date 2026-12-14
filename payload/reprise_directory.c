/* SPDX-License-Identifier: GPL-3.0-only */
#include <stddef.h>
#include <stdint.h>

#include "native/bindings.h"
#include "patch.h"
#include "renew_layout.h"
#include "rvx/shared_path.h"
#include "../rvx-sdk/osos-2.0.5.h"

struct fat_entry {
    uint8_t short_name[11];
    uint8_t attributes;
    uint8_t unused[52];
    uint32_t long_slots, last_slot, checksum, long_sector;
};

static struct shared_scan *active_scan;
static void *scan_task;

struct position {
    void *volume;
    uint32_t start, sector, slot;
};

static struct position system_root;
static uint32_t generation, changes_in_progress;
extern uint32_t cfw_rvx_lock(void);
extern void cfw_rvx_unlock(uint32_t);

_Static_assert(offsetof(struct fat_entry, long_slots) == 64,
               "FAT LFN descriptor offset");
_Static_assert(offsetof(struct fat_entry, long_sector) == 76, "FAT LFN sector offset");

typedef struct directory_ref *(*lookup_fn)(void *, struct directory_ref *, const char *,
                                           void *, unsigned, uint32_t);
typedef void (*release_fn)(struct directory_ref *);

static int system_root_name(const char *name)
{
    for (const char *root = &RENEW_ROOT[1]; *root; root++)
        if (shared_ascii_lower((uint8_t)*name++) != shared_ascii_lower((uint8_t)*root))
            return 0;
    return !*name;
}

static int is_directory(const struct directory_ref *ref)
{
    return ref && ref->entry && (ref->entry->attributes & 0x10);
}

static void *current_task(void)
{
    return ((void *(*)(void))ADDR_Thread_GetCurrentRecord)();
}

void cfw_reprise_scan(struct shared_scan *scan, int enable)
{
    void *task = enable ? current_task() : NULL;
    uint32_t irq = cfw_rvx_lock();
    if (enable && task && !active_scan) {
        active_scan = scan;
        scan_task = task;
    } else if (!enable && active_scan == scan) {
        active_scan = NULL;
        scan_task = NULL;
    }
    cfw_rvx_unlock(irq);
}

/* Only the importing task can dereference its live path. A hint identifies
 * both ends of one edge of that path, not a globally cached sector/name. */
static const struct shared_position *scan_position(const struct shared_scan *scan,
                                                   const struct directory_ref *parent,
                                                   const char *name)
{
    for (unsigned i = 0; i < scan->depth; i++) {
        const struct shared_hint *h = &scan->path[i];
        if (!h->position.start || h->volume != parent->volume ||
            h->parent_sector != parent->sector || h->parent_slot != parent->slot)
            continue;
        const char *p = h->name;
        unsigned j = 0;
        while (p[j] && p[j] == name[j])
            j++;
        if (!p[j] && !name[j])
            return &h->position;
    }
    return NULL;
}

/* The native matcher builds a fresh reference, including its long-name slots.
 * A seven-letter name fits in one LFN slot, possibly in the preceding sector. */
PATCH_ARM struct directory_ref *cfw_reprise_lookup(void *cursor,
                                                   struct directory_ref *parent,
                                                   const char *name, void *work,
                                                   unsigned mode)
{
    lookup_fn lookup = (lookup_fn)OSOS_FAT_LOOKUP_FROM_SECTOR;
    if (active_scan && !cursor && !mode) {
        void *task = current_task();
        uint32_t state = cfw_rvx_lock();
        struct shared_scan *scan = task == scan_task ? active_scan : NULL;
        cfw_rvx_unlock(state);
        const struct shared_position *pos = scan ? scan_position(scan, parent, name) : NULL;
        if (pos) {
            typedef uint32_t (*clock_fn)(void);
            uint32_t start = ((clock_fn)ADDR_Clock_GetMicroseconds)();
            struct directory_ref *match = lookup(NULL, parent, name, work, mode, pos->start);
            uint32_t elapsed = ((clock_fn)ADDR_Clock_GetMicroseconds)() - start;
            uint32_t irq = cfw_rvx_lock();
            int valid = active_scan == scan && is_directory(match) &&
                        match->volume == parent->volume && match->sector == pos->sector &&
                        match->slot == pos->slot;
            if (valid) {
                scan->seeded++;
                scan->seeded_us += elapsed;
            } else if (active_scan == scan) {
                scan->missed++;
                scan->missed_us += elapsed;
            }
            cfw_rvx_unlock(irq);
            if (valid)
                return match;
            if (match)
                ((release_fn)OSOS_FAT_RELEASE_DIRECTORY)(match);
        }
    }
    if (cursor || !parent->root || !system_root_name(name))
        return lookup(cursor, parent, name, work, mode, UINT32_MAX);

    uint32_t irq = cfw_rvx_lock();
    struct position saved = system_root;
    uint32_t epoch = generation;
    cfw_rvx_unlock(irq);

    if (saved.start && saved.volume == parent->volume) {
        struct directory_ref *ref = lookup(NULL, parent, name, work, mode, saved.start);
        irq = cfw_rvx_lock();
        int valid = epoch == generation && is_directory(ref) &&
                    ref->sector == saved.sector && ref->slot == saved.slot;
        if (!valid && epoch == generation)
            system_root.volume = NULL;
        cfw_rvx_unlock(irq);
        if (valid)
            return ref;
        if (ref)
            ((release_fn)OSOS_FAT_RELEASE_DIRECTORY)(ref);
    }

    struct directory_ref *ref = lookup(NULL, parent, name, work, mode, UINT32_MAX);
    if (is_directory(ref) && ref->entry->long_slots <= 1) {
        uint32_t start = ref->entry->long_slots ? ref->entry->long_sector : ref->sector;
        irq = cfw_rvx_lock();
        if (epoch == generation && !changes_in_progress && start)
            system_root = (struct position){parent->volume, start, ref->sector, ref->slot};
        cfw_rvx_unlock(irq);
    }
    return ref;
}

/* A lookup that overlaps an unmount or a media reload must never republish an old
 * sector. */
static void begin_change(void)
{
    uint32_t irq = cfw_rvx_lock();
    system_root.volume = NULL;
    if (active_scan) {
        active_scan->stale = 1;
        active_scan = NULL;
        scan_task = NULL;
    }
    generation++;
    changes_in_progress++;
    cfw_rvx_unlock(irq);
}

uint32_t cfw_reprise_generation(void)
{
    uint32_t irq = cfw_rvx_lock();
    uint32_t epoch = generation;
    cfw_rvx_unlock(irq);
    return epoch;
}

static void end_change(void)
{
    uint32_t irq = cfw_rvx_lock();
    changes_in_progress--;
    generation++;
    cfw_rvx_unlock(irq);
}

PATCH_ARM void cfw_reprise_invalidate_volume(void *volume)
{
    begin_change();
    ((void (*)(void *))OSOS_FAT_INVALIDATE_VOLUME)(volume);
    end_change();
}

int cfw_reprise_reload_database(void *database)
{
    begin_change();
    int result = ((int (*)(void *))OSOS_MEDIA_DATABASE_RELOAD)(database);
    end_change();
    return result;
}
