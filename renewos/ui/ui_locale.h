/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* One locale on the UI task. Pass only interface literals, never media tags,
 * user playlists, device or accessory names. Results are borrowed. */
void ui_locale_set(const char *tag);
const char *ui_locale_name(void);
const char *ui_tr(const char *key);

/* Languages for which RenewOS supplies its own replacements for Apple Str. */
enum ui_language { UI_STOCK, UI_ARMENIAN, UI_VIETNAMESE, UI_LANGUAGE_COUNT };
enum ui_language ui_locale_custom(void);
#define UI_ARMENIAN_NAME "Հայերեն"
#define UI_VIETNAMESE_NAME "Tiếng Việt"
