/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "cfw.h"
#include "osos.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/rv_debug.h"
#include "../../rvx-sdk/rv_library_sorting.h"
#include "../../renewos/hal/renewos/prefs.h"
#include "../../renewos/hal/renewos/volume.h"

/* A normal sleep flush need not read the file back. A subsequent checked
 * commit must still verify that write, even if the value hasn't changed. */
enum value_state { STORED, DIRTY, UNVERIFIED };

struct rvx_value {
    struct rvx_value *next;
    uint16_t key;
    uint8_t state, capacity, type, bytes, data[];
};

static void filename(uint16_t key, char *name)
{
    const char *prefix = ".settings/";
    for (unsigned i = 0; i < 10; i++)
        name[i] = prefix[i];
    name[14] = 0;
    for (unsigned i = 0; i < 4; i++) {
        name[13 - i] = "0123456789abcdef"[key & 15];
        key >>= 4;
    }
}

static struct rvx_value *cached_value(Pkg *p, uint16_t key)
{
    struct rvx_value *v = p->settings;
    while (v && v->key != key)
        v = v->next;
    return v;
}

static void import_shell_order(struct rvx_value *v);

static struct rvx_value *value(Pkg *p, uint16_t key)
{
    if (!key || key == 0xffff)
        return NULL;
    struct rvx_value *v = cached_value(p, key);
    if (v)
        return v;
    char name[15];
    filename(key, name);
    File *f = NULL;
    uint8_t header[2] = {0, 0};
    u32 got;
    int status = rvx_file_open(p, name, 1, &f);
    if (status == NO_MEMORY)
        return NULL; /* Do not cache a missing record on transient heap exhaustion. */
    if (status == OK && !rvx_read_exact(p, f, header, sizeof header))
        header[0] = header[1] = 0;
    unsigned capacity = header[1] < sizeof(int32_t) ? sizeof(int32_t) : header[1];
    v = osos_import_alloc(offsetof(struct rvx_value, data) + capacity);
    if (v) {
        rvx_count_alloc(p, offsetof(struct rvx_value, data) + capacity);
        v->key = key;
        v->capacity = capacity;
        v->type = header[0];
        if (f && header[1] && rvx_file_read(p, f, v->data, header[1], &got) == OK &&
            got == header[1])
            v->bytes = header[1];
        if (status == NOT_FOUND && p->system && key <= RV_SORT_COUNT &&
            cfw_string_equal(p->id, "library-sorting"))
            import_shell_order(v);
        v->next = p->settings;
        p->settings = v;
    }
    if (f)
        rvx_file_close(p, f);
    return v;
}

/* Builds without Library Sorting kept the four choices in shell key 12.
 * The service's first four keys are in the same order, starting at 1. Use
 * the copied blob only for missing keys; don't turn a failed open into an
 * unsolicited write. Edits persist in the service and Reset clears both. */
static void import_shell_order(struct rvx_value *v)
{
    enum { SHELL_SORT_ORDERS = 12 };
    for (Pkg *shell = rvx_packages; shell && shell->system; shell = shell->next) {
        if (!cfw_string_equal(shell->id, "renewos"))
            continue;
        const struct rvx_value *old = value(shell, SHELL_SORT_ORDERS);
        if (!old || old->type != RV_SETTING_TYPE_BLOB ||
            old->bytes != sizeof(struct rv_sort_choices) ||
            old->data[RV_SORT_FLOW] > RV_ALBUM_ADDED ||
            old->data[RV_SORT_ALBUMS] > RV_ALBUM_ADDED ||
            old->data[RV_SORT_BY_ARTIST] > RV_ARTIST_ADDED ||
            old->data[RV_SORT_SONGS] > RV_SONG_ADDED)
            return;
        int32_t choice = old->data[v->key - 1];
        v->type = RV_SETTING_TYPE_INT;
        v->bytes = sizeof choice;
        for (unsigned i = 0; i < sizeof choice; i++)
            v->data[i] = ((const uint8_t *)&choice)[i];
        return;
    }
}

u32 rvx_read_setting(Pkg *p, uint16_t key, void *out, u32 cap)
{
    const struct rvx_value *v = value(p, key);
    if (!v || !out)
        return 0;
    u32 n = cap < v->bytes ? cap : v->bytes;
    for (u32 i = 0; i < n; i++)
        ((uint8_t *)out)[i] = v->data[i];
    return n;
}

int rvx_write_setting(Pkg *p, uint16_t key, uint8_t type, const void *data, u32 n)
{
    if (!key || key == 0xffff || type < 1 || type > 4 || n > 255 || (n && !data))
        return BAD_ARGUMENT;
    struct rvx_value *v = value(p, key);
    if (!v)
        return NO_MEMORY;
    if (n > v->capacity) {
        struct rvx_value *larger =
            osos_import_alloc(offsetof(struct rvx_value, data) + n);
        if (!larger)
            return NO_MEMORY;
        rvx_count_alloc(p, offsetof(struct rvx_value, data) + n);
        larger->key = key;
        larger->capacity = n;
        struct rvx_value **link = &p->settings;
        while (*link != v)
            link = &(*link)->next;
        larger->next = v->next;
        *link = larger;
        rvx_count_free(p, offsetof(struct rvx_value, data) + v->capacity);
        osos_import_free(v);
        v = larger;
    }
    const uint8_t *src = data;
    int same = v->type == type && v->bytes == n;
    for (unsigned i = 0; i < n; i++) {
        same &= v->data[i] == src[i];
        v->data[i] = src[i];
    }
    if (same)
        return OK;
    v->type = type;
    v->bytes = n;
    v->state = DIRTY;
    /* Screens and menus show the new value before the extension hears of it. */
    rvx_setting_updated(p, key);
    const struct rvx_descriptor *d = p->modules[0].desc;
    if (d && d->changed) {
        u32 outer = rvx_enter(p);
        d->changed(key);
        rvx_leave(outer);
    }
    return OK;
}

const struct rvx_setting *rvx_declaration(Pkg *p, uint16_t key)
{
    const struct rvx_descriptor *d = p->modules[0].desc;
    if (d)
        for (unsigned i = 0; i < d->setting_count; i++)
            if (d->settings[i].key == key)
                return d->settings + i;
    return NULL;
}

static int stored_int(const struct rvx_value *v, int32_t *out)
{
    if (!v || (v->type != RV_SETTING_TYPE_INT && v->type != RV_SETTING_TYPE_BOOL) ||
        v->bytes != sizeof *out)
        return 0;
    for (unsigned i = 0; i < sizeof *out; i++)
        ((uint8_t *)out)[i] = v->data[i];
    return 1;
}

int32_t rvx_cached_int(Pkg *p, uint16_t key)
{
    int32_t n = 0;
    u32 irq = cfw_rvx_lock();
    stored_int(cached_value(p, key), &n);
    cfw_rvx_unlock(irq);
    return n;
}

/* A stored int or bool of four bytes, else the declared fallback. */
int32_t rvx_get_int(Pkg *p, uint16_t key)
{
    int32_t n;
    if (stored_int(value(p, key), &n))
        return n;
    const struct rvx_setting *s = rvx_declaration(p, key);
    return s ? s->fallback : 0;
}

/* Clamped to the declared range; a multi-choice keeps the bits its maximum
 * names. Stored as an int whatever the declared type. */
int rvx_set_int(Pkg *p, uint16_t key, int32_t n)
{
    const struct rvx_setting *s = rvx_declaration(p, key);
    if (s && s->screen == RV_SCREEN_KIND_MULTI_CHOICE)
        n = (int32_t)((u32)n & (u32)s->maximum);
    else if (s && n < s->minimum)
        n = s->minimum;
    else if (s && n > s->maximum)
        n = s->maximum;
    return rvx_write_setting(p, key, RV_SETTING_TYPE_INT, &n, sizeof n);
}

static int flush_value(Pkg *p, struct rvx_value *v, int verify)
{
    char name[15];
    filename(v->key, name);
    File *f;
    u32 bytes = 2u + v->bytes;
    const uint8_t *record = (const uint8_t *)v + offsetof(struct rvx_value, type);
    int status;
    if (v->state == DIRTY) {
        rvx_trace(RV_TRACE_FLUSH_BEGIN, bytes);
        status = rvx_file_open(p, name, RV_FILE_WRITE, &f);
        if (status == OK) {
            status = rvx_file_write(p, f, record, bytes);
            rvx_file_close(p, f);
        }
        rvx_trace(RV_TRACE_FLUSH_END, status == OK);
        if (status != OK)
            return status;
        v->state = UNVERIFIED;
    }
    if (!verify)
        return OK;

    uint8_t saved[2 + UINT8_MAX];
    status = rvx_file_open(p, name, RV_FILE_READ, &f);
    if (status != OK) {
        v->state = DIRTY;
        return status;
    }
    int match = rvx_read_exact(p, f, saved, bytes);
    rvx_file_close(p, f);
    for (u32 i = 0; match && i < bytes; ++i)
        match = saved[i] == record[i];
    v->state = match ? STORED : DIRTY;
    return match ? OK : NOT_FOUND;
}

void cfw_rvx_flush(void)
{
    for (Pkg *p = rvx_packages; p; p = p->next)
        for (struct rvx_value *v = p->settings; v; v = v->next)
            if (v->state == DIRTY)
                flush_value(p, v, 0);
}

int rvx_commit(Pkg *p)
{
    for (struct rvx_value *v = p->settings; v; v = v->next)
        if (v->state != STORED) {
            int status = flush_value(p, v, 1);
            if (status != OK)
                return status;
        }
    return OK;
}

/* Do not allocate a value per file or change a FAT directory while walking
 * it. Each new pass skips records the disk refused to delete. */
enum { RESET_BATCH = 64 };
struct reset_records {
    uint16_t keys[RESET_BATCH], keep;
    unsigned count, skip;
};

static void reset_record(const char *name, int folder, void *arg)
{
    struct reset_records *batch = arg;
    if (folder || !name || batch->count == RESET_BATCH)
        return;
    unsigned key = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned c = (unsigned char)name[i];
        if (c >= '0' && c <= '9')
            c -= '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'f')
            c = (c | 32) - 'a' + 10;
        else
            return;
        key = (key << 4) | c;
    }
    if (name[4] || !key || key == RV_SETTING_KEY_ALL || key == batch->keep)
        return;
    if (batch->skip)
        --batch->skip;
    else
        batch->keys[batch->count++] = key;
}

/* App_Reset (0x081081e8) restores the native cap for every nonzero lock
 * state. Its minimum is positive; keep the matching software mute as well.
 * As in the native reset, query the service only on confirmed UI input. */
static RV_ARM int volume_locked(void)
{
    void *service = NATIVE_CALL(ScreenLockService_Get)();
    return volume_lock_state(service) != 0;
}

static void reset_package(Pkg *p)
{
    struct reset_records batch;
    batch.keep = 0;
    if (p->system && cfw_string_equal(p->id, "renewos") && volume_locked()) {
        struct rvx_value *v = value(p, KEY_VOLUME);
        /* Never delete a protected record we couldn't read. A locked
         * positive cap lives in native Preferences alone. */
        if (!v || !v->bytes)
            batch.keep = KEY_VOLUME;
        else if (v->type == RV_SETTING_TYPE_BLOB && v->bytes == 1 &&
                 (v->data[0] & ZERO_LIMIT)) {
            batch.keep = KEY_VOLUME;
            if (v->data[0] != ZERO_LIMIT) {
                v->data[0] = ZERO_LIMIT;
                v->state = DIRTY;
            }
        }
    }

    /* Drop cached and unsaved changes before any reset callbacks can read
     * them. Retain the existing mute record even when the heap is full. */
    struct rvx_value **link = &p->settings;
    while (*link) {
        struct rvx_value *v = *link;
        if (v->key == batch.keep) {
            link = &v->next;
            continue;
        }
        *link = v->next;
        rvx_count_free(p, offsetof(struct rvx_value, data) + v->capacity);
        osos_import_free(v);
    }
    unsigned failed = 0;
    do {
        batch.skip = failed;
        batch.count = 0;
        rvx_folder_list(p, ".settings", reset_record, &batch);
        for (unsigned i = 0; i < batch.count; ++i) {
            char name[15];
            filename(batch.keys[i], name);
            if (rvx_file_delete(p, name) != OK)
                ++failed;
        }
    } while (batch.count == RESET_BATCH);
}

/* Empty every package's settings, started or not, before notifying any. */
void cfw_rvx_reset(void)
{
    for (Pkg *p = rvx_packages; p; p = p->next)
        reset_package(p);
    rvx_menus_settings_reset();
    for (Pkg *p = rvx_packages; p; p = p->next) {
        const struct rvx_descriptor *d = p->state == 2 ? p->modules[0].desc : NULL;
        if (d && d->changed) {
            u32 outer = rvx_enter(p);
            d->changed(RV_SETTING_KEY_ALL);
            rvx_leave(outer);
        }
    }
}
