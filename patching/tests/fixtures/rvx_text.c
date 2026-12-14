/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include "rv_libc.h"
#include <string.h>
#define _Static_assert(...)
#include "rvx/native_ui.h"
#undef _Static_assert
#undef RV_ARM
#define RV_ARM
#include "usb_mode.h"
#include "osos_veneers.h"

/* A pool's byte offsets are independent of the host's pointer size. */
static const struct {
    u32 count;
    uint16_t offsets[2];
    char bytes[24];
} texts[] = {
    {2, {8, 9}, "\0Lossless"},
    {2, {8, 9}, "\0Անկորուստ"},
    {2, {8, 9}, "\0Verlustfrei"},
    {2, {8, 9}, "\0Region"},
    {2, {8, 9}, "\0Nguyên gốc"},
};
enum { TEXT_COUNT = sizeof texts / sizeof *texts };
static struct entry catalog[TEXT_COUNT];
static struct rvx_manifest manifest;
static Pkg shell, other;
Pkg *rvx_packages = &shell;
struct rvx_file { u32 index; } core_file, package_file;
static unsigned allocations, fail_at, locked, opened, relabels, core_bytes;
static int fail_read, fail_catalog, offline;

static void *allocate(u32 bytes)
{
    assert(!locked);
    return ++allocations == fail_at ? NULL : calloc(1, bytes);
}

void rvx_count_alloc(Pkg *p, u32 bytes)
{
    *(p ? &p->live : &core_bytes) += bytes;
}

void rvx_count_free(Pkg *p, u32 bytes)
{
    assert(!locked);
    *(p ? &p->live : &core_bytes) -= bytes;
}

u32 cfw_rvx_lock(void) { assert(!locked); locked = 1; return 7; }
void cfw_rvx_unlock(u32 irq) { assert(locked && irq == 7); locked = 0; }
void rvx_menus_relabel(void) { assert(!locked); ++relabels; }
void rvx_screens_relabel(void) { assert(!locked); ++relabels; }

void *rvx_core_assets(struct entry *out, u32 *count)
{
    assert(!locked && !offline);
    if (fail_catalog) {
        memset(out, 0, sizeof catalog);
        return NULL;
    }
    memcpy(out, catalog, sizeof catalog);
    *count = TEXT_COUNT;
    return &core_file;
}

static int seek_core(File *file, u32 index, int origin)
{
    assert(file == &core_file && index < TEXT_COUNT && !origin);
    file->index = index;
    return 0;
}

static int read_core(File *file, void *out, u32 n, u32 *got)
{
    assert(file == &core_file && n == sizeof texts[0]);
    memcpy(out, &texts[file->index], n);
    *got = n;
    return 0;
}

int rvx_open_entry(Pkg *p, const struct entry *entry, File **file)
{
    assert(!locked && !offline && !opened && (p == &shell || p == &other));
    ++opened;
    package_file.index = entry->offset;
    *file = &package_file;
    return OK;
}

int rvx_read_exact(Pkg *p, File *file, void *out, u32 n)
{
    assert(file == &package_file && file->index < TEXT_COUNT && n == sizeof texts[0]);
    if (p == &other && fail_read) return 0;
    memcpy(out, &texts[file->index], n);
    return 1;
}

void rvx_file_close(Pkg *p, File *file)
{
    assert(opened && file == &package_file && p);
    --opened;
}

#define osos_import_alloc allocate
#define osos_import_free free
#define osos_file_read read_core
#define osos_file_seek seek_core
#define osos_file_close(f) assert((f) == &core_file)
#include "../../../payload/rvx/text.c"

/* Drive the real panel's selection path with the runtime above. The native
 * bank and the setting file are independent: neither should move on OOM. */
static int idle = 1, fail_commit, fail_set, persisted, cached;
static unsigned native_changes, commits;
static char shown[8];
static _Alignas(8) uint8_t app[App_browser + sizeof(void *)];
static _Alignas(8) uint8_t browser[MediaBrowser_preferences + sizeof(void *)];
void *App = app;
_Alignas(4) const uint8_t Settings_LanguageTable[21 * SettingsLanguage_bytes] = {
    [SettingsLanguage_bytes + SettingsLanguage_code] = 'E', 'D', 'e', 'd'
};
static void select_bank(void *model, unsigned row)
{
    (void)model;
    ++native_changes;
    apple_language_code = RV_FIELD(Settings_LanguageTable + row * SettingsLanguage_bytes,
                                   SettingsLanguage_code, u32);
}
#define cfw_disk_idle() idle
#define osos_veneer_SettingsModel_SetLanguage select_bank
#include "../../../renewos/hal/renewos/panel_basics.c"

const struct renew_system_context *renew_shell =
    &(const struct renew_system_context){.owner = (renew_owner)&shell};

uint32_t Preferences_GetLanguage(void) { return Preference_LanguageFirst + !!apple_language_code; }
void Preferences_FlushIfDirty(void *preferences) { assert(preferences == app); }
int rv_language_set(rv_extension_handle self, const char *tag)
{
    return rvx_text_language((Pkg *)self, tag);
}
const char *rv_text_locale(void) { return rvx_text_locale(); }
void ui_locale_set(const char *tag) { strcpy(shown, tag); }
int32_t rv_setting_get_int(rv_extension_handle self, uint16_t key)
{
    assert(self == renew_shell->owner && key == KEY_ARMENIAN_BASE);
    return cached;
}
int rv_setting_set_int(rv_extension_handle self, uint16_t key, int32_t value)
{
    assert(self == renew_shell->owner && key == KEY_ARMENIAN_BASE);
    if (fail_set) return RV_NO_MEMORY;
    cached = value;
    return RV_OK;
}
int rv_setting_commit(rv_extension_handle self)
{
    assert(self == renew_shell->owner);
    ++commits;
    persisted = cached;
    return fail_commit ? RV_NOT_FOUND : RV_OK;
}
void rv_setting_flush(void) { persisted = cached; }

static void expect_language(const char *tag, unsigned index)
{
    assert(!locked && !opened && !strcmp(tag, rvx_text_locale()));
    assert(!strcmp(rvx_text(&shell, 1), texts[index].bytes + 1));
    assert(!strcmp(rvx_text(&other, 1), texts[index].bytes + 1));
    assert(!strcmp(rvx_text(NULL, 1), texts[index].bytes + 1));
}

static void release_pools(Pkg *p, struct rvx_pool *pool)
{
    while (pool) {
        struct rvx_pool *next = pool->older;
        rvx_count_free(p, sizeof *pool + pool->bytes);
        free(pool);
        pool = next;
    }
}

int main(void)
{
    static const char *const tags[] = {"en", "hy", "de", "de_DE", "vi"};
    _Static_assert(sizeof tags / sizeof *tags == TEXT_COUNT, "one tag per pool");
    for (unsigned i = 0; i < TEXT_COUNT; ++i) {
        catalog[i] = (struct entry){.kind = KIND_TRANSLATIONS, .offset = i,
            .size = sizeof texts[0], .name = entry_name(tags[i], strlen(tags[i]))};
    }
    shell.next = &other;
    shell.manifest = other.manifest = &manifest;
    shell.catalog = other.catalog = catalog;
    shell.entries = other.entries = TEXT_COUNT;
    RV_FIELD(app, App_browser, void *) = browser;
    RV_FIELD(browser, MediaBrowser_preferences, void *) = app;
    int armenian_row = extra_languages[UI_ARMENIAN].row = STOCK_LANGUAGES;
    int vietnamese_row = extra_languages[UI_VIETNAMESE].row = STOCK_LANGUAGES + 1;
    assert(language_for(&active, NULL) == OK && prepare_core(&active, &core_pool) == OK);
    assert(rvx_text_load(&shell) && rvx_text_load(&other));
    const char *english = rvx_text(&shell, 1);
    renew_language_open();
    expect_language("en_US", 0);
    unsigned initial = core_bytes + shell.live + other.live;
    for (unsigned failure = 1; failure <= 3; ++failure) {
        fail_at = allocations + failure;
        assert(select_language(armenian_row) == RV_PANEL_UNAVAILABLE);
        expect_language("en_US", 0);
        assert(!language_owner && !owns_locale && !commits && !persisted && !relabels);
        assert(initial == core_bytes + shell.live + other.live);
    }
    fail_at = 0;
    fail_read = 1;
    assert(rvx_text_language(&shell, "hy_AM") == NOT_FOUND);
    assert(initial == core_bytes + shell.live + other.live);
    expect_language("en_US", 0);
    fail_read = 0;
    fail_set = 1;
    assert(select_language(armenian_row) == RV_PANEL_UNAVAILABLE);
    expect_language("en_US", 0);
    assert(!persisted && !language_owner);
    fail_set = 0;
    fail_commit = 1;
    assert(select_language(armenian_row) == RV_PANEL_UNAVAILABLE);
    expect_language("en_US", 0);
    assert(!persisted && !cached && !language_owner && !owns_locale);
    fail_commit = 0;
    assert(select_language(armenian_row) == RV_PANEL_CLOSE);
    expect_language("hy_AM", 1);
    assert(persisted == Preference_LanguageFirst && owns_locale && !strcmp(shown, "hy_AM"));
    assert(!strcmp(english, "Lossless")); /* old rows still borrow their strings */
    const char *armenian = rvx_text(&shell, 1);
    /* These overrides share a native base. Switching between them must
     * persist even though the Classic preference never changes. */
    assert(select_language(vietnamese_row) == RV_PANEL_CLOSE);
    expect_language("vi_VN", 4);
    assert(!native_changes && !strcmp(shown, "vi_VN"));
    renew_language_close();
    expect_language("en_US", 0);
    renew_language_open();
    expect_language("vi_VN", 4);
    fail_commit = 1;
    assert(select_language(armenian_row) == RV_PANEL_UNAVAILABLE);
    expect_language("vi_VN", 4);
    renew_language_close();
    renew_language_open();
    expect_language("vi_VN", 4);
    fail_commit = 0;
    assert(select_language(armenian_row) == RV_PANEL_CLOSE);
    expect_language("hy_AM", 1);
    assert(persisted == Preference_LanguageFirst);
    assert(rvx_text_language(&other, "de_AT") == CONFLICT);
    assert(rvx_text_language(&shell, "x") == BAD_ARGUMENT);
    assert(rvx_text_language(&shell, "01234567") == BAD_ARGUMENT);
    fail_at = allocations + 2;
    assert(select_language(1) == RV_PANEL_UNAVAILABLE);
    expect_language("hy_AM", 1);
    assert(!native_changes && owns_locale && persisted == Preference_LanguageFirst);
    fail_at = 0;
    fail_catalog = 1;
    assert(select_language(1) == RV_PANEL_UNAVAILABLE);
    fail_catalog = 0;
    offline = 1;
    renew_language_close();
    expect_language("en_US", 0);
    assert(!owns_locale && !language_owner && rvx_text(&shell, 1) == english);
    renew_language_open();
    expect_language("hy_AM", 1);
    assert(rvx_text(&shell, 1) == armenian);
    offline = 0;
    idle = 0;
    assert(select_language(1) == RV_PANEL_UNAVAILABLE && !native_changes);
    idle = 1;
    fail_commit = 1;
    assert(select_language(1) == RV_PANEL_UNAVAILABLE);
    expect_language("hy_AM", 1);
    assert(!native_changes && owns_locale && persisted == Preference_LanguageFirst);
    fail_commit = 0;
    assert(select_language(1) == RV_PANEL_CLOSE);
    expect_language("de_DE", 3);
    assert(native_changes == 1 && !owns_locale && !language_owner && !persisted);
    assert(rvx_text_language(&other, "de_AT") == OK);
    expect_language("de_AT", 2);
    assert(rvx_text_language(&other, "zz_ZZ") == OK);
    expect_language("zz_ZZ", 0);
    assert(rvx_text_language(&other, NULL) == OK);
    expect_language("de_DE", 3);
    release_pools(&shell, shell.pool);
    release_pools(&other, other.pool);
    release_pools(NULL, core_pool);
    assert(!core_bytes && !shell.live && !other.live);
}
