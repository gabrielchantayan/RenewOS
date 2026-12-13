/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* One locale on the UI task. Pass only interface literals, never media tags,
 * user playlists, device or accessory names. Results are borrowed. */
void ui_locale_set(const char *tag);
const char *ui_locale_name(void);
const char *ui_tr(const char *key);
int ui_locale_armenian(void);
