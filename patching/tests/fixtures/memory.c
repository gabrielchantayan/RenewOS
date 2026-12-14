/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include "../../../payload/rvx/memory.h"

#define MIB (1024u * 1024u)

int main(void)
{
    /* Forward ranks, reverse views, and holes or stale ranks after edits. */
    const uint32_t items[] = {99, 54, 18, 21};
    assert(rvx_entry_position(items, 4, 54, 1, 0) == 1);
    assert(rvx_entry_position(items, 4, 54, 1, 1) == 2);
    assert(rvx_entry_position(items, 4, 18, 1, 1) == 1);
    assert(rvx_entry_position(items, 4, 99, 4, 0) == 0);
    assert(rvx_entry_position(items, 4, 21, UINT32_MAX, 1) == 0);
    assert(rvx_entry_position(items, 4, 31, 0, 1) == UINT32_MAX);
    assert(rvx_entry_position(NULL, 0, 31, 0, 0) == UINT32_MAX);

    uint32_t heap = 54316592u;

    /* Hard disks: Apple's rule, max(heap - import - 14 MiB, 14 MiB). */
    assert(rvx_block_cache_size(heap, 10 * MIB, 0) == heap - 24 * MIB);
    assert(rvx_block_cache_size(heap, 30 * MIB, 0) == 14 * MIB);
    assert(rvx_block_cache_size(heap, heap, 0) == 14 * MIB);
    assert(rvx_block_cache_size(heap, heap + MIB, 0) == 14 * MIB);

    /* Flash: a 24 MiB reserve and a 6 MiB floor. */
    assert(rvx_block_cache_size(heap, 10 * MIB, 1) == heap - 34 * MIB);
    assert(rvx_block_cache_size(heap, 30 * MIB, 1) == 6 * MIB);
    assert(rvx_block_cache_size(heap, heap, 1) == 6 * MIB);

    /* Read-ahead: Apple's max(cache - 10 MiB, 6 MiB) while a game's 8 MiB still
     * fits beside the minimum, else the minimum shrinks down to 2 MiB. */
    assert(rvx_media_read_ahead(20 * MIB) == 10 * MIB);
    assert(rvx_media_read_ahead(14 * MIB) == 6 * MIB);
    assert(rvx_media_read_ahead(13 * MIB) == 5 * MIB);
    assert(rvx_media_read_ahead(10 * MIB) == 2 * MIB);
    assert(rvx_media_read_ahead(6 * MIB) == 2 * MIB);
    assert(rvx_media_read_ahead(0) == 2 * MIB);

    /* Growing for a game: the shortfall, capped by the heap above a 1 MiB margin. */
    uint32_t block = 512 * 1024;
    assert(rvx_block_cache_shortfall(28, 10, 16, 40 * MIB, block) == 0);
    assert(rvx_block_cache_shortfall(12, 10, 16, 40 * MIB, block) == 14);
    assert(rvx_block_cache_shortfall(12, 10, 16, 4 * MIB, block) == 6);
    assert(rvx_block_cache_shortfall(12, 10, 16, MIB, block) == 0);
    assert(rvx_block_cache_shortfall(12, 10, 16, 40 * MIB, 0) == 0);

    /* Showcases: Apple's 12 blocks from a 10 MiB cache up, what the read-ahead and the
     * 2 MiB spare leave below. */
    assert(rvx_showcase_blocks(32 * MIB, block, 12) == 12);
    assert(rvx_showcase_blocks(14 * MIB, block, 12) == 12);
    assert(rvx_showcase_blocks(10 * MIB, block, 12) == 12);
    assert(rvx_showcase_blocks(8 * MIB, block, 12) == 8);
    assert(rvx_showcase_blocks(6 * MIB, block, 12) == 4);
    assert(rvx_showcase_blocks(3 * MIB, block, 12) == 0);
    assert(rvx_showcase_blocks(6 * MIB, 0, 12) == 12);

    /* Clamping Apple's split: from the largest, at least one block each. */
    uint32_t music[4] = {12, 0, 0, 0};
    rvx_showcase_clamp(music, 4);
    assert(music[0] == 4 && music[1] == 0 && music[2] == 0 && music[3] == 0);
    uint32_t small[4] = {4, 4, 0, 4};
    rvx_showcase_clamp(small, 4);
    assert(small[0] + small[1] + small[3] == 4 && small[0] && small[1] && small[3]);
    uint32_t all[4] = {3, 3, 3, 3};
    rvx_showcase_clamp(all, 2);
    assert(all[0] == 1 && all[1] == 1 && all[2] == 1 && all[3] == 1);
    uint32_t fits[4] = {2, 1, 0, 1};
    rvx_showcase_clamp(fits, 12);
    assert(fits[0] == 2 && fits[1] == 1 && fits[2] == 0 && fits[3] == 1);
    return 0;
}
