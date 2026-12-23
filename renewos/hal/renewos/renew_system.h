/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* The firmware registry owns this record for the lifetime of the system
 * image. Shared allocation, settings, file and timer calls use it as an
 * opaque accounting key. Opening a canvas never transfers ownership. */
typedef struct rv_extension_record *renew_owner;

struct renew_system_context {
    renew_owner owner;
    const struct rv_equalizer *equalizer;
    const struct rv_library_sorting *sorting;
    const struct rv_playback_log *playback_log;
    /* Visible provider index within a group, or its count for row -1. */
    int (*settings_provider)(int group, int row);
};

/* Both the resident shell and its demand-loaded atlas use the system ABI.
 * Only the shell keeps the context; the atlas exports immutable resources. */
const struct rv_descriptor *renew_system_entry(struct renew_system_context *context);
extern const struct renew_system_context *renew_shell;
