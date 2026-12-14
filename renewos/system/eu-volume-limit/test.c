/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include "main.c"

static int32_t requested, saved;

int32_t rv_setting_get_int(rv_extension_handle ext, uint16_t key)
{
    (void)ext;
    assert(key == KEY_RANGE);
    return saved;
}

void rv_setting_flush(void)
{
    saved = requested;
}

int main(void)
{
    const struct rv_descriptor *d = rv_module_entry(NULL);
    assert(!d->hook_count);
    requested = EXTENDED;
    d->setting_changed(KEY_RANGE);
    assert(!d->hook_count);
    d = rv_module_entry(NULL);
    /* A raised ceiling must never suppress warnings, exposure limits,
     * startup protection, or change the default user limit. */
    assert(d->hook_count == 1 && d->hooks[0].site == RV_SITE_Volume_EUOffCeiling_word);
    requested = STOCK;
    d->setting_changed(KEY_RANGE);
    assert(d->hook_count == 1 && !rv_module_entry(NULL)->hook_count);
    saved = -1;
    assert(!rv_module_entry(NULL)->hook_count);
    return 0;
}
