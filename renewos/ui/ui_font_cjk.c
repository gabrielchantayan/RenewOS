/* SPDX-License-Identifier: GPL-3.0-only */
#include "rv_api.h"
#include "renew_system.h"
#define UI_CJK_MODULE
#include "ui_font_cjk.h"

const struct rv_descriptor *renew_system_entry(struct renew_system_context *context) {
    (void)context;
    static const struct rv_descriptor module = {
        .size = sizeof module,
        .service = &embedded_cjk,
    };
    return &module;
}
