/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* Shared by the shell and the firmware's settings provider registry. */
enum ui_settings_group {
    UI_GROUP_PLAYBACK, UI_GROUP_SOUND, UI_GROUP_DISPLAY, UI_GROUP_APPEARANCE,
    UI_GROUP_CONTROLS, UI_GROUP_LIBRARY, UI_GROUP_SYSTEM, UI_GROUP_COUNT
};
