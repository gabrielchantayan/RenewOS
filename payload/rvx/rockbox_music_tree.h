/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

struct osos_path;

/* Normal boot only, before USB handoff. Separate from the read-only walk. */
void rvx_prepare_media_folders(void);

enum rvx_music_tree_result {
    RVX_MUSIC_TREE_COMPLETE,
    RVX_MUSIC_TREE_CANCELLED,
    RVX_MUSIC_TREE_UNAVAILABLE,
};

/* The volume-0 path is borrowed until the callback returns. Length and both
 * offsets are UTF-8 byte counts in path->text. The extension excludes the dot;
 * its offset equals length when absent. It is a filename hint, not a codec.
 * metadata is the borrowed three-word file identity returned by the native
 * directory iterator. A nonzero return stops the walk. */
typedef int (*rvx_music_tree_visit_fn)(void *context, const struct osos_path *path,
                                      unsigned length, unsigned name_offset,
                                      unsigned extension_offset, const uint32_t metadata[3]);
typedef int (*rvx_music_tree_cancel_fn)(void *context);

/* Optional regular-file predicate, called during enumeration before buffering
 * or fallback stat. The borrowed basename is NUL-terminated; both byte offsets
 * are relative to it. Return nonzero to keep this candidate. Marker policy is
 * applied later, so this must not assume that the file will be visited. */
typedef int (*rvx_music_tree_filter_fn)(void *context, const char *name, unsigned length,
                                       unsigned extension_offset);

/* Synchronous, read-only walk for a background worker. Use Rockbox's
 * configured roots when present. Only a missing config or key defaults to the
 * data volume; malformed or unreadable settings return UNAVAILABLE.
 * Cancellation is polled between entries, even in excluded directories.
 * Paths outside volume-0 legacy capacity and dirs beyond 16 levels from a
 * scan root are ignored. The iterator cannot distinguish an error while
 * advancing from exhaustion. */
enum rvx_music_tree_result rvx_music_tree_walk(rvx_music_tree_visit_fn visit,
                                              rvx_music_tree_cancel_fn cancelled,
                                              void *context, rvx_music_tree_filter_fn filter);
