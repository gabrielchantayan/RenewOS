/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui_locale.h"
#include "ui_font.h"
#include <stdint.h>
#include <stddef.h>

#ifdef RENEW_RVX
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
extern rv_extension_handle g_self;
#else
#include <string.h>
#endif

struct label {
    const char *key;
    uint32_t id;
    const char *armenian; /* Apple Str resource if present, RVX pool otherwise. */
};
#include "ui_locale.inc"

static int armenian;
#ifndef RENEW_RVX
static const struct host_locale *active = locales;

const char *ui_locale_name(void)
{
    if (armenian) return "Հայերեն";
    return active == locales ? "English" : active->tag;
}
#endif

int ui_locale_armenian(void)
{
    return armenian;
}

void ui_locale_set(const char *tag)
{
    armenian = !strcmp(tag, "hy_AM") || !strcmp(tag, "hy");
    ui_font_set_japanese(tag[0] == 'j' && tag[1] == 'a');
#ifndef RENEW_RVX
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
            if (label->armenian && armenian) return label->armenian;
#ifdef RENEW_RVX
            const char *text = label->armenian
                ? ResourceService_GetString(UI_GetResourceService(), label->id)
                : rv_text(g_self, label->id);
            return text && *text ? text : key;
#else
            return label->armenian ? key : active->text[label->id];
#endif
        }
    }
    return key;
}
