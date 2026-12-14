/* SPDX-License-Identifier: GPL-3.0-only */
#include "rv_api.h"
#define UI_CJK_MODULE
#include "ui_font_cjk.h"

const struct rv_descriptor *rv_module_entry(rv_extension_handle self) {
    (void)self;
    static const struct rv_descriptor module = {
        .size = sizeof module,
        .service = &embedded_cjk,
    };
    return &module;
}
