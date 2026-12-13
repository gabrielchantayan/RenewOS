/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "rv_panel.h"

/* Optional UI-task service returned by rv_extension_service("equalizer").
 * Custom follows the stock presets. The provider owns live edits and storage;
 * the presenter translates the English row labels and named values. */
struct rv_equalizer {
    rv_panel_fn panel;
};
