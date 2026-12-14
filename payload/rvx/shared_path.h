/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../renew_layout.h"

#define SHARED_PATH_MAX 257u /* volume-0 legacy path, not counting NUL */

/* The resident FAT resolver and the loadable scanner share these only for
 * the duration of a synchronous walk. No sector numbers go to disk. */
struct directory_ref {
    void *volume;
    struct fat_entry *entry;
    uint32_t first_sector, sector, slot, root;
};

struct shared_position {
    uint32_t start, sector, slot;
};

struct shared_hint {
    const char *name;
    void *volume;
    uint32_t parent_sector, parent_slot;
    struct shared_position position;
};

enum { SHARED_MAX_DIRECTORIES = 16 };
struct shared_scan {
    unsigned depth, seeded, stale;
    struct shared_hint path[SHARED_MAX_DIRECTORIES];
    /* Timed seeded lookups only, not the unhinted retries or unrelated files. */
    uint32_t missed, seeded_us, missed_us;
};

void cfw_reprise_scan(struct shared_scan *scan, int enable);
/* Changes across each volume invalidation and database remount. */
uint32_t cfw_reprise_generation(void);

static inline unsigned shared_ascii_lower(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static inline int shared_reserved_root(const uint8_t *p, unsigned bytes)
{
    static const char *const reserved[] = {
        ".rockbox", ".trashes", ".spotlight-v100", ".fseventsd", "ipod_control",
        &RENEW_ROOT[1], "reprise", "revola", "system volume information",
    };
    for (unsigned i = 0; i < sizeof reserved / sizeof *reserved; i++) {
        unsigned n = 1;
        const char *name = reserved[i];
        while (*name && n < bytes &&
               shared_ascii_lower(p[n]) == shared_ascii_lower((uint8_t)*name)) {
            n++;
            name++;
        }
        if (!*name && (n == bytes || p[n] == '/'))
            return 1;
    }
    return 0;
}

static inline int shared_utf8(const uint8_t *p, unsigned bytes)
{
    for (unsigned i = 0; i < bytes;) {
        unsigned lead = p[i++];
        if (lead < 0x80) {
            if (lead < 0x20 || lead == 0x7f)
                return 0;
            continue;
        }
        unsigned count, code, min;
        if (lead >= 0xc2 && lead <= 0xdf) {
            count = 1;
            code = lead & 31;
            min = 0x80;
        } else if (lead >= 0xe0 && lead <= 0xef) {
            count = 2;
            code = lead & 15;
            min = 0x800;
        } else if (lead >= 0xf0 && lead <= 0xf4) {
            count = 3;
            code = lead & 7;
            min = 0x10000;
        } else {
            return 0;
        }
        if (count > bytes - i)
            return 0;
        while (count--) {
            unsigned tail = p[i++];
            if ((tail & 0xc0) != 0x80)
                return 0;
            code = (code << 6) | (tail & 63);
        }
        if (code < min || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
            return 0;
    }
    return 1;
}

static inline int shared_path_syntax(const uint8_t *p, unsigned bytes)
{
    if (bytes <= 1 || bytes > SHARED_PATH_MAX || p[0] != '/')
        return 0;
    const unsigned first = 1;
    unsigned start = first;
    for (unsigned i = first; i <= bytes; i++) {
        if (i != bytes && p[i] != '/') {
            if (p[i] == '\\' || p[i] == ':')
                return 0;
            continue;
        }
        unsigned n = i - start;
        if (!n || (n == 1 && p[start] == '.') ||
            (n == 2 && p[start] == '.' && p[start + 1] == '.'))
            return 0;
        start = i + 1;
    }
    return shared_utf8(p + first, bytes - first);
}

static inline int shared_path_valid(const uint8_t *p, unsigned bytes)
{
    return shared_path_syntax(p, bytes) && !shared_reserved_root(p, bytes);
}

