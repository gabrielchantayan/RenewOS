/* SPDX-License-Identifier: GPL-3.0-only */

/* The texts behind rv_text_id (rvx-sdk/rv_text.h). A package holds the pool of
 * the iPod's language from its start, read from its file (struct rvx_texts).
 * The runtime's own pools follow its bitmaps in the asset trailer of
 * renewos.bin. A switch to a language the holder has no pool for reads one
 * and keeps the old ones: a package keeps its main module until the iPod
 * restarts, so every text handed out stays valid until then. */

#pragma once
#include "internal.h"
#include "translations.h"

/* A key of payload/rvx/translations/en.toml: CORE_TEXT(key) or
 * CORE_TEXT(group, key). */
#define CORE_TEXT(...) ((uint16_t)RV_TEXT(__VA_ARGS__))

/* One language's texts: `count` 16-bit offsets from the start of the struct,
 * one per id, then the texts, each NUL-terminated. Id 0 is "", 1 the
 * manifest's name, 2 its description, then the keys of translations/en.toml
 * in order. At most 0x7fff ids and 64 KB. */
struct rvx_texts {
    u32 count;
    uint16_t offsets[];
};

/* The text of `id`: the runtime's pool for a NULL package or an id with
 * RV_TEXT_STOCK_BIT, else the package's. "" for 0, for an id past the pool
 * and while the package has no pool. */
const char *rvx_text(const Pkg *, uint16_t id);
/* Reads the pool of `p` in the locale, else the language, else English. 0
 * when the file has none it can read; RVX_FAIL_NO_MEMORY in p->failure when
 * memory ran out. */
int rvx_text_load(Pkg *p);
/* Reads the saved language from the preferences Apple just loaded, the
 * runtime's pool, and binds the language switch. */
void rvx_text_boot(const void *preferences);
/* rv_language_set: `owner` replaces the locale with `tag`; a NULL tag returns
 * to Apple's language. The pools follow at once. */
int rvx_text_language(const Pkg *owner, const char *tag);
/* The start of `p` failed: a tag it set ends when Apple applies its language
 * at the end of boot. */
void rvx_text_release(const Pkg *p);
/* The iPod's locale, such as "en_US" or "de_DE", or the tag of
 * rv_language_set. */
const char *rvx_text_locale(void);
