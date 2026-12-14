/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef RV_SHARED_CATALOG_H
#define RV_SHARED_CATALOG_H
#include <stdint.h>

enum rv_shared_partial {
    RV_SHARED_PARTIAL_TREE   = 1u << 0, /* discovery did not finish */
    RV_SHARED_PARTIAL_READ   = 1u << 1, /* original unreadable or changed mid-scan */
    RV_SHARED_PARTIAL_MEMORY = 1u << 2, /* import workspace exhausted */
    RV_SHARED_PARTIAL_LIMIT  = 1u << 3, /* native record limit */
    RV_SHARED_PARTIAL_NATIVE = 1u << 4, /* native record, path or list failed */
    RV_SHARED_PARTIAL_CACHE  = 1u << 5, /* cache unavailable; tracks can still load */
};

struct rv_shared_stats {
    uint32_t added, hits, parsed, skipped, duplicates;
    uint32_t strings_inserted, strings_reused;
    uint32_t partial; /* bitwise OR of rv_shared_partial; zero on a complete import */
    /* Elapsed microseconds. Walk excludes lookup, metadata parsing and record
     * insertion. Strings and paths are included in native_us. */
    uint32_t total_us, load_us, walk_us, lookup_us, parse_us, native_us, save_us;
    uint32_t strings_us, paths_us, alloc_us, list_us;
    uint32_t utf8_us, utf16_us; /* subsets of lookup_us and strings_us */
};

/* Copy the last finished import. Zero before the first result is available.
 * No pointers to the mutable native library are retained or returned. */
int (rv_shared_catalog_stats)(struct rv_shared_stats *out);
#endif
