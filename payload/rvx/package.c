/* SPDX-License-Identifier: GPL-3.0-only */
#include "screen.h"
#include "runtime.h"
#include "text.h"
#include "cfw.h"
#include "osos.h"
#include "store.h"
#include "directory.h"
#include "package_io.h"
#include "renew_layout.h"
#include "shared_path.h"
#include "../../renewos/hal/renewos/renew_system.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/rv_debug.h"
#include "../../rvx-sdk/reprise.h"
#include "../../rvx-sdk/osos-2.0.5.h"

/* RVX format 1 and RVMF version 5. */
struct rvx_header {
    uint32_t magic, format, sdk_api, firmware, manifest_bytes, entries, hash;
};

struct module_header {
    u32 text, data, bss, relocs, entry, imports, exports;
};

struct symbol_import {
    u32 offset, library, symbol;
};

enum { MAX_MANIFEST = 1024, MAX_IMAGE = 2 * 1024 * 1024 };

Pkg *rvx_packages, *rvx_rejected, *renew_optional_packages;

/* Pinned at firmware link time. File offsets inside each component are
 * relative to that component, including its translation and resource pools. */
struct renew_component {
    char id[32];
    u32 offset, bytes, hash;
};
#include "renew_system_index.inc"
_Static_assert(sizeof(struct renew_component) == 44, "RSI directory layout");
static struct renew_system_context shell_context;

static int system_id(const char *id)
{
    for (unsigned i = 0; i < RENEW_SYSTEM_COUNT; ++i)
        if (cfw_string_equal(id, system_index.records[i].id))
            return 1;
    return cfw_string_equal(id, "appearance") || cfw_string_equal(id, "core") ||
           cfw_string_equal(id, "reprise") || cfw_string_equal(id, "rv");
}

u32 rvx_hash(const char *s)
{
    u32 h = 2166136261u;
    while (*s)
        h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static int order(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static void collect(Pkg **list, const char *folder, const char *name)
{
    unsigned len = 0, prefix = 0;
    while (folder[prefix])
        prefix++;
    while (name && name[len]) {
        if (name[len] == '/' || name[len] == '\\' || name[len] == ':' ||
            prefix + 1 + len + 1 >= sizeof(((struct osos_path *)0)->text))
            return;
        len++;
    }
    if (len <= 4 || (name[0] == '.' && name[1] == '_') ||
        name[len - 4] != '.' || (name[len - 3] | 32) != 'r' ||
        (name[len - 2] | 32) != 'v' || (name[len - 1] | 32) != 'x')
        return;
    Pkg *file = osos_import_alloc(sizeof *file + prefix + len + 2);
    if (!file)
        return;
    rvx_count_alloc(file, sizeof *file + prefix + len + 2);
    for (unsigned i = 0; i < prefix; i++)
        file->path[i] = folder[i];
    file->path[prefix] = '/';
    for (unsigned i = 0; i <= len; i++)
        file->path[prefix + 1 + i] = name[i];
    while (*list && order((*list)->path, file->path) < 0)
        list = &(*list)->next;
    file->system = 0;
    file->image_offset = 0;
    file->id[0] = 0;
    file->next = *list;
    *list = file;
}

static void scan(Pkg **list, const char *folder)
{
    struct osos_directory_iterator dir;
    struct osos_native_path_string path;
    uint8_t is_directory;
    osos_path_string_init(&path);
    osos_directory_init(&dir, folder, 0);
    while (osos_directory_next(&dir, &path, &is_directory)) {
        if (!is_directory)
            collect(list, folder, osos_path_string_text(&path));
    }
    osos_directory_destroy(&dir);
    osos_path_string_destroy(&path);
}

static int read_and_hash(void *f, u32 *offset, void *dest, u32 bytes, u32 *hash)
{
    if (!package_read_exact(f, offset, dest, bytes))
        return 0;
    const uint8_t *data = dest;
    for (u32 i = 0; i < bytes; i++)
        *hash = (*hash ^ data[i]) * 16777619u;
    return 1;
}

/* Hash exactly the metadata we parse, including padding, without a second
 * seek. Reusing a multi-sector destination for successive native reads
 * produced incorrect bytes on a Classic even with successful byte counts.
 * Keep the sector-sized staging area distinct from bulk module loading. */
static int read_body(void *f, void *manifest, u32 metadata, u32 left, u32 expected)
{
    u32 hash = 2166136261u, offset = sizeof(struct rvx_header);
    if (metadata && !read_and_hash(f, &offset, manifest, metadata, &hash))
        return 0;
    uint8_t block[512];
    while (left) {
        u32 n = left < sizeof block ? left : sizeof block;
        if (!read_and_hash(f, &offset, block, n, &hash))
            return 0;
        left -= n;
    }
    if (hash != expected)
        rvx_boot_log_pair("EXT HASH GOT/WANT:", hash, expected);
    return hash == expected;
}

static int matching_index(void *file)
{
    const uint8_t *expected = (const void *)&system_index;
    u32 at = 0;
    while (at < sizeof system_index) {
        uint8_t block[128];
        u32 n = sizeof system_index - at, base = at;
        if (n > sizeof block)
            n = sizeof block;
        if (!package_read_exact(file, &at, block, n))
            return 0;
        for (u32 i = 0; i < n; ++i)
            if (block[i] != expected[base + i])
                return 0;
    }
    return 1;
}

/* A host may have replaced an extension during USB storage. Never use its
 * old entry offsets with a new file, even for a lazy module or text pool.
 * Check the handle we will seek, once per mount, without altering the live
 * manifest. A failed read must not publish a new generation. */
int rvx_package_current(Pkg *p, void *handle)
{
    u32 epoch = cfw_reprise_generation();
    if (p->verified_generation == epoch)
        return 1;
    struct rvx_header h;
    u32 bytes, offset = 0;
    if (osos_file_size(handle, &bytes) ||
        bytes != (p->system ? RENEW_SYSTEM_BYTES : p->bytes) || p->bytes < sizeof h ||
        (p->system && (!matching_index(handle) || osos_file_seek(handle, p->image_offset, 0))) ||
        !package_read_exact(handle, &offset, &h, sizeof h) ||
        h.magic != (p->system ? 0x314d5352u : 0x30585652u) ||
        h.format != 1 || h.firmware != RVX_FIRMWARE_ID ||
        h.hash != p->hash || h.entries != p->entries ||
        !read_body(handle, NULL, 0, p->bytes - sizeof h, p->hash) ||
        epoch != cfw_reprise_generation())
        return 0;
    p->verified_generation = epoch;
    return 1;
}

static int strings_valid(Pkg *p, unsigned off, unsigned count)
{
    while (count--) {
        if (off >= p->manifest->strings || !p->strings[off])
            return 0;
        while (p->strings[off])
            off++;
        off++;
    }
    return 1;
}

/* Content folder names: a capital, then 1 to 15 lower-case letters or digits,
 * none of the runtime's own folders under /RenewOS. */
static int content_valid(Pkg *p, unsigned off, unsigned count)
{
    static const char *const own[] = {"Extensions", "Data", "Settings", "Firmware",
                                      "Crashes", "System", "Previous"};
    while (count--) {
        const char *folder = p->strings + off;
        unsigned n = 0;
        if (*folder < 'A' || *folder > 'Z')
            return 0;
        for (const char *c = folder + 1; *c; c++, n++)
            if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9')))
                return 0;
        if (n < 1 || n > 15)
            return 0;
        for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++)
            if (cfw_string_equal(folder, own[i]))
                return 0;
        off += n + 2;
    }
    return 1;
}

/* RVX_RUNNING for a package the runtime can start, else why it cannot. */
static int inspect(Pkg *p, void *f)
{
    struct rvx_header h;
    u32 bytes, offset = 0;
    if (!package_read_exact(f, &offset, &h, sizeof h))
        return RVX_FAIL_UNREADABLE;
    if (h.magic != (p->system ? 0x314d5352u : 0x30585652u)) {
        rvx_boot_log_u32("EXT BAD MAGIC:", h.magic);
        return RVX_FAIL_UNREADABLE;
    }
    if (h.format != 1 || h.firmware != RVX_FIRMWARE_ID ||
        (h.sdk_api >> 16) != RVX_API_MAJOR || h.sdk_api < RVX_API_LAYOUT)
        return RVX_FAIL_INCOMPATIBLE;
    if (h.manifest_bytes < sizeof(struct rvx_manifest) ||
        h.manifest_bytes > MAX_MANIFEST || !h.entries || h.entries > 4096) {
        rvx_boot_log_pair("EXT BAD MANIFEST/ENTRIES:", h.manifest_bytes, h.entries);
        return RVX_FAIL_UNREADABLE;
    }
    if (p->system) {
        bytes = p->bytes;
        if (h.hash != p->hash || h.sdk_api != RVX_API)
            return RVX_FAIL_INCOMPATIBLE;
    } else if (osos_file_size(f, &bytes))
        return RVX_FAIL_UNREADABLE;
    u32 cat = (h.manifest_bytes + 3) & ~3u,
        metadata = cat + h.entries * sizeof(struct entry);
    if (bytes < sizeof h + metadata) {
        rvx_boot_log_pair("EXT SIZE/MIN:", bytes, sizeof h + metadata);
        return RVX_FAIL_UNREADABLE;
    }
    struct rvx_manifest *m = p->manifest = osos_import_alloc(metadata);
    if (!m)
        return RVX_FAIL_NO_MEMORY;
    rvx_count_alloc(p, metadata);
    if (!read_body(f, m, metadata, bytes - sizeof h - metadata, h.hash) ||
        m->magic != 0x464d5652 || m->version != 5)
        return RVX_FAIL_UNREADABLE;
    p->bytes = bytes;
    p->hash = h.hash;
    p->verified_generation = cfw_reprise_generation();
    if ((m->minimum_api >> 16) != RVX_API_MAJOR)
        return RVX_FAIL_INCOMPATIBLE;
    if (m->minimum_api > RVX_API)
        return RVX_FAIL_TOO_NEW;
    /* Any category loads: Extension Info lists one it does not know under
     * Other. A library has the flag and category 0. */
    if (!m->category == !(m->flags & RVX_MANIFEST_LIBRARY) || !m->modules ||
        m->modules > RVX_MODULES || m->modules > h.entries || m->sites > RVX_RAW_MAX ||
        m->content_count > 4 || m->library_count > 4 ||
        m->optional_count > m->library_count)
        return RVX_FAIL_UNREADABLE;
    p->sites = (const void *)(m + 1);
    p->records = (const void *)(p->sites + m->sites);
    p->strings = (const char *)(p->records + m->modules);
    unsigned table = p->strings - (const char *)m;
    if (table >= h.manifest_bytes || m->strings != h.manifest_bytes - table ||
        p->strings[m->strings - 1] || !strings_valid(p, m->text[0], 1) ||
        !strings_valid(p, m->content, m->content_count) ||
        !content_valid(p, m->content, m->content_count) ||
        !strings_valid(p, m->libraries, m->library_count) ||
        !strings_valid(p, m->text[6], 1))
        return RVX_FAIL_UNREADABLE;
    /* The crash screen shows the repository after its https://. */
    const char *repository = p->strings + m->text[6];
    for (const char *scheme = "https://"; *scheme; scheme++, repository++)
        if (*repository != *scheme)
            return RVX_FAIL_UNREADABLE;
    if (!*repository)
        return RVX_FAIL_UNREADABLE;
    const char *id = p->strings + m->text[0];
    if (*id < 'a' || *id > 'z')
        return RVX_FAIL_UNREADABLE;
    unsigned length = 0;
    for (; id[length]; length++) {
        char c = id[length];
        if (length >= sizeof p->id - 1 ||
            !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
              c == '_')) {
            p->id[0] = 0;
            return RVX_FAIL_UNREADABLE;
        }
        p->id[length] = c;
    }
    p->id[length] = 0;
    p->owner = rvx_hash(p->id);
    if (!p->system) {
        if (system_id(id))
            return RVX_FAIL_CONFLICT;
        for (const Pkg *core = rvx_packages; core && core->system; core = core->next)
            if (core->owner == p->owner)
                return RVX_FAIL_CONFLICT;
    }
    for (unsigned i = 0; i < m->sites; i++) {
        const struct rvx_site *raw = p->sites + i;
        if (!strings_valid(p, raw->name, 1) || (raw->address & 3) || raw->argc > 4 ||
            (raw->kind != 0 && raw->kind != 1 && raw->kind != 4) ||
            (raw->kind == 4 && raw->argc))
            return RVX_FAIL_UNREADABLE;
        for (unsigned j = 0; j < i; j++)
            if (p->sites[j].address == raw->address)
                return RVX_FAIL_UNREADABLE;
    }
    if (!strings_valid(p, p->records[0].name, 1) ||
        !cfw_string_equal(p->strings + p->records[0].name, "main"))
        return RVX_FAIL_UNREADABLE;
    p->entries = h.entries;
    p->catalog = (void *)((uint8_t *)m + cat);
    for (unsigned i = 0; i < h.entries; i++) {
        const struct entry *e = p->catalog + i;
        /* Text pools (kind 3) are raw and never preloaded. */
        if (e->kind > 3 || e->reserved || e->codec > 1 || e->preload > 2 ||
            (e->kind == 3 && (e->codec || e->preload != 2)) ||
            e->offset < sizeof h + metadata || (e->offset & 3) || e->offset > bytes ||
            e->stored > bytes - e->offset || (!e->codec && e->stored != e->size) ||
            (i < m->modules) != (e->kind == 0))
            return RVX_FAIL_UNREADABLE;
        if (i < m->modules) {
            const struct module_record *r = p->records + i;
            if (e->codec || e->size < sizeof(struct module_header) ||
                e->size > 2 * MAX_IMAGE || !strings_valid(p, r->name, 1) ||
                rvx_hash(p->strings + r->name) != e->name ||
                (!i) != (r->trigger == 0) || r->trigger > 2 || r->preload > 2 ||
                r->reserved || (r->trigger == 1) != !!r->screens ||
                !strings_valid(p, r->first_screen, r->screens))
                return RVX_FAIL_UNREADABLE;
        }
    }
    p->modules = osos_import_alloc(m->modules * sizeof *p->modules);
    if (!p->modules)
        return RVX_FAIL_NO_MEMORY;
    rvx_count_alloc(p, m->modules * sizeof *p->modules);
    return RVX_RUNNING;
}

/* Whether a manifest describes a library, as any SDK packs one. */
static int is_library(const struct rvx_manifest *m)
{
    return (m->flags & RVX_MANIFEST_LIBRARY) || m->category == RVX_CATEGORY_OLD_LIBRARY;
}

static Pkg *library(u32 hash)
{
    for (Pkg *p = rvx_packages; p; p = p->next)
        if (is_library(p->manifest) && rvx_hash(p->id) == hash)
            return p;
    return NULL;
}

static int optional(const Pkg *p, unsigned index);

/* The started packages, then the rejected files. */
static Pkg *extension_at(u32 index)
{
    for (Pkg *p = renew_optional_packages; p; p = p->next)
        if (!index--)
            return p;
    for (Pkg *p = rvx_rejected; p; p = p->next)
        if (!index--)
            return p;
    return NULL;
}

uint32_t reprise_extension_count(void)
{
    u32 count = 0;
    for (Pkg *p = renew_optional_packages; p; p = p->next)
        count++;
    for (Pkg *p = rvx_rejected; p; p = p->next)
        count++;
    return count;
}

/* Manifest text `field`; "" when the manifest has none. The name (1) and the
 * description (2) come from the pool in the iPod's language. */
static const char *manifest_text(const Pkg *p, unsigned field)
{
    if (p->pool && (field == 1 || field == 2))
        return rvx_text(p, (uint16_t)field);
    u32 offset = p->manifest ? p->manifest->text[field] : 0;
    return p->manifest && offset < p->manifest->strings ? p->strings + offset : "";
}

/* The manifest's library at `index`, NULL past the last. */
static const char *library_id(const Pkg *p, u32 index, int *is_optional)
{
    if (!p || !p->manifest || index >= p->manifest->library_count)
        return NULL;
    const char *s = p->strings + p->manifest->libraries;
    for (u32 i = 0; i < index; i++)
        while (*s++) {
        }
    if (is_optional)
        *is_optional = optional(p, index);
    return s;
}

int reprise_extension(uint32_t index, struct reprise_extension *out)
{
    Pkg *p = extension_at(index);
    if (!p || !out)
        return 0;
    int failed = p->state == 3;
    out->path = p->path;
    out->id = p->id;
    out->name = manifest_text(p, 1);
    out->description = manifest_text(p, 2);
    out->version = manifest_text(p, 3);
    out->author = manifest_text(p, 4);
    out->note = manifest_text(p, 7);
    /* A category past a byte reads as 255, one Extension Info does not know. */
    u32 category = p->manifest && !is_library(p->manifest) ? p->manifest->category : 0;
    out->category = category > 0xff ? 0xff : (uint8_t)category;
    out->stability = p->manifest ? (uint8_t)(p->manifest->flags & 3) : 0;
    out->state = failed ? p->failure : RVX_RUNNING;
    out->kind = p->manifest && is_library(p->manifest) ? REPRISE_KIND_LIBRARY
                                                       : REPRISE_KIND_EXTENSION;
    int library = failed && (p->failure == RVX_FAIL_NO_LIBRARY ||
                             p->failure == RVX_FAIL_LIBRARY_SYMBOL);
    out->library = library ? library_id(p, p->library, NULL) : NULL;
    out->holder = failed && p->failure == RVX_FAIL_CONFLICT && p->holder
                      ? manifest_text(p->holder, 1)
                      : NULL;
    out->live = p->live;
    out->peak = p->peak;
    return 1;
}

const char *reprise_extension_library(uint32_t index, uint32_t n, int *is_optional)
{
    return library_id(extension_at(index), n, is_optional);
}

uint32_t reprise_core_bytes(void)
{
    return rvx_core_bytes();
}

/* The exports of the libraries core (rvx-sdk/core.toml) and reprise
 * (rvx-sdk/reprise.toml), sorted by name hash. The runtime answers both
 * libraries itself. The firmware build generates the lists
 * (patching/rvx_exports.py). */
struct export {
    u32 hash;
    const void *function;
};
#define CORE_EXPORT(hash, function) {hash, (const void *)function},
#define REPRISE_EXPORT CORE_EXPORT
static const struct export core_exports[] = {
#include "rvx_core_exports.inc"
};
static const struct export reprise_exports[] = {
#include "rvx_reprise_exports.inc"
};
#undef CORE_EXPORT
#undef REPRISE_EXPORT

uint32_t reprise_legacy_preference(uint32_t key, void *data, uint32_t capacity)
{
    return cfw_store_get(key, data, capacity);
}

/* The export of name hash `symbol` in `table`, 0 when it has none. */
static u32 find_export(const struct export *table, u32 count, u32 symbol)
{
    u32 low = 0, high = count;
    while (low < high) {
        u32 middle = (low + high) / 2;
        if (table[middle].hash == symbol)
            return (u32)(uintptr_t)table[middle].function;
        if (table[middle].hash < symbol)
            low = middle + 1;
        else
            high = middle;
    }
    return 0;
}

/* Whether the manifest's library at `index` is optional: its imports stay 0
 * when it is missing, not running or lacks the function. */
static int optional(const Pkg *p, unsigned index)
{
    return index >= (unsigned)(p->manifest->library_count - p->manifest->optional_count);
}

/* Whether an import from the manifest's library at `index` that found nothing
 * may stay 0; a required one fails the package for that library. */
static int unresolved(Pkg *p, unsigned index)
{
    if (optional(p, index))
        return 1;
    p->failure = RVX_FAIL_LIBRARY_SYMBOL;
    p->library = (uint8_t)index;
    return 0;
}

/* An import of the library core, which no manifest lists, never fails: an
 * export this core lacks stays 0. */
static int resolve(Pkg *p, const struct symbol_import *imp, u32 *value)
{
    if (imp->library == CORE_LIBRARY_HASH) {
        *value = find_export(core_exports, sizeof core_exports / sizeof *core_exports,
                             imp->symbol);
        return 1;
    }
    const char *s = p->strings + p->manifest->libraries;
    for (unsigned i = 0; i < p->manifest->library_count; i++) {
        if (rvx_hash(s) == imp->library) {
            if (imp->library == REPRISE_LIBRARY_HASH) {
                *value = find_export(reprise_exports,
                                     sizeof reprise_exports / sizeof *reprise_exports,
                                     imp->symbol);
                return *value || unresolved(p, i);
            }
            Pkg *lib = library(imp->library);
            if (lib && lib->state == 2) {
                const struct rvx_module *m = lib->modules;
                for (unsigned j = 0; j < m->export_count; j++)
                    if (m->exports[j].name == imp->symbol) {
                        *value = (u32)(uintptr_t)m->image + m->exports[j].offset;
                        return 1;
                    }
            }
            *value = 0;
            return unresolved(p, i);
        }
        while (*s++) {
        }
    }
    return 0;
}

static int read_imports(Pkg *p, File *file, uint8_t *image, u32 code, u32 left)
{
    enum { IMPORT_BATCH = 16 };
    struct symbol_import batch[IMPORT_BATCH];
    while (left) {
        u32 count = left < IMPORT_BATCH ? left : IMPORT_BATCH;
        if (!rvx_read_exact(p, file, batch, count * sizeof *batch))
            return 0;
        for (u32 i = 0; i < count; i++) {
            u32 off = batch[i].offset;
            if ((off & 3) || off > code - 4 ||
                !resolve(p, &batch[i], (u32 *)(image + off)))
                return 0;
        }
        left -= count;
    }
    return 1;
}

static int within(const struct rvx_module *m, const void *ptr, u32 count, u32 stride)
{
    u32 offset = (uintptr_t)ptr - (uintptr_t)m->image;
    return !count ||
           (!(offset & 3) && offset < m->size && count <= (m->size - offset) / stride);
}

/* A canvas's background: none, a colour role, a named bitmap or the About
 * gradient. */
static int valid_background(const struct rvx_module *m, const struct background *b)
{
    if (!b)
        return 1;
    if (!within(m, b, 1, sizeof *b))
        return 0;
    return (b->kind == RV_BACKGROUND_KIND_ROLE && b->role < RV_COLOR_ROLE_COUNT) ||
           (b->kind == RV_BACKGROUND_KIND_BITMAP && b->bitmap &&
            within(m, b->bitmap, 1, sizeof *b->bitmap) && b->bitmap->name) ||
           b->kind == RV_BACKGROUND_KIND_ABOUT;
}

static int link_module(Pkg *p, u32 index, const struct module_header *h, File *file)
{
    struct rvx_module *m = p->modules + index;
    u32 bytes = p->catalog[index].size - sizeof *h;
    if ((h->text | h->data | h->bss) & 3 || h->text < 4 || h->text > MAX_IMAGE ||
        h->data > MAX_IMAGE - h->text || h->bss > MAX_IMAGE - h->text - h->data ||
        h->entry >= h->text || (h->entry & 3) == 2)
        return 0;
    u32 code = h->text + h->data;
    if (code > bytes || h->relocs > (bytes - code) / 4)
        return 0;
    bytes -= code + 4 * h->relocs;
    if (h->imports > bytes / sizeof(struct symbol_import))
        return 0;
    bytes -= h->imports * sizeof(struct symbol_import);
    if (bytes % 8 || h->exports != bytes / 8)
        return 0;
    m->size = code + h->bss;
    m->text = h->text;
    m->image = osos_import_alloc(m->size + bytes);
    if (!m->image) {
        p->failure = RVX_FAIL_NO_MEMORY;
        return 0;
    }
    m->image_bytes = m->size + bytes;
    rvx_count_alloc(p, m->image_bytes);
    if (!rvx_read_exact(p, file, m->image, code))
        return 0;
    u32 offsets[32], previous = 0;
    for (u32 done = 0; done < h->relocs;) {
        u32 count = h->relocs - done;
        if (count > sizeof offsets / sizeof *offsets)
            count = sizeof offsets / sizeof *offsets;
        if (!rvx_read_exact(p, file, offsets, count * sizeof *offsets))
            return 0;
        for (u32 i = 0; i < count; i++) {
            u32 off = offsets[i];
            if ((off & 3) || off > code - 4 || ((done || i) && off <= previous))
                return 0;
            u32 *word = (void *)(m->image + off);
            if (*word > m->size)
                return 0;
            *word += (uintptr_t)m->image;
            previous = off;
        }
        done += count;
    }
    if (!read_imports(p, file, m->image, code, h->imports))
        return 0;
    m->exports = (void *)(m->image + m->size);
    m->export_count = h->exports;
    if (bytes && !rvx_read_exact(p, file, m->exports, bytes))
        return 0;
    for (u32 i = 0; i < h->exports; i++)
        if (m->exports[i].offset >= m->size)
            return 0;
    cfw_rvx_sync(m->image, m->image + code);
    u32 outer = rvx_enter(p);
    const struct rvx_descriptor *d;
    if (p->system && shell_context.owner == (renew_owner)p) {
        typedef const struct rv_descriptor *(*shell_fn)(struct renew_system_context *);
        d = (const void *)((shell_fn)(m->image + h->entry))(&shell_context);
    } else {
        typedef const struct rvx_descriptor *(*entry_fn)(Pkg *);
        d = ((entry_fn)(m->image + h->entry))(p);
    }
    rvx_leave(outer);
    p->failure = RVX_RUNNING; /* what the entry tried and carried on without */
    if (!d)
        return index != 0 || is_library(p->manifest);
    if (!within(m, d, 1, sizeof *d) || d->size != sizeof *d ||
        !within(m, d->hooks, d->count, sizeof *d->hooks) ||
        !within(m, d->settings, d->setting_count, sizeof *d->settings) ||
        !within(m, d->screens, d->screen_count, sizeof(struct screen)) ||
        !within(m, d->entries, d->entry_count, sizeof(struct menu_entry)) ||
        (index == 0 && !rvx_entries_valid(p, d->entries, d->entry_count)) ||
        (index && d->indicator_count) ||
        !within(m, d->indicators, d->indicator_count, sizeof(struct rv_indicator)))
        return 0;
    const struct screen *screens = d->screens;
    for (u32 i = 0; i < d->screen_count; i++)
        if ((screens[i].kind == RV_SCREEN_KIND_LIST &&
             !within(m, screens[i].list.rows, screens[i].list.count,
                     sizeof(struct row))) ||
            (screens[i].kind == RV_SCREEN_KIND_CANVAS &&
             !valid_background(m, screens[i].canvas.background)) ||
            ((screens[i].kind == RV_SCREEN_KIND_CHOICE ||
              screens[i].kind == RV_SCREEN_KIND_SLIDER ||
              screens[i].kind == RV_SCREEN_KIND_MULTI_CHOICE) &&
             !screens[i].choice.labels && screens[i].choice.count) ||
            (screens[i].kind == RV_SCREEN_KIND_TEXT && !screens[i].text.lines &&
             screens[i].text.count))
            return 0;
    if (!rvx_stock_rows_valid(p, screens, d->screen_count, index == 0))
        return 0;
    m->desc = d;
    for (u32 i = 0; i < d->count; i++)
        if (rvx_bind_reason(p, d->hooks + i) != OK)
            return 0;
    return 1;
}

static void release(Pkg *p, struct rvx_module *m)
{
    if (!m->image)
        return;
    rvx_trace(RV_TRACE_UNLOAD, p->owner);
    m->loading = 1;
    if (m->desc && m->desc->unload) {
        u32 outer = rvx_enter(p);
        m->desc->unload();
        rvx_leave(outer);
    }
    rvx_stop_timers(p, m);
    rvx_remove_hooks(p, m);
    rvx_forget_colors(p, m->image, m->size);
    rvx_forget_provider(p, m->image, m->size);
    rvx_forget_reload(p, m->image, m->size);
    rvx_count_free(p, m->image_bytes);
    osos_import_free(m->image);
    m->image = NULL;
    m->image_bytes = 0;
    m->desc = NULL;
    m->exports = NULL;
    m->export_count = 0;
    m->size = m->text = 0;
    m->loading = m->pending_unload = 0;
}

int rvx_load_module(Pkg *p, u32 i)
{
    struct rvx_module *m = p->modules + i;
    if (m->loading)
        return CONFLICT;
    if (m->image)
        return OK;
    m->loading = 1;
    rvx_trace(RV_TRACE_LOAD_BEGIN, p->owner);
    File *file;
    int ok = 0;
    if (rvx_open_entry(p, p->catalog + i, &file) == OK) {
        struct module_header header;
        ok = rvx_read_exact(p, file, &header, sizeof header) &&
             link_module(p, i, &header, file);
        rvx_file_close(p, file);
    }
    if (!ok)
        release(p, m);
    m->loading = 0;
    rvx_trace(RV_TRACE_LOAD_END, p->owner);
    return ok ? OK : NOT_FOUND;
}

int rvx_load(Pkg *p, u32 i)
{
    if (i >= p->manifest->modules || p->records[i].trigger != 2)
        return BAD_ARGUMENT;
    p->modules[i].pending_unload = 0;
    return rvx_load_module(p, i);
}

void rvx_unload(Pkg *p, u32 i)
{
    if (i && i < p->manifest->modules && p->records[i].trigger == 2 &&
        p->records[i].preload != 0 && !p->modules[i].loading) {
        if (rvx_module_open(p, i)) {
            p->modules[i].pending_unload = 1;
            return;
        }
        release(p, p->modules + i);
    }
}

const void *rvx_service(Pkg *p, u32 i)
{
    return i < p->manifest->modules && p->modules[i].desc ? p->modules[i].desc->service
                                                          : NULL;
}

/* The main module's service of a running extension; NULL while it unloads. */
const void *rvx_extension_service(const char *id)
{
    for (Pkg *p = rvx_packages; id && p; p = p->next)
        if (cfw_string_equal(p->id, id))
            return p->state == 2 && !p->modules[0].loading ? rvx_service(p, 0) : NULL;
    return NULL;
}

static int start(Pkg *p)
{
    if (p->state)
        return p->state == 2;
    p->state = 1;
    p->failure = RVX_RUNNING;
    p->holder = NULL;
    rvx_boot_log_str(p->system ? "SYSTEM START:" : "EXT START:", p->id);
    /* The pool stays when the start fails: Extension Info names the package
     * from it. */
    if (!rvx_text_load(p))
        goto failed;
    const char *folder = p->strings + p->manifest->content;
    for (unsigned j = 0; j < p->manifest->content_count; j++) {
        for (Pkg *other = rvx_packages; other; other = other->next) {
            if (other->state != 2)
                continue;
            const char *name = other->strings + other->manifest->content;
            for (unsigned n = 0; n < other->manifest->content_count; n++) {
                if (cfw_string_equal(folder, name)) {
                    p->failure = RVX_FAIL_CONFLICT;
                    p->holder = other;
                    goto failed;
                }
                while (*name++) {
                }
            }
        }
        while (*folder++) {
        }
    }
    const char *s = p->strings + p->manifest->libraries;
    for (u32 i = 0; i < p->manifest->library_count; i++) {
        u32 hash = rvx_hash(s);
        Pkg *lib = library(hash);
        if (hash != REPRISE_LIBRARY_HASH && (!lib || !start(lib)) && !optional(p, i)) {
            p->failure = RVX_FAIL_NO_LIBRARY;
            p->library = (uint8_t)i;
            goto failed;
        }
        while (*s++) {
        }
    }
    rvx_preload_assets(p);
    if (rvx_load_module(p, 0) != OK)
        goto failed;
    for (u32 i = 1; i < p->manifest->modules; i++)
        if (!p->records[i].preload && rvx_load_module(p, i) != OK)
            goto failed;
    p->state = 2;
    if (p->modules[0].desc && p->modules[0].desc->changed) {
        u32 outer = rvx_enter(p);
        p->modules[0].desc->changed(0xffff);
        rvx_leave(outer);
    }
    rvx_boot_log_str(p->system ? "SYSTEM OK:" : "EXT OK:", p->id);
    return 1;
failed:
    if (p->failure == RVX_RUNNING)
        p->failure = RVX_FAIL_LOAD;
    for (u32 i = p->manifest->modules; i; i--)
        release(p, p->modules + i - 1);
    rvx_cleanup(p);
    rvx_text_release(p);
    p->state = 3;
    return 0;
}

/* Validate the whole registry before binding the first service. A bad late
 * component must not leave a half-installed codec or hook chain. */
static Pkg *read_system(void *file)
{
    u32 bytes, epoch = cfw_reprise_generation();
    if (osos_file_size(file, &bytes) || bytes != RENEW_SYSTEM_BYTES || !matching_index(file))
        return NULL;
    Pkg *head = NULL, **tail = &head;
    for (u32 i = 0; i < RENEW_SYSTEM_COUNT; ++i) {
        const struct renew_component *spec = &system_index.records[i];
        Pkg *p = osos_import_alloc(sizeof *p + sizeof RENEW_SYSTEM);
        if (!p)
            goto failed;
        *tail = p;
        tail = &p->next;
        p->next = NULL;
        rvx_count_alloc(p, sizeof *p + sizeof RENEW_SYSTEM);
        for (unsigned j = 0; j < sizeof RENEW_SYSTEM; j++)
            p->path[j] = RENEW_SYSTEM[j];
        p->system = 1;
        p->image_offset = spec->offset;
        p->bytes = spec->bytes;
        p->hash = spec->hash;
        /* Component images are word-padded and contiguous in link order. */
        if (inspect(p, file) != RVX_RUNNING || !cfw_string_equal(p->id, spec->id) ||
            epoch != cfw_reprise_generation()) {
            rvx_boot_log_str("SYSTEM INVALID:", spec->id);
            goto failed;
        }
    }
    return head;
failed:
    while (head) {
        Pkg *p = head;
        head = p->next;
        if (p->modules)
            osos_import_free(p->modules);
        if (p->manifest)
            osos_import_free(p->manifest);
        osos_import_free(p);
    }
    return NULL;
}

int renew_system_start(void)
{
    struct osos_path path;
    osos_path_init(&path, RENEW_SYSTEM);
    void *file;
    if (osos_file_open(&path, 1, &file))
        return 0;
    rvx_packages = read_system(file);
    osos_file_close(file);
    /* This is a closed link set. No optional code is visible until the
     * shell and its required services have successfully initialized. */
    for (Pkg *p = rvx_packages; p; p = p->next) {
        if (cfw_string_equal(p->id, "renewos")) {
            if (!shell_context.equalizer || !shell_context.sorting || !shell_context.playback_log)
                return 0;
            shell_context.owner = (renew_owner)p;
            shell_context.settings_provider = rvx_settings_provider;
        }
        if (!start(p)) {
            rvx_boot_log_str("SYSTEM START FAILED:", p->id);
            rvx_boot_log_u32("REASON:", p->failure);
            return 0;
        }
        if (cfw_string_equal(p->id, "equalizer"))
            shell_context.equalizer = rvx_service(p, 0);
        else if (cfw_string_equal(p->id, "library-sorting"))
            shell_context.sorting = rvx_service(p, 0);
        else if (cfw_string_equal(p->id, "playback-log"))
            shell_context.playback_log = rvx_service(p, 0);
    }
    return shell_context.owner != NULL;
}

void renew_extensions_start(void)
{
    rvx_boot_log("EXT: SCAN " RENEW_EXTENSIONS);
    scan(&renew_optional_packages, RENEW_EXTENSIONS);
    Pkg **rejected = &rvx_rejected;
    for (Pkg **link = &renew_optional_packages; *link;) {
        Pkg *p = *link;
        struct osos_path path;
        osos_path_init(&path, p->path);
        void *f;
        int failure = RVX_FAIL_UNREADABLE;
        int status = osos_file_open(&path, 1, &f);
        if (!status) {
            failure = inspect(p, f);
            osos_file_close(f);
        } else {
            rvx_boot_log_u32("EXT OPEN STATUS:", (u32)status);
        }
        for (Pkg *prior = renew_optional_packages; !failure && prior != p; prior = prior->next)
            if (prior->owner == p->owner)
                failure = RVX_FAIL_DUPLICATE;
        if (!failure) {
            link = &p->next;
            continue;
        }
        rvx_boot_log_str("EXT REJECT:", p->path);
        rvx_boot_log_u32("EXT REASON:", (u32)failure);
        /* A rejected file keeps its record, without the manifest, to name
         * the file and why it was refused; the record counts to the core. */
        *link = p->next;
        if (p->manifest)
            osos_import_free(p->manifest);
        if (p->modules)
            osos_import_free(p->modules);
        u32 record = sizeof *p + 1;
        for (const char *c = p->path; *c; c++)
            record++;
        p->live = p->peak = 0;
        rvx_count_alloc(NULL, record);
        p->manifest = NULL;
        p->modules = NULL;
        p->sites = NULL;
        p->records = NULL;
        p->strings = NULL;
        p->catalog = NULL;
        p->failure = (uint8_t)failure;
        p->state = 3;
        p->next = NULL;
        *rejected = p;
        rejected = &p->next;
    }
    Pkg **tail = &rvx_packages;
    while (*tail)
        tail = &(*tail)->next;
    *tail = renew_optional_packages;
    rvx_quarantine();
    for (Pkg *p = renew_optional_packages; p; p = p->next)
        start(p);
}

void rvx_release_screen(Pkg *p, u32 index)
{
    release(p, p->modules + index);
}
