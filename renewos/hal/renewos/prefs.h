/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* One on-disk namespace for every RenewOS panel. Never renumber a key. */
enum {
    KEY_CLASSIC = 1,
    KEY_MODES = 2,
    KEY_APPEARANCE = 3,
    KEY_WHEEL = 4,
    KEY_PLAY_MODE = 5,
    KEY_SHORTCUTS = 6,
    /* 7 was the idle artwork cursor. Startup now checks every album. */
    KEY_MENUS = 8,
    /* Low 16 bits: Classic language when the override was chosen.
     * Bit 16 selects Vietnamese; legacy Armenian values have it clear. */
    KEY_ARMENIAN_BASE = 9,
    KEY_VOLUME = 10,
    /* 12 was the shell-only sorting fallback. */
    KEY_REDUCE_MOTION = 13,
    KEY_RETURN_DELAY = 14,
    KEY_SCHEDULE = 15,
    KEY_HISTORY = 16,
    KEY_AUDIO = 17,
    KEY_STYLE = 18,
    KEY_SPOKEN_RATE = 19,
    KEY_BOOKS = 20,
    KEY_THEMES = 21,
    KEY_SCREEN_OFF_ON_LOCK = 22
};
