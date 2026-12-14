/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define _Static_assert(...)
#include "rvx/screen.h"
#include "osos.h"
#undef _Static_assert

struct rvx_file {
    const uint8_t *data;
    u32 size, pos, reads;
};

static u32 read_limit, error_at, diagnostic_a, diagnostic_b;
static int eof_status;
static u32 volume_epoch;
static int change_during_read;

u32 cfw_reprise_generation(void) { return volume_epoch; }

void rvx_boot_log_pair(const char *prefix, u32 a, u32 b)
{
    assert(prefix && *prefix);
    diagnostic_a = a;
    diagnostic_b = b;
}

void rvx_boot_log_u32(const char *prefix, u32 value)
{
    rvx_boot_log_pair(prefix, value, 0);
}

static int read_file(void *handle, void *dest, u32 n, u32 *got)
{
    File *file = handle;
    file->reads++;
    if (change_during_read) {
        volume_epoch++;
        change_during_read = 0;
    }
    assert(n <= 512);
    if (read_limit && n > read_limit)
        n = read_limit;
    *got = n < file->size - file->pos ? n : file->size - file->pos;
    memcpy(dest, file->data + file->pos, *got);
    if (error_at && file->pos == error_at)
        return -36;
    file->pos += *got;
    return file->pos == file->size ? eof_status : 0;
}

static u32 reported_size;
static int file_size(void *handle, u32 *bytes)
{
    assert(handle);
    *bytes = reported_size;
    return 0;
}

#define osos_file_read read_file
#define osos_file_size file_size
#define osos_import_alloc(n) calloc(1, n)
#include "rvx/package.c"

void *rv_alloc(rv_extension_handle self, u32 bytes)
{
    (void)self;
    return malloc(bytes);
}
void rvx_count_alloc(Pkg *p, u32 bytes) { p->live += bytes; }
int rvx_read_exact(Pkg *p, File *file, void *out, u32 n)
{
    assert(p);
    u32 offset = file->pos;
    return package_read_exact(file, &offset, out, n);
}

#define STRINGS "demo\0main\0https://example.org"
static struct {
    struct rvx_header h;
    struct rvx_manifest manifest;
    struct module_record record;
    char strings[sizeof STRINGS];
    struct entry entry;
    uint8_t body[131073];
} package = {
    .h = {0x30585652, 1, RVX_API, RVX_FIRMWARE_ID,
          sizeof(struct rvx_manifest) + sizeof(struct module_record) + sizeof STRINGS, 1, 0},
    .manifest = {.magic = 0x464d5652, .version = 5, .minimum_api = RVX_API,
                 .modules = 1, .strings = sizeof STRINGS, .text = {[6] = 10}, .category = 1},
    .record = {.name = 5},
    .strings = STRINGS,
};

static void check_package(u32 available, int expected)
{
    Pkg p = {0};
    File file = {(const uint8_t *)&package, available, 0, 0};
    assert(inspect(&p, &file) == expected);
    if (expected == RVX_RUNNING) {
        assert(p.hash == package.h.hash && p.bytes == reported_size);
        assert(!strcmp(p.id, "demo") && p.modules && file.pos == reported_size);
    }
    free(p.manifest);
    free(p.modules);
}

static void remount(void)
{
    Pkg p = {0};
    File f = {(const uint8_t *)&package, reported_size, 0, 0};
    assert(inspect(&p, &f) == RVX_RUNNING);
    f.pos = 0;
    assert(rvx_package_current(&p, &f) && !f.pos);
    volume_epoch++;
    reported_size--;
    assert(!rvx_package_current(&p, &f));
    reported_size++;
    package.h.hash ^= 1;
    assert(!rvx_package_current(&p, &f));
    package.h.hash ^= 1;
    f.pos = 0;
    package.body[17]++;
    assert(!rvx_package_current(&p, &f));
    package.body[17]--;
    f.pos = 0;
    change_during_read = 1;
    assert(!rvx_package_current(&p, &f));
    f.pos = 0;
    assert(rvx_package_current(&p, &f) && f.pos == reported_size);
    f.pos = 0;
    assert(rvx_package_current(&p, &f) && !f.pos);
    free(p.manifest);
    free(p.modules);
}

static void packages(void)
{
    const uint8_t *data = (const uint8_t *)&package;
    package.entry.name = rvx_hash("main");
    package.entry.offset = package.body - data;
    package.entry.size = package.entry.stored = sizeof package.body;
    reported_size = package.entry.offset + sizeof package.body;
    u32 hash = 2166136261u;
    for (u32 i = sizeof package.h; i < reported_size; i++)
        hash = (hash ^ data[i]) * 16777619u;
    package.h.hash = hash;
    remount();
    check_package(reported_size, RVX_RUNNING);
    read_limit = 509;
    eof_status = -39;
    check_package(reported_size, RVX_RUNNING);
    check_package(reported_size - 1, RVX_FAIL_UNREADABLE);
    read_limit = 0;
    eof_status = 0;
    error_at = package.entry.offset + 65536;
    check_package(reported_size, RVX_FAIL_UNREADABLE);
    assert(diagnostic_a == error_at && diagnostic_b == (u32)-36);
    error_at = 0;
    check_package(reported_size - 1, RVX_FAIL_UNREADABLE);
    assert(diagnostic_a == reported_size - 1 && !diagnostic_b);
    package.body[sizeof package.body - 1]++;
    check_package(reported_size, RVX_FAIL_UNREADABLE);
    assert(diagnostic_a != hash && diagnostic_b == hash);
    package.body[sizeof package.body - 1]--;
    package.strings[0] = 'z'; /* Valid ID, wrong metadata hash. */
    check_package(reported_size, RVX_FAIL_UNREADABLE);
}

static void imports(void)
{
    enum { COUNT = 43 };
    struct symbol_import table[COUNT];
    u32 image[COUNT];
    struct rvx_manifest manifest = {.library_count = 1};
    Pkg p = {.manifest = &manifest, .strings = "reprise"};
    for (u32 i = 0; i < COUNT; i++)
        table[i] = (struct symbol_import){4 * i, rvx_hash("core"), rvx_hash("rv_alloc")};
    struct symbol_import *last = table + COUNT - 1;
    last->library = rvx_hash("reprise");
    last->symbol = rvx_hash("reprise_extension_count");
    File file = {(const uint8_t *)table, sizeof table, 0, 0};
    assert(read_imports(&p, &file, (void *)image, sizeof image, COUNT));
    assert(file.pos == sizeof table && file.reads < COUNT / 2);
    for (unsigned i = 0; i < COUNT - 1; i++)
        assert(image[i] == (u32)(uintptr_t)rv_alloc);
    assert(image[COUNT - 1] == (u32)(uintptr_t)reprise_extension_count);
    file.pos = 0;
    file.size--;
    assert(!read_imports(&p, &file, (void *)image, sizeof image, COUNT));
    file.size++;
    file.pos = 0;
    last->offset = sizeof image;
    assert(!read_imports(&p, &file, (void *)image, sizeof image, COUNT));
    file.pos = 0;
    last->offset = 1;
    assert(!read_imports(&p, &file, (void *)image, sizeof image, COUNT));
    file.pos = 0;
    last->offset = sizeof image - 4;
    last->symbol = rvx_hash("missing");
    assert(!read_imports(&p, &file, (void *)image, sizeof image, COUNT));
    assert(p.failure == RVX_FAIL_LIBRARY_SYMBOL && p.library == 0);
    file.pos = 0;
    manifest.optional_count = 1;
    assert(read_imports(&p, &file, (void *)image, sizeof image, COUNT));
    assert(!image[COUNT - 1]);
}

int main(void)
{
    packages();
    imports();
    return 0;
}
