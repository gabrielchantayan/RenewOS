/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* The atlas owns both the lookup index and the tiles it references. Only
 * the canvas may borrow them; no pointers survive a font draw or measure. */
struct ui_cjk_atlas {
    const uint16_t *(*lookup)(uint32_t cp, int japanese);
    const uint16_t (*halves)[4];
    const uint8_t (*left)[4], (*right)[4];
};

#if !defined(RENEW_DEVICE_SHELL) || defined(UI_CJK_MODULE)
#include "ui_cjk_data.h"

static const uint16_t *sparse_cjk(uint16_t cp, const uint16_t *keys, int count, int first) {
    int lo = 0, hi = count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (keys[mid] == cp) return ui_cjk_glyphs[first + mid];
        if (keys[mid] < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static const uint16_t *lookup_cjk(uint32_t cp, int japanese) {
    if (cp >= 0xac00 && cp <= 0xd7a3) return ui_cjk_hangul[cp - 0xac00];
    if (cp >= 0x20000 && cp <= 0x2ffff)
        return sparse_cjk((uint16_t)cp, ui_cjk_plane2,
                          sizeof(ui_cjk_plane2) / sizeof(*ui_cjk_plane2), UI_CJK_PLANE2);
    if (cp >= 0x30000 && cp <= 0x3ffff)
        return sparse_cjk((uint16_t)cp, ui_cjk_plane3,
                          sizeof(ui_cjk_plane3) / sizeof(*ui_cjk_plane3), UI_CJK_PLANE3);
    if (japanese && ((cp >= 0x3400 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfad9))) {
        const uint16_t *variant = sparse_cjk((uint16_t)cp, ui_cjk_jp,
                                            sizeof(ui_cjk_jp) / sizeof(*ui_cjk_jp), UI_CJK_JP);
        if (variant) return variant;
    }
    return ui_cjk_bitmap(cp);
}

static const struct ui_cjk_atlas embedded_cjk = {
    lookup_cjk, ui_cjk_halves, ui_cjk_left, ui_cjk_right
};
#endif
