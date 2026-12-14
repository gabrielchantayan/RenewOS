/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui_locale.h"
#include "ui_font.h"
#include <stdint.h>
#include <stddef.h>

#ifdef RENEW_DEVICE_SHELL
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "renew_system.h"
#else
#include <string.h>
#endif

struct native_text {
    const char *armenian, *vietnamese;
};
struct label {
    const char *key;
    uint32_t id;
    const struct native_text *native; /* Apple Str resource if present, system pool otherwise. */
};
#include "ui_locale.inc"

static enum ui_language custom;
#ifndef RENEW_DEVICE_SHELL
static const struct host_locale *active = locales;

const char *ui_locale_name(void)
{
    if (custom == UI_ARMENIAN) return UI_ARMENIAN_NAME;
    if (custom == UI_VIETNAMESE) return UI_VIETNAMESE_NAME;
    return active == locales ? "English" : active->tag;
}
#endif

enum ui_language ui_locale_custom(void)
{
    return custom;
}

void ui_locale_set(const char *tag)
{
    custom = UI_STOCK;
    if (!strcmp(tag, "hy_AM") || !strcmp(tag, "hy")) custom = UI_ARMENIAN;
    if (!strcmp(tag, "vi_VN") || !strcmp(tag, "vi")) custom = UI_VIETNAMESE;
    ui_font_set_japanese(tag[0] == 'j' && tag[1] == 'a');
#ifndef RENEW_DEVICE_SHELL
    active = locales; /* English if no exact or language-only pool exists. */
    for (size_t i = 1; i < sizeof locales / sizeof *locales; ++i) {
        const char *name = locales[i].tag;
        size_t n = strlen(name);
        if (!strncmp(tag, name, n) && (!tag[n] || tag[n] == '_')) {
            active = &locales[i];
            if (!tag[n]) break;
        }
    }
#endif
}

const char *ui_tr(const char *key)
{
    if (!key || !*key) return key;
    size_t lo = 0, hi = sizeof labels / sizeof *labels;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const struct label *label = &labels[mid];
        int cmp = strcmp(key, label->key);
        if (cmp < 0) hi = mid;
        else if (cmp > 0) lo = mid + 1;
        else {
            if (label->native) {
                if (custom == UI_ARMENIAN) return label->native->armenian;
                if (custom == UI_VIETNAMESE) return label->native->vietnamese;
            }
#ifdef RENEW_DEVICE_SHELL
            const char *text = label->native
                ? ResourceService_GetString(UI_GetResourceService(), label->id)
                : rv_text(renew_shell->owner, label->id);
            return text && *text ? text : key;
#else
            return label->native ? key : active->text[label->id];
#endif
        }
    }
    return key;
}
