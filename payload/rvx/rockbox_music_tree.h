/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

struct osos_path;

enum rvx_music_tree_result {
    RVX_MUSIC_TREE_COMPLETE,
    RVX_MUSIC_TREE_CANCELLED,
    RVX_MUSIC_TREE_UNAVAILABLE,
};

/* The volume-0 path is borrowed until the callback returns. Length and both
 * offsets are UTF-8 byte counts in path->text. The extension excludes the dot;
 * its offset equals length when absent. It is a filename hint, not a codec.
 * A nonzero return stops the walk. */
typedef int (*rvx_music_tree_visit_fn)(void *context, const struct osos_path *path,
                                      unsigned length, unsigned name_offset,
                                      unsigned extension_offset);
typedef int (*rvx_music_tree_cancel_fn)(void *context);

/* Synchronous, read-only walk for a background worker. The optional cancelled
 * callback is polled between entries, even in excluded directories. Files
 * outside the legacy path capacity and directories beyond 16 levels (/Music
 * included) are skipped. The iterator itself does not distinguish an error
 * while advancing from exhaustion. */
enum rvx_music_tree_result rvx_music_tree_walk(rvx_music_tree_visit_fn visit,
                                              rvx_music_tree_cancel_fn cancelled,
                                              void *context);
