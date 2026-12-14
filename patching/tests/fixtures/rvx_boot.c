/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdint.h>
#include <string.h>

#define _Static_assert(...)
#include "rvx/native_ui.h"
#undef _Static_assert
#include "fake_files.h"

#undef NATIVE_CALL
#define NATIVE_CALL(name) name
#include "rvx/boot_console.c"

/* Keep the native hook's function address intact on a 64-bit host. */
struct host_hook {
    uintptr_t site, value;
    int16_t priority;
    uint8_t mode, reserved;
};
static const struct host_hook *layout_hook;
#define rvx_hook host_hook
#define u32 uintptr_t
#define rvx_bind_core(h) (layout_hook = (h))
#include "rvx/native_templates.c"
#undef u32

static unsigned layouts, lookups, locked;
static uint8_t pane[1024], settings[1024];

u32 cfw_rvx_lock(void) { assert(!locked); return ++locked; }
void cfw_rvx_unlock(u32 state) { assert(locked == state); locked--; }
void cfw_rvx_sync(const void *start, const void *end)
{
    (void)start;
    (void)end;
    assert(!"a diagnostic strip reached the UI");
}

uint32_t Clock_GetMicroseconds(void) { return 1000000; }
void *UI_GetLayoutManager(void) { return &layouts; }
void *UI_ResolveTemplateView(void *manager, uint32_t id, uint8_t *out)
{
    assert(manager == &layouts && !out);
    lookups++;
    return id == RES_SettingsPreview_Template ? settings : pane;
}

u32 rvx_next(const void *next, u32 manager, u32 layout, u32 c, u32 d, u32 e, u32 f)
{
    assert(next == &layouts && manager == 42 && layout == 7 && !(c | d | e | f));
    assert(!rvx_boot_log_active());
    busy = 0;
    /* A hook reached inside the first continuation and a later library
     * reload must not draw (MMIO is unmapped here) or touch the disk. */
    rvx_boot_log_hook("music", 0xabba, 1);
    rvx_boot_log("LIBRARY RELOAD");
    rvx_boot_log_flush();
    return ++layouts;
}

int main(void)
{
    const char *path = "/Reprise/boot_stage.txt";
    char prior[256] = {0};
    fake_put(path, prior, sizeof prior);
    assert(rvx_boot_log_active());
    append_ram("SAFE MODE");
    rvx_boot_log_flush();
    append_ram("FIRST LAYOUT");
    assert(fake_writes == 1 && fake_deletes == 1);
    /* Model an in-flight early log so the fixture never drives a real LCD. */
    busy = 1;
    unsigned style = TemplateView_enter_styles + LayoutKind_FullScreen;
    settings[style] = 17;
    core_templates_register();
    typedef uintptr_t (*layout_fn)(uintptr_t, uintptr_t, const void *);
    layout_fn display = (layout_fn)layout_hook->value;
    assert(display(42, 7, &layouts) == 1 && pane[style] == 17);
    unsigned first = lookups;
    pane[style] = 23;
    assert(display(42, 7, &layouts) == 2 && pane[style] == 23 && lookups == first);
    rvx_boot_log_done();
    assert(fake_writes == 2 && fake_deletes == 1 && !locked);
    uint32_t bytes;
    assert(!fake_read(fake_find(path, 0), prior, sizeof prior, &bytes));
    assert(bytes == strlen("SAFE MODE\nFIRST LAYOUT\n") &&
           !memcmp(prior, "SAFE MODE\nFIRST LAYOUT\n", bytes));
    const struct rv_boot_transcript *log = rv_debug_boot_log();
    assert(strstr(log->text, "LIBRARY RELOAD") && !strstr(log->text, "music"));
    assert(log->used == strlen(log->text) && log->used > bytes);
    for (unsigned i = 0; i < sizeof log->text; ++i)
        append_ram("reload");
    assert(log->used == UINT32_MAX && !memcmp(log->text, prior, bytes));
    return 0;
}
