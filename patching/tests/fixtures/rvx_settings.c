/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exercise the resident reset hook and the actual RVX cache over an in-memory
 * settings directory. Only native firmware calls and physical I/O are replaced. */
#define _Static_assert(...)
#include "osos.h"
#include "rvx/internal.h"
#include "../../../rvx-sdk/rv_api.h"
#include "../../../renewos/hal/renewos/volume.h"
#undef _Static_assert
#undef RV_ARM
#define RV_ARM
#define CFW_PATCH_H
#define PATCH_ARM

static int locked, oom, native, stored, usb, menu_resets, callbacks, flushed;
static void *allocate(unsigned bytes) { return oom ? NULL : calloc(1, bytes); }
#define osos_import_alloc allocate
#define osos_import_free free
#define volume_lock_state(service) (*(int *)(service))
#undef NATIVE_CALL
#define NATIVE_CALL(name) name
void *ScreenLockService_Get(void) { return &locked; }
#include "../../../payload/rvx/values.c"

static void reset_native(void *model) { assert(model == &native); native = 0; }
static void flush_native(void *prefs) { assert(prefs == &native && !native); ++flushed; }
#define osos_reset_all_settings reset_native
#define osos_preferences_flush flush_native
#include "../../../payload/settings.c"

static Pkg shell, inactive;
Pkg *rvx_packages = &shell;
u32 cfw_rvx_running;
void (*volatile rvx_trace_probe)(u32, u32);

void cfw_store_clear(void) { stored = 0; }
void cfw_store_flush(void) { assert(!stored); ++flushed; }
void cfw_usb_mode_load(void) { usb = stored; }
void rvx_menus_settings_reset(void) { ++menu_resets; }
void rvx_setting_updated(Pkg *p, uint16_t key) { assert(p && key); }
void rvx_count_alloc(Pkg *p, u32 bytes) { p->live += bytes; }
void rvx_count_free(Pkg *p, u32 bytes) { assert(p->live >= bytes); p->live -= bytes; }

struct rvx_file {
    unsigned size, pos;
    uint8_t data[2 + UINT8_MAX];
};
static File records[2][2 * RESET_BATCH + 3];
static unsigned writes, visiting, fail_open, fail_write, corrupt_write;

static File *record(Pkg *p, const char *name)
{
    unsigned key;
    assert(strlen(name) == 14 && sscanf(name, ".settings/%04x", &key) == 1);
    assert(key && key < sizeof records[0] / sizeof records[0][0]);
    return &records[p == &inactive][key];
}

int rvx_file_open(Pkg *p, const char *name, int mode, File **f)
{
    if (fail_open) return NO_MEMORY;
    File *file = record(p, name);
    if (!file->size && mode == RV_FILE_READ) return NOT_FOUND;
    file->pos = 0;
    *f = file;
    return OK;
}

int rvx_file_read(Pkg *p, File *f, void *out, u32 size, u32 *got)
{
    assert(p && f->pos <= f->size);
    *got = size < f->size - f->pos ? size : f->size - f->pos;
    memcpy(out, f->data + f->pos, *got);
    f->pos += *got;
    return OK;
}

int rvx_read_exact(Pkg *p, File *f, void *out, u32 size)
{
    u32 got;
    return rvx_file_read(p, f, out, size, &got) == OK && got == size;
}

int rvx_file_write(Pkg *p, File *f, const void *data, u32 size)
{
    assert(p && size <= sizeof f->data && !f->pos);
    ++writes;
    if (fail_write) return NOT_FOUND;
    memcpy(f->data, data, size);
    if (size > f->size) f->size = size;
    if (corrupt_write) f->data[size - 1] ^= 0x80;
    return OK;
}

void rvx_file_close(Pkg *p, File *f) { assert(p && f); }

int rvx_file_delete(Pkg *p, const char *name)
{
    assert(!visiting);
    File *f = record(p, name);
    assert(f->size);
    f->size = 0;
    return OK;
}

int rvx_folder_list(Pkg *p, const char *name, ListFn each, void *arg)
{
    assert(!strcmp(name, ".settings") && !visiting);
    visiting = 1;
    each("0000", 0, arg);
    each("ffff", 0, arg);
    each("1234", 1, arg);
    each("1234.bak", 0, arg);
    each("no", 0, arg);
    for (unsigned key = 1; key < sizeof records[0] / sizeof records[0][0]; ++key) {
        if (!records[p == &inactive][key].size) continue;
        char entry[5];
        snprintf(entry, sizeof entry, "%04X", key);
        each(entry, 0, arg);
    }
    visiting = 0;
    return OK;
}

static unsigned live_limit;
static void changed(uint16_t key)
{
    if (key != RV_SETTING_KEY_ALL) return;
    assert(cfw_rvx_running == shell.owner && !native && !stored && !usb);
    assert(!records[1][KEY_VOLUME].size && !records[0][KEY_STYLE].size);
    uint8_t flags = 0;
    rvx_read_setting(&shell, KEY_VOLUME, &flags, 1);
    live_limit = flags;
    ++callbacks;
}

static void reboot(Pkg *p)
{
    while (p->settings) {
        struct rvx_value *v = p->settings;
        p->settings = v->next;
        rvx_count_free(p, offsetof(struct rvx_value, data) + v->capacity);
        free(v);
    }
    assert(!p->live);
}

static void check_commit(void)
{
    uint8_t blob[UINT8_MAX] = {0x42};
    blob[UINT8_MAX - 1] = 0x5a;
    assert(rvx_write_setting(&shell, KEY_STYLE, RV_SETTING_TYPE_BLOB, blob, sizeof blob) == OK);
    fail_write = 1;
    assert(rvx_commit(&shell) == NOT_FOUND);
    fail_write = 0;
    corrupt_write = 1;
    cfw_rvx_flush();
    assert(rvx_commit(&shell) == NOT_FOUND); /* the last byte was not saved */
    corrupt_write = 0;
    cfw_rvx_flush();
    fail_open = 1;
    assert(rvx_commit(&shell) == NO_MEMORY);
    fail_open = 0;
    records[0][KEY_STYLE].size = 0;
    assert(rvx_commit(&shell) == OK);
    unsigned before = writes;
    assert(rvx_commit(&shell) == OK && writes == before);
    reboot(&shell);
    fail_open = 1;
    uint8_t out[sizeof blob];
    assert(!rvx_read_setting(&shell, KEY_STYLE, out, sizeof out));
    fail_open = 0;
    assert(rvx_read_setting(&shell, KEY_STYLE, out, sizeof out) == sizeof out);
    assert(!memcmp(blob, out, sizeof blob));
}

static void check_sort_upgrade(void)
{
    static struct rvx_module module;
    Pkg *sort = &inactive;
    sort->modules = &module;
    sort->state = 2;
    sort->system = 1;
    strcpy(sort->id, "library-sorting");
    enum { OLD_SORT = 12 };
    struct rv_sort_choices orders = {{RV_FLOW_NAME, RV_ALBUM_NEWEST,
                                      RV_ARTIST_ADDED, RV_SONG_ARTIST}};
    assert(rvx_set_int(sort, RV_SORT_ALBUMS + 1, RV_ALBUM_NAME) == OK);
    assert(rvx_write_setting(&shell, OLD_SORT, RV_SETTING_TYPE_BLOB, &orders, sizeof orders) == OK);
    cfw_rvx_flush();
    reboot(sort);
    reboot(&shell);
    unsigned before = writes;
    assert(rvx_get_int(sort, RV_SORT_FLOW + 1) == RV_FLOW_NAME);
    assert(rvx_get_int(sort, RV_SORT_ALBUMS + 1) == RV_ALBUM_NAME);
    assert(rvx_get_int(sort, RV_SORT_BY_ARTIST + 1) == RV_ARTIST_ADDED);
    assert(rvx_get_int(sort, RV_SORT_SONGS + 1) == RV_SONG_ARTIST);
    cfw_rvx_flush();
    assert(writes == before);
    assert(rvx_set_int(sort, RV_SORT_SONGS + 1, RV_SONG_YEAR) == OK);
    cfw_rvx_flush();
    reboot(sort);
    assert(rvx_get_int(sort, RV_SORT_SONGS + 1) == RV_SONG_YEAR);
    assert(!memcmp(records[0][OLD_SORT].data + 2, &orders, sizeof orders));

    cfw_rvx_reset();
    reboot(sort);
    reboot(&shell);
    assert(!rvx_get_int(sort, RV_SORT_FLOW + 1) && !rvx_get_int(sort, RV_SORT_SONGS + 1));
    reboot(sort);
    reboot(&shell);
}

int main(void)
{
    static const struct rvx_descriptor desc = {.changed = changed};
    static struct rvx_module module = {.desc = &desc};
    strcpy(shell.id, "renewos");
    shell.owner = 77;
    shell.system = 1;
    shell.modules = &module;
    shell.state = 2;
    shell.next = &inactive;
    strcpy(inactive.id, "other");
    inactive.modules = &module;
    native_preferences = &native;
    check_commit();

    /* More than two directory batches, including matching keys in an
     * unstarted package, must clear even when no new values can be cached. */
    for (unsigned i = 1; i < sizeof records[1] / sizeof records[1][0]; ++i)
        records[1][i].size = 3;
    uint8_t flags = ZERO_LIMIT | PERCEPTUAL;
    assert(rvx_write_setting(&shell, KEY_VOLUME, RV_SETTING_TYPE_BLOB, &flags, 1) == OK);
    assert(rvx_set_int(&shell, KEY_ARMENIAN_BASE, 0x6067) == OK);
    native = stored = usb = locked = oom = 1;
    cfw_settings_reset(&native);
    assert(menu_resets == 1 && callbacks == 1 && flushed == 2 && !cfw_rvx_running);
    assert(live_limit == ZERO_LIMIT);
    assert(!records[0][KEY_ARMENIAN_BASE].size);
    for (unsigned i = 1; i < sizeof records[1] / sizeof records[1][0]; ++i)
        assert(!records[1][i].size);
    reboot(&shell);
    /* An unreadable locked record must never be erased. */
    cfw_settings_reset(&native);
    oom = 0;
    assert(rvx_read_setting(&shell, KEY_VOLUME, &flags, 1) == 1 && flags == ZERO_LIMIT);
    locked = 0;
    cfw_settings_reset(&native);
    reboot(&shell);
    assert(!live_limit && !rvx_read_setting(&shell, KEY_VOLUME, &flags, 1));
    flags = PERCEPTUAL;
    assert(rvx_write_setting(&shell, KEY_VOLUME, RV_SETTING_TYPE_BLOB, &flags, 1) == OK);
    cfw_rvx_flush();
    reboot(&shell);
    locked = 1;
    cfw_settings_reset(&native); /* a positive native cap is not a software mute */
    assert(!live_limit && !records[0][KEY_VOLUME].size);
    reboot(&shell);
    check_sort_upgrade();
}
