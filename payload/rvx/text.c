/* SPDX-License-Identifier: GPL-3.0-only */

/* Text pools; see text.h. A pool is one heap block counted to its holder:
 * this header, then struct rvx_texts as stored. The front pool of a holder
 * answers lookups; the others stay chained behind it, since rows and panes
 * may point into them. A switch to a language whose pool is in the chain
 * moves that pool to the front.
 *
 * The scalable fonts draw only the characters built into their glyph strikes,
 * the blocks of characters a font renders ahead of drawing.
 * Apple's preload builds the characters of its own strings. Every character
 * of the pools in front goes into the wanted set of each scalable font up to
 * MAX_TEXT_SIZE. Each font builds the ones no strike holds yet as an append
 * strike. An append strike leaves the transient strike of Now Playing in
 * place. Disk mode closes the fonts and frees every strike but the permanent
 * ones. A preload pass frees them too once a font holds ten strikes. The
 * runtime builds after each of Apple's preload passes and after a language
 * switch. */

#include "text.h"
#include "cfw.h"
#include "native_ui.h"
#include "osos.h"
#include "../../rvx-sdk/rv_sites.h"
#include "../../rvx-sdk/osos-2.0.5.h"

#define PREFIX "translations/"
#define MAX_POOL (64u << 10)
#define KIND_TRANSLATIONS 3
#define SETTINGS_LANGUAGE_COUNT 21
/* The largest font size the menus, titles, dialogs and text pages use. The
 * clock and the large Now Playing faces above it draw no pool text. */
#define MAX_TEXT_SIZE 80

struct rvx_pool {
    struct rvx_pool *older;
    u32 bytes;  /* of the rvx_texts that follows */
    u32 offset; /* of its entry in the file */
};

struct language {
    char tag[8];
    u32 names[3]; /* locale, language, English, in preference order */
};

static struct rvx_pool *core_pool;
static struct language active = {.tag = "en_US"};
static u32 apple_language_code;
/* rv_language_set: the package whose language replaces Apple's. */
static const Pkg *language_owner;

static const struct rvx_texts *texts_of(const struct rvx_pool *p)
{
    return (const struct rvx_texts *)(p + 1);
}

/* FNV-1a of "translations/" and the first `letters` of `tag`. */
static u32 entry_name(const char *tag, u32 letters)
{
    u32 hash = 2166136261u;
    for (const char *c = PREFIX; *c; c++)
        hash = (hash ^ (uint8_t)*c) * 16777619u;
    for (u32 i = 0; i < letters && tag[i]; i++)
        hash = (hash ^ (uint8_t)tag[i]) * 16777619u;
    return hash;
}

/* A NULL tag follows the strings service's selected bank ('deDE', or zero
 * for the English UI bank). Do not publish the tag while loading its pools. */
static int language_for(struct language *language, const char *tag)
{
    u32 code = apple_language_code;
    char apple[] = {(char)(code >> 24), (char)(code >> 16), '_',
                    (char)(code >> 8), (char)code, 0};
    if (!tag)
        tag = code ? apple : "en_US";
    u32 n = 0, under = 0;
    for (; n < sizeof language->tag && tag[n]; n++) {
        language->tag[n] = tag[n];
        if (tag[n] == '_' && !under)
            under = n;
    }
    if (n < 2 || n == sizeof language->tag)
        return BAD_ARGUMENT;
    language->tag[n] = 0;
    language->names[0] = entry_name(tag, n);
    language->names[1] = under ? entry_name(tag, under) : language->names[0];
    language->names[2] = entry_name("en", 2);
    return OK;
}

/* The saved index is relative to the first preference enum, not a menu
 * row. Match Apple's ApplyLanguage: an enum absent from Settings selects
 * row zero (English), even if the game language table recognizes it. */
static u32 saved_language_code(const void *preferences)
{
    u32 index = RV_FIELD(preferences, PreferencesFile_language_index, u32);
    const uint8_t *row = (const uint8_t *)ADDR_Settings_LanguageTable;
    for (u32 i = 0; i < SETTINGS_LANGUAGE_COUNT; i++, row += SettingsLanguage_bytes)
        if (RV_FIELD(row, SettingsLanguage_preference, u32) - Preference_LanguageFirst == index)
            return RV_FIELD(row, SettingsLanguage_code, u32);
    return 0;
}

const char *rvx_text_locale(void)
{
    return active.tag;
}

const char *rvx_text(const Pkg *p, uint16_t id)
{
    const struct rvx_pool *pool = !p || (id & RV_TEXT_STOCK_BIT) ? core_pool : p->pool;
    id &= ~RV_TEXT_STOCK_BIT;
    if (!pool || id >= texts_of(pool)->count)
        return "";
    return (const char *)texts_of(pool) + texts_of(pool)->offsets[id];
}

static const struct entry *best(const struct language *language,
                                const struct entry *catalog, u32 count)
{
    const struct entry *match = NULL;
    u32 rank = 3;
    for (u32 e = 0; e < count && rank; e++) {
        if (catalog[e].kind != KIND_TRANSLATIONS || catalog[e].codec)
            continue;
        for (u32 i = 0; i < rank; i++)
            if (catalog[e].name == language->names[i]) {
                rank = i;
                match = catalog + e;
                break;
            }
    }
    return match;
}

/* Offsets inside the texts, a NUL last, and no NUL among the bytes the
 * firmware's decoder takes after a lead byte (1 after 0xc0..0xdf, 2 after
 * 0xe0 and up), so the glyph build never reads past the pool. */
static int valid(const struct rvx_texts *t, u32 bytes)
{
    const uint8_t *b = (const uint8_t *)t;
    if (bytes < sizeof *t || t->count > 0x7fff)
        return 0;
    u32 text = sizeof *t + 2 * t->count;
    if (text > bytes || b[bytes - 1])
        return 0;
    for (u32 i = 0; i < t->count; i++)
        if (t->offsets[i] < text || t->offsets[i] >= bytes)
            return 0;
    for (u32 i = text; i < bytes; i++)
        for (u32 k = b[i] >= 0xe0 ? 2 : b[i] >= 0xc0; k; k--)
            if (i + k >= bytes || !b[i + k])
                return 0;
    return 1;
}

/* Read a candidate without changing the chain visible to rv_text. */
static int read_pool(Pkg *p, void *file, const struct entry *e, struct rvx_pool **out)
{
    if (!e || e->size > MAX_POOL)
        return NOT_FOUND;
    struct rvx_pool *pool = osos_import_alloc(sizeof *pool + e->size);
    if (!pool)
        return NO_MEMORY;
    pool->bytes = e->size;
    pool->offset = e->offset;
    void *texts = pool + 1;
    int status = OK;
    if (p) {
        File *f;
        status = rvx_open_entry(p, e, &f);
        if (status == OK) {
            if (!rvx_read_exact(p, f, texts, e->size))
                status = NOT_FOUND;
            rvx_file_close(p, f);
        }
    } else {
        u32 got;
        if (osos_file_seek(file, e->offset, 0) ||
            osos_file_read(file, texts, e->size, &got) || got != e->size)
            status = NOT_FOUND;
    }
    if (status != OK || !valid(texts, e->size)) {
        osos_import_free(pool);
        return status == NO_MEMORY ? NO_MEMORY : NOT_FOUND;
    }
    rvx_count_alloc(p, sizeof *pool + e->size);
    *out = pool;
    return OK;
}

static struct rvx_pool *held(struct rvx_pool *head, const struct entry *e)
{
    if (e)
        for (struct rvx_pool *pool = head; pool; pool = pool->older)
            if (pool->offset == e->offset && pool->bytes == e->size)
                return pool;
    return NULL;
}

static int prepare_package(Pkg *p, const struct language *language, struct rvx_pool **out)
{
    u32 start = p->manifest->modules;
    const struct entry *e = best(language, p->catalog + start, p->entries - start);
    *out = held(p->pool, e);
    return *out ? OK : read_pool(p, NULL, e, out);
}

int rvx_text_load(Pkg *p)
{
    int status = prepare_package(p, &active, &p->pool);
    if (status == NO_MEMORY)
        p->failure = RVX_FAIL_NO_MEMORY;
    return status == OK;
}

/* Keep the core catalog just like the package catalogs. Returning to a held
 * language, including a rollback after a write failure, needs no disk. */
static int prepare_core(const struct language *language, struct rvx_pool **out)
{
    static struct entry catalog[RVX_CORE_ASSETS_MAX];
    static u32 count;
    *out = held(core_pool, best(language, catalog, count));
    if (*out)
        return OK;
    /* A short read of the trailer must not destroy the table needed to
     * release an existing override after the disk goes away. */
    struct entry scratch[RVX_CORE_ASSETS_MAX];
    struct entry *entries = count ? scratch : catalog;
    u32 n;
    void *file = rvx_core_assets(entries, &n);
    if (!file)
        return NOT_FOUND;
    if (!count)
        count = n;
    int status = read_pool(NULL, file, best(language, entries, n), out);
    osos_file_close(file);
    return status;
}

/* Only a newly read candidate can be freed. All published pools may still
 * have borrowers, even on a failed switch back to a previous language. */
static void finish_pool(Pkg *p, struct rvx_pool **head, struct rvx_pool *pool, int commit)
{
    if (!pool || pool == *head)
        return;
    struct rvx_pool **link = head;
    while (*link && *link != pool)
        link = &(*link)->older;
    if (commit) {
        if (*link)
            *link = pool->older;
        pool->older = *head;
        *head = pool;
    } else if (!*link) {
        rvx_count_free(p, sizeof *pool + pool->bytes);
        osos_import_free(pool);
    }
}

/* The vtable method at `offset` of a C++ object. */
static uintptr_t method(void *object, u32 offset)
{
    return RV_FIELD(RV_FIELD(object, 0, void *), offset, uintptr_t);
}

static void add_pool(void *set, const struct rvx_pool *pool)
{
    if (!pool)
        return;
    const struct rvx_texts *t = texts_of(pool);
    for (u32 id = 1; id < t->count; id++)
        NATIVE_CALL(BitSet_AddUtf8)(set, (const char *)t + t->offsets[id]);
}

/* Every scaled font entry's font, from the list at FontCache_Instance + 8. */
static void build_glyphs(void)
{
    void *list = (void *)(uintptr_t)((uint32_t *)ADDR_FontCache_Instance)[2];
    if (!list)
        return;
    u32 count = RV_FIELD(list, Array_count, u32);
    for (u32 i = 0; i < count; i++) {
        void *entry = NULL;
        if (!((int (*)(void *, int, void *))method(list, Array_get_method))(list, (int)i,
                                                                          &entry) ||
            !entry || RV_FIELD(entry, ScaledFontEntry_size, int16_t) > MAX_TEXT_SIZE)
            continue;
        void *font = RV_FIELD(entry, ScaledFontEntry_font, void *);
        if (!font || !((int (*)(void *))method(font, Font_uses_glyph_set_method))(font))
            continue;
        ((void (*)(void *))method(font, Font_open_method))(font);
        void *set = ((void *(*)(void *))method(font, Font_glyph_set_method))(font);
        add_pool(set, core_pool);
        for (Pkg *p = rvx_packages; p; p = p->next)
            add_pool(set, p->pool);
        u32 built = 0;
        ((int (*)(void *, u32, u32 *))method(font, Font_build_glyphs_method))(
            font, GlyphStrikeKind_Append, &built);
    }
    NATIVE_CALL(FontCache_BuildAllGlyphs)(GlyphStrikeKind_Append);
}

/* Whether Apple's first preload pass has built the fonts. */
static int fonts_built;

static int switch_pools(const Pkg *owner, const char *tag);

/* The Preferences load runs before the strings service exists. Once Apple
 * selects its bank, follow that bank rather than the saved preference.
 * Remember the selection even while a package supplies the locale. */
static void sync_apple_language(void)
{
    void *service = NATIVE_CALL(Object_GetInterface)(NATIVE_CALL(UI_GetResourceService)(),
                                                     Service_String);
    apple_language_code = RV_FIELD(service, BankResourceService_selected_code, u32);
    if (!language_owner)
        switch_pools(NULL, NULL);
}

/* UI_PreloadScreenGlyphs_BuildNormal_call: 1 once the pass built every font. */
static u32 preload_built(u32 preloader, u32 kind, u32 incremental, const void *next)
{
    u32 done = rvx_next(next, preloader, kind, incremental, 0, 0, 0);
    if (done) {
        /* Initial selection need not pass through the Settings hooks. */
        if (!fonts_built)
            sync_apple_language();
        fonts_built = 1;
        build_glyphs();
    }
    return done;
}

/* Stage every holder before publishing any text. A failed read in a later
 * package must not leave earlier packages or the owner's tag switched. */
static int switch_pools(const Pkg *owner, const char *tag)
{
    struct language next = {0};
    int status = language_for(&next, tag);
    if (status != OK)
        return status;
    if (language_owner && language_owner != owner)
        return CONFLICT;
    if (core_pool && cfw_string_equal(active.tag, next.tag)) {
        language_owner = tag ? owner : NULL;
        return OK;
    }

    struct rvx_pool *core;
    status = prepare_core(&next, &core);
    for (Pkg *p = rvx_packages; p && status == OK; p = p->next)
        if (p->pool)
            status = prepare_package(p, &next, &p->pending_pool);

    /* Readers on other tasks see only complete pool chains. No file or
     * heap calls in the publication critical section. */
    u32 irq = status == OK ? cfw_rvx_lock() : 0;
    finish_pool(NULL, &core_pool, core, status == OK);
    for (Pkg *p = rvx_packages; p; p = p->next) {
        finish_pool(p, &p->pool, p->pending_pool, status == OK);
        p->pending_pool = NULL;
    }
    if (status != OK)
        return status;
    active = next;
    language_owner = tag ? owner : NULL;
    cfw_rvx_unlock(irq);
    rvx_menus_relabel();
    rvx_screens_relabel();
    if (fonts_built)
        build_glyphs();
    return OK;
}

/* SetLanguage and ApplyLanguage have selected the bank and stored the
 * preference at these sites. Update the pools before Apple's views rebuild. */
static u32 language_set(const void *next)
{
    sync_apple_language();
    return rvx_next(next, 0, 0, 0, 0, 0, 0);
}

int rvx_text_language(const Pkg *owner, const char *tag)
{
    return switch_pools(owner, tag);
}

void rvx_text_release(const Pkg *p)
{
    if (p == language_owner)
        language_owner = NULL;
}

static const struct rvx_hook text_hooks[] = {
    {RV_SITE_SettingsModel_SetLanguage_Stored_call, (uintptr_t)language_set, 0,
     RV_HOOK_MODE_FILTER, 0},
    {RV_SITE_SettingsModel_ApplyLanguage_Stored_call, (uintptr_t)language_set, 0,
     RV_HOOK_MODE_FILTER, 0},
    {RV_SITE_UI_PreloadScreenGlyphs_BuildNormal_call, (uintptr_t)preload_built, 0,
     RV_HOOK_MODE_FILTER, 0},
};

void rvx_text_boot(const void *preferences)
{
    apple_language_code = saved_language_code(preferences);
    language_for(&active, NULL);
    prepare_core(&active, &core_pool);
    for (u32 i = 0; i < sizeof text_hooks / sizeof *text_hooks; i++)
        rvx_bind_core(text_hooks + i);
}
