/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the actual packed RNWC reader/writer in an isolated temp folder.
 * Only the volume-0 cache is writable; an audio or Apple DB write fails. */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#include "payload/rvx/internal.h"
#include "rvx-sdk/rv_libc.h"
#undef _Static_assert
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *local(const struct osos_path *p)
{
    assert(!p->volume && !strcmp(p->text, "/Reprise/shared_catalog.idx"));
    return "shared_catalog.idx";
}
static unsigned writes;
static int file_open(const struct osos_path *p, unsigned mode, void **file)
{
    *file = fopen(local(p), mode == 1 ? "rb" : "wb");
    return !*file;
}
static int file_size(FILE *f, uint32_t *bytes)
{
    if (fseek(f, 0, SEEK_END)) return -1;
    *bytes = ftell(f);
    return fseek(f, 0, SEEK_SET);
}
static int file_read(FILE *f, void *out, unsigned n, uint32_t *got)
{
    *got = fread(out, 1, n, f);
    return ferror(f);
}
static int file_write(FILE *f, const void *data, unsigned n, uint32_t *wrote)
{
    writes++;
    *wrote = fwrite(data, 1, n, f);
    return ferror(f);
}
#define osos_file_open file_open
#define osos_file_size file_size
#define osos_file_read file_read
#define osos_file_write file_write
#define osos_file_delete(p) remove(local(p))
#define osos_file_close fclose
#define osos_import_alloc malloc
#define osos_import_free free
#include "payload/rvx/shared_catalog.c"

static void append(struct cache *c, const char *name, const char *title, const uint32_t meta[3])
{
    struct cache_entry e = {.size = meta[0], .path_len = strlen(name), .title_len = strlen(title),
                            .format = SHARED_MP3, .duration_ms = 120000};
    uint32_t stamp = digest(2166136261u, meta, 12);
    cache_write(c, &e, sizeof e);
    cache_write(c, name, e.path_len);
    cache_write(c, title, e.title_len);
    cache_write(c, &stamp, sizeof stamp);
    c->count++;
}

static int lookup(struct cache *c, const char *name, const uint32_t meta[3], const char *title)
{
    struct shared_track track;
    if (!cache_find(c, name, strlen(name), meta, digest(2166136261u, meta, 12), &track))
        return 0;
    assert(!strcmp(track.title, title) && track.duration_ms == 120000);
    return 1;
}

int main(void)
{
    const uint32_t old[] = {1032014, 45, 10}, newer[] = {1032014, 55, 10};
    struct cache out = {0}, input = {0}, updated = {0}, bad = {0};
    append(&out, "/first.mp3", "First", old);
    append(&out, "/last.mp3", "Last", old);
    cache_save(&out, 0);
    cache_free(&out);
    cache_load(&input);
    assert(lookup(&input, "/last.mp3", old, "Last"));
    assert(!lookup(&input, "/last.mp3", newer, "Last"));
    assert(!lookup(&input, "/moved.mp3", old, "Last"));
    assert(lookup(&input, "/first.mp3", old, "First"));
    writes = 0;
    input.prefix = input.size;
    input.count = 2;
    cache_save(&input, 0);
    assert(!writes);
    /* Drop the removed tail and append a renamed song. */
    input.prefix = sizeof(struct cache_entry) + strlen("/first.mp3First") + 4;
    input.count = 1;
    append(&input, "/moved.mp3", "New", newer);
    cache_save(&input, 0);
    cache_free(&input);
    cache_load(&updated);
    assert(lookup(&updated, "/first.mp3", old, "First"));
    assert(lookup(&updated, "/moved.mp3", newer, "New"));
    assert(!lookup(&updated, "/last.mp3", old, "Last"));
    cache_free(&updated);
    FILE *f = fopen("shared_catalog.idx", "r+b");
    assert(f && !fseek(f, -1, SEEK_END));
    int last = fgetc(f);
    assert(last >= 0 && !fseek(f, -1, SEEK_END));
    fputc(last ^ 1, f);
    fclose(f);
    cache_load(&bad);
    assert(!lookup(&bad, "/first.mp3", old, "First"));
    cache_free(&bad);
    return 0;
}
