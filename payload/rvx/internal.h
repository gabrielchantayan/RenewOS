/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef uint32_t u32;
typedef struct rvx_package Pkg;
typedef struct rvx_file File;
typedef void (*ListFn)(const char *, int, void *);
/* A firmware function by its ADDR_ constant, with the prototype's type. */
#define NATIVE_CALL(name) ((__typeof__(&name))ADDR_##name)

struct rvx_hook {
    u32 site;
    uintptr_t value; /* handler address or literal word */
    int16_t priority;
    uint8_t mode, reserved;
};

struct context;

struct rvx_setting {
    uint16_t key;
    uint8_t type, screen;
    int32_t fallback, minimum, maximum;
    uint16_t label, reserved;
    const uint16_t *labels; /* text ids (text.c) */
    u32 label_count;
    const uint16_t *captions;
    int (*available)(const struct context *, u32);
    const char *(*label_text)(const struct context *, u32);
    const char *(*caption_text)(const struct context *, u32);
};

struct rvx_descriptor {
    u32 size;
    const struct rvx_hook *hooks;
    u32 count;
    const struct rvx_setting *settings;
    u32 setting_count;
    void (*unload)(void);
    void (*changed)(uint16_t);
    const void *screens;
    u32 screen_count;
    const void *entries;
    u32 entry_count;
    const void *indicators; /* struct rv_indicator */
    u32 indicator_count;
    const void *service;
};

struct rvx_site {
    u32 address, expected;
    uint8_t kind, argc;
    uint16_t name;
};

enum {
    RVX_RAW_MAX = 8,
    RVX_MODULES = 15,
    RVX_FIRMWARE_ID = 0x660eb6ff,
    RVX_API_MAJOR = 2,
    RVX_API = (RVX_API_MAJOR << 16) | 19,
    /* 2.12 makes every descriptor text a text id: an image an older SDK packed
     * holds pointers there. */
    RVX_API_LAYOUT = (RVX_API_MAJOR << 16) | 12
};

enum {
    OK,
    CONFLICT,
    NO_MEMORY,
    NOT_BOUND,
    BAD_SITE,
    BAD_ARGUMENT,
    NOT_FOUND,
    ALREADY_BOUND
};

/* rvx_manifest flags: bits 0-1 hold the stability. A library has category 0.
 * An SDK before API 2.6 packed a library as category 5 without the flag. */
#define RVX_MANIFEST_LIBRARY (1u << 2)
#define RVX_CATEGORY_OLD_LIBRARY 5

struct rvx_manifest {
    u32 magic, version, minimum_api, flags, modules, sites, strings;
    uint16_t text[8], content, libraries, category;
    uint16_t content_count;
    uint16_t library_count, optional_count; /* the optional ids come last */
};

struct module_record {
    uint16_t name;
    uint8_t trigger, screens;
    uint16_t first_screen;
    uint8_t preload, reserved;
};

struct entry {
    u32 name;
    uint8_t kind, codec, preload, reserved;
    u32 offset, stored, size;
};

struct rvx_module {
    uint8_t *image;
    const struct rvx_descriptor *desc;
    u32 size, text, export_count, image_bytes;

    struct rvx_export {
        u32 name, offset;
    } *exports;

    int loading, pending_unload;
};

struct rvx_package {
    Pkg *next;
    struct rvx_manifest *manifest;
    const struct rvx_site *sites;
    const struct module_record *records;
    const char *strings;
    struct entry *catalog;
    u32 entries, state;
    /* owner: FNV-1a of id; bytes and hash: the file's size and body hash. */
    u32 owner, bytes, hash;
    struct rvx_module *modules;
    struct rvx_block *heap;
    File *files;
    struct rvx_timer *timers;
    struct rvx_value *settings;
    void **preloaded;
    u32 resource_base, resource_count;
    u32 live, peak; /* heap it holds now and the most it held */
    Pkg *holder;    /* the extension holding what a conflict lost, NULL for the core */
    /* Its text pool in the iPod's language from its start, the newest first
     * (text.c); NULL for a refused file. */
    struct rvx_pool *pool;
    struct rvx_pool *pending_pool; /* UI task only, during a language switch */
    u32 verified_generation; /* volume generation of the last full body check */
    uint8_t failure, library; /* enum rvx_failure; the manifest's library it names */
    /* A nonzero base identifies a firmware-pinned system component; zero
     * denotes a separately discovered, optional RVX file. */
    u32 image_offset;
    uint8_t system;
    char id[33], path[];
};

/* Why a package is not running, in the order the reprise library reports
 * it. A package rejected at inspection keeps its record with no manifest. */
enum rvx_failure {
    RVX_RUNNING,
    RVX_FAIL_CONFLICT,       /* a content folder or hook site another one holds */
    RVX_FAIL_NO_LIBRARY,     /* a required library missing or not running */
    RVX_FAIL_LIBRARY_SYMBOL, /* a required library without a function it imports */
    RVX_FAIL_NO_MEMORY,
    RVX_FAIL_SITE_MISMATCH, /* a hook site whose firmware word differs */
    RVX_FAIL_LOAD,          /* any other load failure */
    RVX_FAIL_CRASHED,       /* reserved: skipped after a crash until the file changes */
    RVX_FAIL_INCOMPATIBLE,  /* packed for another API layout or firmware */
    RVX_FAIL_TOO_NEW,       /* needs a newer API than this core's */
    RVX_FAIL_UNREADABLE,    /* damaged, or a manifest the runtime refuses */
    RVX_FAIL_DUPLICATE      /* an earlier file has the same id */
};

/* Unified traversal for shared services. Only the tail after the firmware
 * components is user-controllable and visible in extension management. */
extern Pkg *rvx_packages, *rvx_rejected, *renew_optional_packages;
int renew_system_start(void);
void renew_extensions_start(void);

/* Counts an Apple heap block of `bytes` to `p`, or to the core for NULL. */
void rvx_count_alloc(Pkg *p, u32 bytes);
void rvx_count_free(Pkg *p, u32 bytes);
/* The runtime image and the heap of its own screens. */
u32 rvx_core_bytes(void);

int rvx_bind(Pkg *, const struct rvx_hook *);
/* rvx_bind that records why a refusal fails the package in its failure and
 * holder. */
int rvx_bind_reason(Pkg *, const struct rvx_hook *);
int rvx_bind_core(const struct rvx_hook *);
int rvx_unbind(Pkg *, const struct rvx_hook *);
void rvx_remove_hooks(Pkg *, const struct rvx_module *);
u32 rvx_next(const void *, u32, u32, u32, u32, u32, u32);
/* Runs the handlers of named CALL site `id` (RV_SITE_*) from the first down to
 * Apple's callee, as Apple's call there does. Only for a site over a BL with
 * at most three register arguments; 0 for any other. The pushed word is 0. */
u32 rvx_site_call(u32 id, u32 a, u32 b, u32 c);
/* What a filter on named site `id` receives (rv_debug_site_argc); -1 for an
 * unknown id and for word, inserted and no-return sites. */
int rvx_site_argc(u32 id);
u32 cfw_rvx_lock(void);
void cfw_rvx_unlock(u32);
void cfw_rvx_sync(const void *, const void *);
void cfw_rvx_write(uintptr_t, u32);

/* 1 for a flash adapter, 0 for a hard disk or when `identify` (the 256 words of
 * ATA IDENTIFY) is empty. */
int rvx_storage_is_flash(const uint16_t *identify);
/* Apple's memory policy, adjusted at boot (memory.c). */
void rvx_memory_bind(void);
/* Shares identical ArtworkDB thumbnail chains while the database loads (artwork.c). */
void rvx_artwork_bind(void);
/* Waits for a ready drive after each disk power-up and retries a failed open
 * (disk.c). */
void rvx_disk_bind(void);
/* Resolve opt-in long paths without changing Apple's record layout. */
int rvx_shared_paths_bind(void);
void rvx_shared_paths_clear(void *track_data);
/* Called on a newly allocated music record by the in-device importer. */
int rvx_shared_path_set(void *record, const char *path, unsigned length, int lossless);
void rvx_shared_library_bind(void);
int rvx_shared_catalog_import(void *track_data);
void rvx_usb_mode_bind(void);
void rvx_usb_screen_bind(void);
void rvx_power_screen_bind(void);

u32 rvx_hash(const char *);
int rvx_load(Pkg *, u32);
void rvx_unload(Pkg *, u32);
const void *rvx_service(Pkg *, u32);
const void *rvx_extension_service(const char *);
void *rvx_alloc(Pkg *, u32);
void rvx_free(Pkg *, void *);
void rvx_cleanup(Pkg *);
int rvx_file_open(Pkg *, const char *, int, File **);
int rvx_file_read(Pkg *, File *, void *, u32, u32 *);
int rvx_file_write(Pkg *, File *, const void *, u32);
int rvx_file_seek(Pkg *, File *, u32);
void rvx_file_close(Pkg *, File *);
int rvx_file_delete(Pkg *, const char *);
int rvx_folder_list(Pkg *, const char *, ListFn, void *);
int rvx_content_list(Pkg *, const char *, ListFn, void *);
int rvx_content_open(Pkg *, const char *, File **);
int rvx_firmware_open(Pkg *, File **);
int rvx_asset_open(Pkg *, const char *, File **);
void *rvx_asset_load(Pkg *, const char *, u32 *);
int rvx_asset_read(Pkg *, const char *, u32, void *, u32, u32 *);
int rvx_package_current(Pkg *, void *handle);
int rvx_open_entry(Pkg *, const struct entry *, File **);
/* renewos.bin open on its asset trailer (files.c), its entries in `catalog`
 * with file offsets and their number in *count; NULL without a valid trailer.
 * Close it with osos_file_close. */
enum { RVX_CORE_ASSETS_MAX = 32 };
void *rvx_core_assets(struct entry *catalog, u32 *count);
int rvx_read_exact(Pkg *, File *, void *, u32);
int32_t rvx_get_int(Pkg *, uint16_t);
/* 0 if absent; safe when the local filesystem is unavailable. */
int32_t rvx_cached_int(Pkg *, uint16_t);
int rvx_set_int(Pkg *, uint16_t, int32_t);
u32 rvx_read_setting(Pkg *, uint16_t, void *, u32);
int rvx_write_setting(Pkg *, uint16_t, uint8_t, const void *, u32);
int rvx_commit(Pkg *);
void cfw_rvx_flush(void);
void rvx_stop_timers(Pkg *, const struct rvx_module *);


_Static_assert(sizeof(struct rvx_descriptor) == 56 &&
                   sizeof(struct rvx_manifest) == 56 && sizeof(struct entry) == 20,
               "RVX ABI");
int rvx_load_module(Pkg *, u32);
void rvx_install_menus(void);
/* Binds the filter that adds the running extensions' status indicators to Now
 * Playing's shuffle image, when any declares some. Once, after the boot starts
 * them. */
void rvx_indicators_bind(void);
/* Now Playing asks for its shuffle image again: `p`'s indicators changed, or
 * for NULL every extension's, as after an asset provider change. */
void rvx_indicators_refresh(Pkg *p);

/* The running marker names the extension whose code the runtime calls directly;
 * a crash there is attributed to it before any address lookup. */
extern u32 cfw_rvx_running;
static inline u32 rvx_enter(const Pkg *p)
{
    u32 outer = cfw_rvx_running;
    cfw_rvx_running = p->owner;
    return outer;
}
static inline void rvx_leave(u32 outer)
{
    cfw_rvx_running = outer;
}
struct panic_frame;
struct cfw_crash_owner;
int rvx_crash_owner(const struct panic_frame *, struct cfw_crash_owner *);
/* Skips the package the crash mark names while its file is unchanged, and
 * releases the mark once the package is missing or its file differs. */
void rvx_quarantine(void);
/* The entries of a main module are valid: a hosted one names another
 * extension's screen and at most one menu, a stock one at least one menu and
 * no host. */
struct menu_entry;
int rvx_entries_valid(const Pkg *, const struct menu_entry *, u32);
/* The stock Settings rows (RV_ROW_STOCK) of a module's list screens are
 * valid: in the main module, in a list with an id, rows of the Settings
 * table, each once in the extension and in no started extension. */
struct screen;
int rvx_stock_rows_valid(const Pkg *, const struct screen *, u32, int main_module);
void rvx_release_screen(Pkg *p, u32 index);
void *rvx_bitmap_load(Pkg *, const char *, u32 *);
/* 1 for a BMap whose bounds, rows and palette fit its payload. */
int rvx_bmap_whole(const void *);
uint32_t rvx_stock_view(uint32_t view);

void rvx_preload_assets(Pkg *);

void rvx_forget_provider(Pkg *, const void *, u32);
void rvx_forget_colors(Pkg *, const void *, u32);
/* The music reload behind the runtime's loading screen, and its dialog
 * (reload.c). */
int rvx_library_reload(Pkg *);
int rvx_library_reload_offer(Pkg *, const char *, const char *, void (*)(void *), void *);
void rvx_forget_reload(Pkg *, const void *, u32);
void rvx_reload_register(void);
int rvx_decode(const uint8_t *, u32, uint8_t *, u32);

/* Tracepoints: the runtime reports its own work (rv_trace_kind) to the probe a
 * debugger stored through rv_debug_trace_slot; nothing when none is. A
 * tracepoint reads the slot once. */
extern void (*volatile rvx_trace_probe)(u32 kind, u32 argument);

static inline void rvx_trace(u32 kind, u32 argument)
{
    void (*probe)(u32, u32) = rvx_trace_probe;
    if (probe)
        probe(kind, argument);
}

void rvx_setting_updated(Pkg *, uint16_t);
void rvx_menus_settings_reset(void);

#include "boot_console.h"
