/* SPDX-License-Identifier: GPL-3.0-only */
#include "screen.h"
#include "native_ui.h"
#include "cfw.h"
#include "osos.h"
#include "patch.h"
#include "../../rvx-sdk/rv_debug.h"
#include "runtime.h"
#include "usb_mode.h"

/* A block an extension holds: linked both ways on its owner's list, so a free
 * unlinks it without a walk, 16 bytes so the data stays 8-byte aligned. */
struct rvx_block {
    struct rvx_block *next, **link;
    Pkg *owner;
    u32 bytes;
};

static struct rvx_block *core_heap; /* the blocks of the runtime's own screens */
static u32 core_bytes;              /* the heap those blocks take */

/* The heap an Apple block of `bytes` takes: the size rounded to words, an
 * 8-byte header, rounded to 8, at least 16. */
static u32 heap_cost(u32 bytes)
{
    u32 block = (((bytes + 3) & ~3u) + 8 + 7) & ~7u;
    return block < 16 ? 16 : block;
}

/* Masked: an extension may allocate and free on the USB task. */
void rvx_count_alloc(Pkg *p, u32 bytes)
{
    u32 irq = cfw_rvx_lock();
    if (!p)
        core_bytes += heap_cost(bytes);
    else if ((p->live += heap_cost(bytes)) > p->peak)
        p->peak = p->live;
    cfw_rvx_unlock(irq);
}

void rvx_count_free(Pkg *p, u32 bytes)
{
    u32 irq = cfw_rvx_lock();
    *(p ? &p->live : &core_bytes) -= heap_cost(bytes);
    cfw_rvx_unlock(irq);
}

/* The runtime image (with gate.c's alignment headroom), core screens and
 * built-in services. Optional extensions report their own usage. */
u32 rvx_core_bytes(void)
{
    u32 bytes = heap_cost(rvx_trailer.memory + 7) + core_bytes;
    for (const Pkg *p = rvx_packages; p && p->system; p = p->next)
        bytes += p->live;
    return bytes;
}

void *rvx_alloc(Pkg *p, u32 bytes)
{
    struct rvx_block **heap = p ? &p->heap : &core_heap;
    if (bytes > 0x7ffffff0)
        return NULL;
    struct rvx_block *b = osos_import_alloc(sizeof *b + bytes);
    if (!b)
        return NULL;
    b->owner = p;
    b->bytes = bytes;
    rvx_count_alloc(p, sizeof *b + bytes);
    /* Masked: an extension may allocate and free on the USB task. */
    u32 irq = cfw_rvx_lock();
    b->next = *heap;
    b->link = heap;
    if (b->next)
        b->next->link = &b->next;
    *heap = b;
    cfw_rvx_unlock(irq);
    return b + 1;
}

void rvx_free(Pkg *p, void *data)
{
    struct rvx_block *b = data ? (struct rvx_block *)data - 1 : NULL;
    if (!b || b->owner != p || !b->link)
        return;
    u32 irq = cfw_rvx_lock();
    *b->link = b->next;
    if (b->next)
        b->next->link = b->link;
    b->link = NULL;
    cfw_rvx_unlock(irq);
    if (p) {
        rvx_forget_colors(p, data, b->bytes);
        rvx_forget_provider(p, data, b->bytes);
        rvx_forget_reload(p, data, b->bytes);
    }
    rvx_count_free(p, sizeof *b + b->bytes);
    osos_import_free(b);
}

/* Extension timers: each is its own recipient, a native timer and the
 * callback. A stopped timer stays allocated for two grace ticks, because an
 * event it posted before the stop may still be in the queue; the grace timer
 * runs only while a stopped timer or a closing frame waits. */
struct rvx_timer {
    const void *vtable; /* the recipient's: only the event slot */
    u32 native[EventTimer_bytes / 4];
    struct rvx_timer *next;
    Pkg *pkg;
    void (*callback)(void *); /* NULL once stopped */
    void *arg;
    uint8_t repeat, retiring; /* grace ticks left before it is freed */
};

typedef void (*TimerOp)(void *);
typedef void (*TimerInit)(void *, void *, u32, void *);

enum { GRACE_MS = 1000 };
static struct {
    const void *vtable;
} grace;
static u32 grace_timer[EventTimer_bytes / 4];
static uint8_t grace_ready, grace_armed;

static void arm_grace(void)
{
    if (!grace_ready) {
        ((TimerInit)ADDR_UI_InitializeEventTimer)(&grace, grace_timer, GRACE_MS, NULL);
        ((void (*)(void *, u32))ADDR_Timer_SetPeriod)(grace_timer, GRACE_MS);
        grace_ready = 1;
    }
    if (!grace_armed) {
        ((TimerOp)ADDR_Timer_Start)(grace_timer);
        grace_armed = 1;
    }
}

static PATCH_ARM u32 grace_event(void *self, const uint8_t *event)
{
    (void)self;
    if (!event || RV_FIELD(event, Event_kind, u32) != Event_Timer)
        return 0;
    int waiting = 0;
    grace_armed = 0;
    for (Pkg *p = rvx_packages; p; p = p->next)
        for (struct rvx_timer **link = &p->timers; *link;) {
            struct rvx_timer *t = *link;
            if (t->retiring && --t->retiring == 0) {
                *link = t->next;
                rvx_count_free(p, sizeof *t);
                osos_import_free(t);
                continue;
            }
            waiting |= t->retiring != 0;
            link = &t->next;
        }
    if (rvx_retire_frames())
        waiting = 1;
    if (waiting)
        arm_grace();
    return 1;
}

static const void *const grace_vtable[EventRecipient_event_method / 4 + 1] = {
    [EventRecipient_event_method / 4] = grace_event};

void rvx_retire_later(void)
{
    grace.vtable = grace_vtable;
    arm_grace();
}

static void stop(Pkg *p, struct rvx_timer *t)
{
    if (!t)
        return;
    struct rvx_timer *it = p->timers;
    while (it && it != t)
        it = it->next;
    if (!it || t->retiring)
        return;
    ((TimerOp)ADDR_Timer_Stop)(t->native);
    t->callback = NULL;
    t->retiring = 2;
    rvx_retire_later();
}

/* A repeating timer is armed again before its callback runs, so the period
 * does not drift by the callback's time. */
static PATCH_ARM u32 event(struct rvx_timer *t, const uint8_t *event)
{
    if (!event || RV_FIELD(event, Event_kind, u32) != Event_Timer)
        return 0;
    void (*callback)(void *) = t->callback;
    if (callback && t->repeat)
        ((TimerOp)ADDR_Timer_Start)(t->native);
    else if (!t->retiring)
        stop(t->pkg, t);
    if (callback)
        callback(t->arg);
    return 1;
}

static const void *const timer_vtable[EventRecipient_event_method / 4 + 1] = {
    [EventRecipient_event_method / 4] = event};

static struct rvx_timer *timer_start(Pkg *p, u32 ms, int repeat, void (*cb)(void *),
                                     void *arg)
{
    if (!ms || !cb)
        return NULL;
    struct rvx_timer *t = osos_import_alloc(sizeof *t);
    if (!t)
        return NULL;
    rvx_count_alloc(p, sizeof *t);
    t->vtable = timer_vtable;
    t->pkg = p;
    t->callback = cb;
    t->arg = arg;
    t->repeat = repeat != 0;
    t->retiring = 0;
    t->next = p->timers;
    p->timers = t;
    ((TimerInit)ADDR_UI_InitializeEventTimer)(t, t->native, ms, NULL);
    ((void (*)(void *, u32))ADDR_Timer_SetPeriod)(t->native, ms);
    ((TimerOp)ADDR_Timer_Start)(t->native);
    return t;
}

void rvx_stop_timers(Pkg *p, const struct rvx_module *m)
{
    for (struct rvx_timer *t = p->timers, *next; t; t = next) {
        next = t->next;
        if (t->callback &&
            (!m || (uintptr_t)t->callback - (uintptr_t)m->image < m->text))
            stop(p, t);
    }
}

void rvx_cleanup(Pkg *p)
{
    rvx_stop_timers(p, NULL);
    while (p->files)
        rvx_file_close(p, p->files);
    while (p->heap)
        rvx_free(p, p->heap + 1);
}

static u32 format(char *out, u32 cap, u32 n, const char *suffix)
{
    char digits[16];
    u32 i = 0, j = 0, group = 0;
    do {
        if (group == 3) {
            digits[i++] = ',';
            group = 0;
        }
        digits[i++] = '0' + n % 10;
        n /= 10;
        group++;
    } while (n);
    while (i && j + 1 < cap)
        out[j++] = digits[--i];
    while (*suffix && j + 1 < cap)
        out[j++] = *suffix++;
    if (cap)
        out[j] = 0;
    return j;
}

uint32_t rv_format_number(char *out, uint32_t cap, uint32_t n)
{
    return format(out, cap, n, "");
}

uint32_t rv_format_size(char *out, uint32_t cap, uint32_t n)
{
    u32 unit = n >= 1048576 ? 1048576 : 1024;
    u32 tenth = ((n % unit) * 10 + unit / 2) / unit;
    char suffix[] = {'.', '0' + tenth % 10, ' ', unit == 1024 ? 'K' : 'M', 'B', 0};
    return format(out, cap, n / unit + tenth / 10, suffix);
}

/* The last text logged, for emulator inspection, including early boot. */
const char *volatile rvx_last_log;

void rv_log(const char *s)
{
    rvx_last_log = s;
}

#define VIEW_TREE_DEPTH 16 /* deeper than any stock screen; bounds a broken tree */

/* A view on its own compositor layer keeps its pixels until its own window is
 * dirtied, so a change to colours or artwork dirties every view. Only container
 * views (their find slot is View_FindViewById) carry the child array. */
static void invalidate_tree(uint8_t *view, uint32_t depth)
{
    NATIVE_CALL(View_InvalidateRect)(view, (const int32_t *)(view + View_bounds));
    void **vtable = RV_FIELD(view, 0, void **);
    if (depth > VIEW_TREE_DEPTH ||
        vtable[View_find_view_method / 4] != (void *)ADDR_View_FindViewById)
        return;
    uint32_t count = RV_FIELD(view, View_child_count, uint32_t);
    uint8_t **children = RV_FIELD(view, View_child_items, uint8_t **);
    for (uint32_t i = 0; children && i < count; i++)
        if (children[i])
            invalidate_tree(children[i], depth + 1);
}

/* The canvas view's rectangle {top, left, bottom, right} in the root's space,
 * or NULL when the caller's canvas is not on top. */
static const int32_t *canvas_view(Pkg *p)
{
    struct frame *f = rvx_shown();
    if (!f || f->ctx.self != p || f->screen->kind != RV_SCREEN_KIND_CANVAS || !f->view)
        return NULL;
    return (const int32_t *)((const uint8_t *)f->view + View_bounds);
}

/* How many times ui_redraw has run this boot. */
static u32 redraw_count;

void rv_ui_redraw(rv_extension_handle self)
{
    (void)self;
    redraw_count++;
    osos_ui_invalidate();
    uint8_t *root = NATIVE_CALL(UI_GetRootView)();
    if (root)
        invalidate_tree(root, 0);
}

uint32_t rv_ui_redraw_count(void)
{
    return redraw_count;
}

/* A rect redraws only that part of the canvas, in the root's space; the
 * firmware clips the draw to what it repaints. NULL redraws all of it. */
void rv_ui_invalidate(rv_extension_handle self, const struct rv_rect *r)
{
    struct frame *f = rvx_shown();
    const int32_t *view = canvas_view((Pkg *)self);
    if (!view)
        return;
    if (!r) {
        if (f && !f->screen->title && !f->screen->title_text) {
            static const int32_t full[] = {0, 0, RVX_SCREEN_HEIGHT, 320};
            osos_ui_invalidate_rect(full);
        } else {
            osos_ui_invalidate_rect(view);
        }
        return;
    }
    if (r->width <= 0 || r->height <= 0)
        return;
    int32_t part[] = {view[0] + r->y, view[1] + r->x, view[0] + r->y + r->height,
                      view[1] + r->x + r->width};
    osos_ui_invalidate_rect(part);
}

/* NULL reads every open screen of the extension again, the panes that last
 * showed its rows and its status indicators. */
void rv_ui_refresh(rv_extension_handle self, const char *s)
{
    Pkg *p = (Pkg *)self;
    for (struct frame *f = rvx_top; f; f = f->parent)
        if (f->ctx.self == p &&
            (!s || (f->screen->id && cfw_string_equal(f->screen->id, s)))) {
            if (f->native)
                core_lists_ask_available(f->native, f->screen, &f->ctx);
            rvx_native_refresh(f);
        }
    if (!s) {
        rvx_refresh_pane(p);
        rvx_indicators_refresh(p);
    }
    rv_ui_invalidate(self, NULL);
}

/* One of the package's 4,096 resource ids, which its strings and bitmaps
 * share; 0 when they run out. */
static u32 take_id(Pkg *p)
{
    static u32 next = 0x72580000;
    if (!rvx_bank || p->resource_count == 4096)
        return 0;
    if (!p->resource_base) {
        p->resource_base = next;
        next += 4096;
    }
    return p->resource_base + p->resource_count++;
}

/* The bank's override of `type` under `id`: its length and data words, NULL
 * for none. */
static u32 *override_of(u32 type, u32 id)
{
    u32 *entry;
    void *map = RV_FIELD(rvx_bank, ResourceBank_overrides, void *);
    return map && NATIVE_CALL(ResourceOverrides_Find)(map, type, id, &entry) ? entry
                                                                             : NULL;
}

/* Stores a copy of `data` under `id`; 0 when the heap has no room for it. */
static int store(u32 type, u32 id, const void *data, u32 bytes)
{
    osos_resource_set(rvx_bank, type, id, data, bytes);
    return override_of(type, id) != NULL;
}

/* Stores `id` the package took last, or gives the id back. */
static u32 store_taken(Pkg *p, u32 type, u32 id, const void *data, u32 bytes)
{
    if (store(type, id, data, bytes))
        return id;
    p->resource_count--;
    return 0;
}

uint32_t rv_resource_string(rv_extension_handle self, const char *s)
{
    Pkg *p = (Pkg *)self;
    u32 bytes = 0;
    while (s && s[bytes])
        bytes++;
    if (!s || bytes > 65534)
        return 0;
    u32 id = take_id(p);
    return id ? store_taken(p, Resource_String, id, s, bytes + 1) : 0;
}

static u32 bmap_bytes(const void *bmap)
{
    return BMap_payload + RV_FIELD(bmap, BMap_payload_bytes, u32);
}

uint32_t rv_resource_bmap(rv_extension_handle self, const void *bmap)
{
    Pkg *p = (Pkg *)self;
    if (!bmap || !rvx_bmap_whole(bmap))
        return 0;
    u32 id = take_id(p);
    return id ? store_taken(p, Resource_BMap, id, bmap, bmap_bytes(bmap)) : 0;
}

/* A BMap of the same size goes over the stored copy in place, so the views
 * that borrowed it draw the new pixels; another size replaces the copy. */
int rv_resource_bmap_update(rv_extension_handle self, uint32_t id, const void *bmap)
{
    Pkg *p = (Pkg *)self;
    if (!bmap || !rvx_bmap_whole(bmap) || !p->resource_base ||
        id - p->resource_base >= p->resource_count)
        return 0;
    u32 bytes = bmap_bytes(bmap), *entry = override_of(Resource_BMap, id);
    if (!entry || entry[ResourceOverride_length / 4] != bytes)
        return store(Resource_BMap, id, bmap, bytes);
    uint8_t *to = (uint8_t *)entry[ResourceOverride_data / 4];
    for (u32 i = 0; i < bytes; i++)
        to[i] = ((const uint8_t *)bmap)[i];
    return 1;
}

/* The core's exports (rvx-sdk/core.toml) that call the runtime's own
 * functions. A handle is the extension's package. */
#define PKG ((Pkg *)self)

int rv_hook_bind(rv_extension_handle self, const struct rv_hook *hook)
{
    return rvx_bind(PKG, (const struct rvx_hook *)hook);
}

int rv_hook_unbind(rv_extension_handle self, const struct rv_hook *hook)
{
    return rvx_unbind(PKG, (const struct rvx_hook *)hook);
}

uint32_t rv_hook_next(const void *next, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                      uint32_t e, uint32_t f)
{
    return rvx_next(next, a, b, c, d, e, f);
}

int32_t rv_setting_get_int(rv_extension_handle self, uint16_t key)
{
    return rvx_shown_value(PKG, key);
}

int rv_setting_set_int(rv_extension_handle self, uint16_t key, int32_t value)
{
    return rvx_set_int(PKG, key, value);
}

uint32_t rv_setting_read(rv_extension_handle self, uint16_t key, void *out,
                         uint32_t capacity)
{
    return rvx_read_setting(PKG, key, out, capacity);
}

int rv_setting_write(rv_extension_handle self, uint16_t key, uint8_t type,
                     const void *data, uint32_t bytes)
{
    return rvx_write_setting(PKG, key, type, data, bytes);
}

void rv_setting_flush(void)
{
    cfw_rvx_flush();
}

int rv_setting_commit(rv_extension_handle self)
{
    return rvx_commit(PKG);
}

int rv_settings_reset_all(void)
{
    if (!cfw_disk_idle())
        return RV_CONFLICT;
    cfw_settings_reset(NATIVE_CALL(SettingsModel_GetInstance)());
    return RV_OK;
}

void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    return rvx_alloc(PKG, bytes);
}

void rv_free(rv_extension_handle self, void *block)
{
    rvx_free(PKG, block);
}

uint32_t rv_heap_free_bytes(void)
{
    return RV_FIELD(*(void **)ADDR_MainHeap, MainHeap_free_bytes, uint32_t);
}

uint32_t rv_irq_save(void)
{
    return cfw_rvx_lock();
}

void rv_irq_restore(uint32_t state)
{
    cfw_rvx_unlock(state);
}

int rv_module_load(rv_extension_handle self, uint32_t module)
{
    return rvx_load(PKG, module);
}

void rv_module_unload(rv_extension_handle self, uint32_t module)
{
    rvx_unload(PKG, module);
}

const void *rv_module_service(rv_extension_handle self, uint32_t module)
{
    return rvx_service(PKG, module);
}

const void *rv_extension_service(const char *id)
{
    return rvx_extension_service(id);
}

struct rv_timer *rv_timer_start(rv_extension_handle self, uint32_t ms, int repeat,
                                void (*callback)(void *arg), void *arg)
{
    return (struct rv_timer *)timer_start(PKG, ms, repeat, callback, arg);
}

void rv_timer_stop(rv_extension_handle self, struct rv_timer *timer)
{
    stop(PKG, (struct rvx_timer *)timer);
}

int rv_ui_push(rv_extension_handle self, const char *screen, void *arg)
{
    return rvx_push(PKG, screen, arg);
}

void rv_ui_pop(rv_extension_handle self)
{
    rvx_pop(PKG);
}

void rv_ui_select(rv_extension_handle self, const char *screen, uint32_t row)
{
    rvx_select(PKG, screen, row);
}

int rv_ui_set_colors(rv_extension_handle self, const rv_color *roles)
{
    return rvx_colors(PKG, roles);
}

uint32_t rv_ui_stock_view(uint32_t view)
{
    return rvx_stock_view(view);
}

void *rv_asset_load(rv_extension_handle self, const char *name, uint32_t *bytes)
{
    return rvx_asset_load(PKG, name, bytes);
}

int rv_asset_read(rv_extension_handle self, const char *name, uint32_t offset, void *out,
                  uint32_t bytes, uint32_t *got)
{
    return rvx_asset_read(PKG, name, offset, out, bytes, got);
}

int rv_asset_open(rv_extension_handle self, const char *name, struct rv_file **file)
{
    return rvx_asset_open(PKG, name, (File **)file);
}

int rv_asset_set_provider(rv_extension_handle self,
                          const struct rv_asset_provider *provider)
{
    return rvx_provider(PKG, provider);
}

int rv_file_open(rv_extension_handle self, const char *name, enum rv_file_mode mode,
                 struct rv_file **file)
{
    return rvx_file_open(PKG, name, mode, (File **)file);
}

int rv_file_read(rv_extension_handle self, struct rv_file *file, void *out,
                 uint32_t bytes, uint32_t *got)
{
    return rvx_file_read(PKG, (File *)file, out, bytes, got);
}

int rv_file_write(rv_extension_handle self, struct rv_file *file, const void *data,
                  uint32_t bytes)
{
    return rvx_file_write(PKG, (File *)file, data, bytes);
}

int rv_file_seek(rv_extension_handle self, struct rv_file *file, uint32_t offset)
{
    return rvx_file_seek(PKG, (File *)file, offset);
}

void rv_file_close(rv_extension_handle self, struct rv_file *file)
{
    rvx_file_close(PKG, (File *)file);
}

int rv_file_delete(rv_extension_handle self, const char *name)
{
    return rvx_file_delete(PKG, name);
}

int rv_folder_list(rv_extension_handle self, const char *name,
                   void (*each)(const char *entry, int is_folder, void *arg), void *arg)
{
    return rvx_folder_list(PKG, name, each, arg);
}

int rv_content_open(rv_extension_handle self, const char *name, struct rv_file **file)
{
    return rvx_content_open(PKG, name, (File **)file);
}

int rv_content_list(rv_extension_handle self, const char *name,
                    void (*each)(const char *entry, int is_folder, void *arg), void *arg)
{
    return rvx_content_list(PKG, name, each, arg);
}

int rv_firmware_open(rv_extension_handle self, struct rv_file **file)
{
    return rvx_firmware_open(PKG, (File **)file);
}

const char *rv_text(rv_extension_handle self, rv_text_id id)
{
    return rvx_text(PKG, id);
}

const char *rv_text_locale(void)
{
    return rvx_text_locale();
}

int rv_language_set(rv_extension_handle self, const char *tag)
{
    return rvx_text_language(PKG, tag);
}

int rv_media_library_reload(rv_extension_handle self)
{
    return rvx_library_reload(PKG);
}

int rv_media_library_reload_offer(rv_extension_handle self, const char *title,
                                  const char *detail, void (*later)(void *arg), void *arg)
{
    return rvx_library_reload_offer(PKG, title, detail, later, arg);
}

/* The record's `file` is the package id. The debugger enumerates only
 * optional extensions; rejected files have their own list. */
static struct rv_debug_info debug = {
    CFW_BUILD_ID,
    &renew_optional_packages,
    offsetof(struct rvx_package, next),
    offsetof(struct rvx_package, owner),
    offsetof(struct rvx_package, id),
    offsetof(struct rvx_package, live),
    offsetof(struct rvx_package, peak),
    offsetof(struct rvx_package, failure),
    0,
};

/* MainHeap is set while Apple boots, after this record is linked. */
const struct rv_debug_info *rv_debug_info(void)
{
    debug.heap = *(void **)ADDR_MainHeap;
    return &debug;
}

/* RenewOS selects optional extensions only at boot. */
int rv_debug_set_enabled(const char *file, int enabled)
{
    (void)file;
    (void)enabled;
    return RV_UNSUPPORTED;
}

int rv_debug_site_argc(uint32_t site)
{
    return rvx_site_argc(site);
}

void (*volatile rvx_trace_probe)(u32 kind, u32 argument);

rv_trace_probe volatile *rv_debug_trace_slot(void)
{
    return &rvx_trace_probe;
}
