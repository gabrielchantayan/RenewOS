/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../../payload/native/bindings.h"
#include "../../../rvx-sdk/osos-2.0.5.h"

static int threads[2];
static void *task = threads;
static void *get_thread(void) { return task; }
#undef ADDR_Thread_GetCurrentRecord
#define ADDR_Thread_GetCurrentRecord get_thread
static uint32_t now = UINT32_MAX - 1;
static uint32_t clock_us(void) { return now; }
#undef ADDR_Clock_GetMicroseconds
#define ADDR_Clock_GetMicroseconds clock_us

#define CFW_PATCH_H
#define PATCH_ARM
#undef OSOS_FAT_LOOKUP_FROM_SECTOR
#undef OSOS_FAT_RELEASE_DIRECTORY
#undef OSOS_FAT_INVALIDATE_VOLUME
#undef OSOS_MEDIA_DATABASE_RELOAD
#define OSOS_FAT_LOOKUP_FROM_SECTOR lookup_child
#define OSOS_FAT_RELEASE_DIRECTORY release_child
#define OSOS_FAT_INVALIDATE_VOLUME unmount
#define OSOS_MEDIA_DATABASE_RELOAD reload

struct directory_ref;
static struct directory_ref *lookup_child(void *, struct directory_ref *, const char *,
                                          void *, unsigned, uint32_t);
static void release_child(struct directory_ref *);
static void unmount(void *);
static int reload(void *);

#include "../../../payload/reprise_directory.c"

static struct fat_entry entry = {
    .attributes = 0x10, .long_slots = 1, .long_sector = 91};
static struct directory_ref child = {.entry = &entry, .sector = 127, .slot = 0};
static struct directory_ref parent = {.volume = &entry, .root = 1};
static unsigned full, seeded, released, locked;
static uint32_t seeded_from;
static int absent, change_during_search, miss_seed;

/* Each long name begins at the end of one sector, with its short entry
 * after a cluster jump. The lookup still has to see all of the LFN and
 * compare the requested name; a sector alone must never return a child. */
enum { SIBLINGS = 1024 };
static unsigned listing, sectors;
static void *expected_work;
static unsigned expected_mode;
static uint32_t sector(unsigned i)
{
    return 100 + 19 * (i ^ 0x155);
}
static struct directory_ref *lookup_listing(const char *name, uint32_t start)
{
    unsigned i = start == UINT32_MAX ? 0 : ((start - 100) / 19) ^ 0x155;
    for (; i < SIBLINGS; i++) {
        char long_name[40];
        sectors++;
        if (start != UINT32_MAX && start != sector(i))
            return NULL;
        start = UINT32_MAX;
        snprintf(long_name, sizeof long_name, "Long directory name %u", i);
        sectors++;
        if (!strcmp(name, long_name)) {
            child.sector = sector(i) + 7;
            child.slot = 1;
            return &child;
        }
    }
    return NULL;
}

uint32_t cfw_rvx_lock(void)
{
    assert(!locked);
    locked = 1;
    return 0;
}

void cfw_rvx_unlock(uint32_t state)
{
    assert(locked && state == 0);
    locked = 0;
}

static struct directory_ref *lookup_child(void *cursor, struct directory_ref *directory,
                                          const char *name, void *work, unsigned mode,
                                          uint32_t start)
{
    assert(!locked && !cursor && directory && name && work == expected_work &&
           mode == expected_mode);
    if (start == UINT32_MAX)
        full++;
    else {
        seeded_from = start;
        seeded++;
        now += 7;
        if (miss_seed)
            return NULL;
    }
    if (change_during_search) {
        begin_change();
        end_change();
        change_during_search = 0;
    }
    if (listing)
        return lookup_listing(name, start);
    return absent ? NULL : &child;
}

static struct directory_ref *find_name(const char *name)
{
    return cfw_reprise_lookup(NULL, &parent, name, NULL, 0);
}

static void release_child(struct directory_ref *ref)
{
    assert(!locked && ref == &child);
    released++;
}

static void unmount(void *volume)
{
    assert(volume == parent.volume && changes_in_progress && !system_root.volume);
    assert(find_name("RenewOS") == &child && !system_root.volume);
}

static int reload(void *database)
{
    unmount(database);
    return 7;
}

int main(void)
{
    assert(find_name("RenewOS") == &child);
    assert(find_name("RENEWOS") == &child && seeded == 1 && full == 1);
    find_name("RenewOSBackup");
    find_name("Reprise");
    parent.root = 0;
    find_name("RenewOS");
    parent.root = 1;
    assert(seeded == 1 && full == 4);

    child.slot++;
    assert(find_name("renewos") == &child && released == 1 && full == 5);
    change_during_search = 1;
    assert(find_name("renewos") == &child && released == 2 && !system_root.volume);
    find_name("RenewOS");
    assert(system_root.volume == parent.volume && system_root.start == 91);

    /* A moved entry fails the check after the seeded scan; a full scan finds it again. */
    entry.long_sector = 401;
    child.sector = 402;
    seeded_from = 0;
    find_name("RenewOS");
    assert(seeded_from == 91 && released == 3 && system_root.start == 401);
    uint32_t epoch = cfw_reprise_generation();
    cfw_reprise_invalidate_volume(parent.volume);
    assert(!system_root.volume && epoch != cfw_reprise_generation());
    epoch = cfw_reprise_generation();
    find_name("RenewOS");
    assert(cfw_reprise_reload_database(parent.volume) == 7 && !system_root.volume);
    assert(epoch != cfw_reprise_generation());

    absent = 1;
    assert(!find_name("RenewOS") && !system_root.volume);
    absent = 0;
    entry.attributes = 0;
    assert(find_name("RenewOS") && !system_root.volume);

    /* A directory found in a long listing, with LFN slots starting at the
     * end of sector 333 and the short entry across a cluster boundary. */
    parent.root = 0;
    parent.sector = 15;
    parent.slot = 2;
    child.volume = parent.volume;
    child.sector = 829;
    child.slot = 1;
    entry.attributes = 0x10;
    const char *album = "Very Long Album Name";
    struct shared_scan scan = {
        .depth = 1,
        .path = {{album, parent.volume, 15, 2, {333, 829, 1}}},
    };
    cfw_reprise_scan(&scan, 1);
    full = seeded = released = 0;
    now = UINT32_MAX - 1;
    assert(find_name(album) == &child && seeded_from == 333 && !full && scan.seeded == 1);
    assert(find_name("Very Long Album Name 2") == &child);
    task = threads + 1;
    assert(find_name(album) == &child);
    task = threads;
    parent.slot++;
    assert(find_name(album) == &child);
    parent.slot--;
    parent.volume = &parent;
    assert(find_name(album) == &child);
    parent.volume = child.volume;
    assert(full == 4 && seeded == 1);
    assert(scan.seeded_us == 7 && !scan.missed && !scan.missed_us);

    miss_seed = 1;
    assert(find_name(album) == &child && full == 5 && seeded == 2);
    miss_seed = 0;
    child.slot++;
    assert(find_name(album) == &child && released == 1 && full == 6);
    child.slot--;
    entry.attributes = 0;
    assert(find_name(album) == &child && released == 2 && full == 7);
    entry.attributes = 0x10;
    change_during_search = 1;
    assert(find_name(album) == &child && released == 3 && full == 8 && scan.stale);
    assert(find_name(album) == &child && full == 9 && scan.seeded == 1);
    /* An invalidated scan cannot receive any more timing updates. */
    assert(scan.missed == 3 && scan.missed_us == 21 && scan.seeded_us == 7);
    cfw_reprise_scan(&scan, 0);
    scan.stale = 0;
    cfw_reprise_scan(&scan, 1);
    cfw_reprise_scan(&scan, 0);
    assert(find_name(album) == &child && full == 10 && scan.seeded == 1);

    task = NULL;
    cfw_reprise_scan(&scan, 1);
    assert(find_name(album) == &child && full == 11 && scan.seeded == 1);
    cfw_reprise_scan(&scan, 0);
    task = threads;
    /* Ancestor resolution passes a four-byte native scratch area and mode
     * zero. Wildcard enumeration must never be redirected, even by name. */
    uint32_t work;
    expected_work = &work;
    cfw_reprise_scan(&scan, 1);
    assert(cfw_reprise_lookup(NULL, &parent, album, &work, 0) == &child && scan.seeded == 2);
    expected_mode = 1;
    assert(cfw_reprise_lookup(NULL, &parent, album, &work, 1) == &child && full == 12);
    cfw_reprise_scan(&scan, 0);
    expected_mode = 0;
    expected_work = NULL;
    listing = 1;
    char name[40];
    scan.path[0].name = name;
    for (unsigned pass = 0; pass < 2; pass++) {
        sectors = 0;
        if (pass)
            cfw_reprise_scan(&scan, 1);
        for (unsigned i = 0; i < SIBLINGS; i++) {
            snprintf(name, sizeof name, "Long directory name %u", i);
            scan.path[0].position = (struct shared_position){sector(i), sector(i) + 7, 1};
            assert(find_name(name) == &child && child.sector == sector(i) + 7);
        }
        assert(sectors == SIBLINGS * (pass ? 2 : SIBLINGS + 1));
    }
    assert(scan.seeded == 2 + SIBLINGS);
    strcpy(name, "Deleted directory name");
    assert(!find_name(name));
    assert(scan.missed == 4 && scan.missed_us == 28 && scan.seeded_us == 7 * scan.seeded);
    cfw_reprise_scan(&scan, 0);
    printf("FAT fixture: %u siblings, %u full-search sectors vs %u hinted\n",
           SIBLINGS, SIBLINGS * (SIBLINGS + 1), 2 * SIBLINGS);
    return 0;
}
