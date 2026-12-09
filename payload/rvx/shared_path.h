/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define SHARED_PATH_MAX 257u /* volume-0 legacy path, not counting NUL */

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

static inline int shared_path_valid(const uint8_t *p, unsigned bytes)
{
    const char prefix[] = "/Music/";
    const unsigned first = sizeof prefix - 1;
    if (bytes <= first || bytes > SHARED_PATH_MAX)
        return 0;
    for (unsigned i = 0; i < first; i++)
        if (p[i] != (uint8_t)prefix[i])
            return 0;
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

