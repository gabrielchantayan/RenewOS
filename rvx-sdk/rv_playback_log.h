/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* Optional UI-task service returned by rv_extension_service("playback-log").
 * The logger owns the settings. Changing scrobbles preserves active reports. */
struct rv_playback_log {
    int (*scrobbling)(void);
    void (*set_scrobbling)(int on);
};
