/* SPDX-License-Identifier: GPL-3.0-only */
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "osos_veneers.h"
#include "player.h"
#include "ui_locale.h"
#include "volume.h"

/* OSOS 2.0.5. The Settings dispatcher at 0x0821e634 uses the warning
 * policy, not the regional ceiling, to decide whether to show the EU menu. */
extern int Platform_UsesVolumeWarningPolicy(void);

enum page { REGION, ENABLE_EU, UNLOCK, LIMIT, REMOVE_LOCK, NEW_CODE, CONFIRM_CODE,
            PLAYBACK, WARNING };
enum { UNLOCKED, LOCKED, CODE_READY };
static struct {
    void *service; /* borrowed, as in 0x08204d40 / 0x08204db0 */
    enum page page;
    int regional, eu, row, locked;
    int warning_only;
    int ceiling, saved, limit;
    int digit;
    char input[5], verified[5], proposed[5];
    const char *error;
    char value[12];
} edit;

/* Keep the native one-second incorrect-combination delay (0x082049d8)
 * across Menu and reopening the panel. */
static int delayed;
static uint32_t failed_at;

static RV_ARM int volume_state(void)
{
    return volume_lock_state(edit.service);
}

static RV_ARM int ceiling(void *volume)
{
    typedef uint32_t (*getter)(void *);
    return (int)RV_METHOD(volume, Volume_ceiling_method, getter)(volume);
}

static RV_ARM void apply_limit(void *volume)
{
    /* App's setter calls Volume +0x84 (minimum, persist, clamp output),
     * then publishes both limit properties. Notify playback at the clamped
     * level; never raise the listening volume to preview a proposed cap. */
    typedef void (*setter)(void *, uint32_t);
    ((setter)0x08106bdc)(App, edit.limit ? edit.limit : edit.ceiling / 10);
    Volume_Apply(volume, RV_FIELD(volume, Volume_current, uint32_t), 1);
}

/* The lock service has separate NativeStrings for screen and volume input.
 * Only write the latter (+0xa4, 0x08275ba0). Never read the stored code.
 * Verify-only is essential: native digit submission normally *deletes* the
 * lock as soon as the last matching digit is entered (0x08276384). */
static struct NativeString *volume_input(void)
{
    return (struct NativeString *)((uint8_t *)edit.service + 0xa4);
}

static RV_ARM int check_code(const char *digits, int verify_only)
{
    typedef int (*check)(void *, int);
    struct NativeString *input = volume_input();
    osos_veneer_NativeString_AssignUtf8(input, digits);
    int ok = !strcmp(NativeString_GetUtf8(input), digits) &&
             ((check)0x08276648)(edit.service, verify_only) == UNLOCKED;
    osos_veneer_NativeString_AssignUtf8(input, "0000");
    return ok;
}

static RV_ARM int stage_code(void)
{
    /* Replay a confirmed entry through the same service transitions as
     * 0x0820499c / 0x082049d8. CODE_READY stages the code for persistence
     * after the limit has been applied. */
    typedef void (*begin)(void *);
    typedef int (*advance)(void *);
    struct NativeString *input = volume_input();
    osos_veneer_NativeString_AssignUtf8(input, edit.proposed);
    if (strcmp(NativeString_GetUtf8(input), edit.proposed)) return 0;
    ((begin)0x08276074)(edit.service);
    int state = UNLOCKED;
    for (int i = 0; i < 4; ++i)
        state = ((advance)0x08276384)(edit.service);
    return state == CODE_READY;
}

static RV_ARM int lock_limit(void)
{
    /* Persist the service's code and the current cap via 0x08276140. */
    typedef int (*set_state)(void *, int);
    return ((set_state)0x082760c4)(edit.service, LOCKED) == LOCKED;
}

static void *browser(void)
{
    return RV_FIELD(App, App_browser, void *);
}

static void enter_code(enum page page)
{
    edit.page = page;
    edit.digit = 0;
    edit.error = NULL;
    memcpy(edit.input, "0000", sizeof edit.input);
}

static int finish(struct rv_panel *p)
{
    int regional = edit.regional, row = edit.row;
    void *service = edit.service;
    memset(&edit, 0, sizeof edit);
    if (!regional) return RV_PANEL_CLOSE;
    edit.service = service;
    edit.regional = regional;
    edit.eu = Settings_GetEUVolumeLimit(browser());
    edit.page = REGION;
    *p = (struct rv_panel){.count = 2, .selected = row, .meter = -1};
    return RV_PANEL_OK;
}

static int save(struct rv_panel *p, int lock)
{
    void *volume = Volume_Get();
    /* Recheck at commit, including when replacing an existing combination.
     * No disk or preference writes during wheel, entry, Back or Dispose. */
    if (volume_state() != edit.locked || ceiling(volume) != edit.ceiling ||
        (edit.locked && !check_code(edit.verified, 0)))
        return RV_PANEL_UNAVAILABLE;
    if (!player_volume_set_zero_limit(!edit.limit)) {
        if (edit.locked) lock_limit();
        return RV_PANEL_UNAVAILABLE;
    }
    if (lock && !stage_code()) {
        /* The unlock leaves the old combination in the service. Restore
         * its protection if the replacement couldn't be staged. */
        player_volume_set_zero_limit(!edit.saved);
        if (edit.locked) lock_limit();
        return RV_PANEL_UNAVAILABLE;
    }
    if (edit.limit != edit.saved) apply_limit(volume);
    if (lock && !lock_limit()) return RV_PANEL_UNAVAILABLE;
    return finish(p);
}

static void start_limit(void)
{
    void *volume = Volume_Get();
    edit.ceiling = ceiling(volume);
    edit.saved = rv_clamp(player_volume_limit(volume), 0, edit.ceiling);
    edit.limit = edit.saved;
    edit.page = LIMIT;
}

static int choose(struct rv_panel *p, int row)
{
    edit.row = row;
    if (row && !edit.eu) {
        edit.page = ENABLE_EU;
    } else {
        int state = volume_state();
        if (state != UNLOCKED && state != LOCKED) return RV_PANEL_UNAVAILABLE;
        edit.locked = state;
        if (state == LOCKED) {
            enter_code(UNLOCK);
        } else if (row) {
            Settings_SetEUVolumeLimit(browser(), 0);
            return finish(p);
        } else {
            start_limit();
        }
    }
    return RV_PANEL_OK;
}

static int accept_digit(struct rv_panel *p)
{
    if (edit.digit < 3) {
        ++edit.digit;
    } else if (edit.page == UNLOCK) {
        uint32_t now = Clock_GetMicroseconds();
        if (delayed && now - failed_at < 1000000u) return RV_PANEL_OK;
        delayed = 0;
        if (volume_state() != LOCKED) return RV_PANEL_UNAVAILABLE;
        if (!check_code(edit.input, 1)) {
            delayed = 1;
            failed_at = now;
            enter_code(UNLOCK);
            edit.error = "Incorrect combination";
        } else if (edit.row) {
            /* Turning the EU ceiling off must not defeat a lower locked cap. */
            Settings_SetEUVolumeLimit(browser(), 0);
            return finish(p);
        } else {
            memcpy(edit.verified, edit.input, sizeof edit.verified);
            start_limit();
        }
    } else if (edit.page == NEW_CODE) {
        memcpy(edit.proposed, edit.input, sizeof edit.proposed);
        enter_code(CONFIRM_CODE);
    } else if (memcmp(edit.input, edit.proposed, sizeof edit.input)) {
        enter_code(NEW_CODE);
        edit.error = "Combinations do not match";
    } else {
        return save(p, 1);
    }
    return RV_PANEL_OK;
}

static void row_text(struct rv_panel *p, int row)
{
    switch (edit.page) {
    case REGION:
        p->label = ui_tr(row ? "EU Volume Limit" : "Set Volume Limit");
        if (row) p->value = ui_tr(edit.eu ? "On" : "Off");
        break;
    case WARNING:
        p->label = ui_tr(row ? "Allow high volume" : "Cancel");
        if (!row) p->value = ui_tr("Hearing damage risk");
        break;
    case ENABLE_EU:
        p->label = ui_tr(row ? "Enable EU Volume Limit" : "Cancel");
        break;
    case REMOVE_LOCK:
        p->label = ui_tr(row ? "Save and Unlock" : "Cancel");
        break;
    case PLAYBACK:
    case LIMIT:
        p->label = ui_tr(edit.page == PLAYBACK ? "Volume" : row ? "Saved Limit" : "Volume Limit");
        rv_format(edit.value, sizeof edit.value, "%d%%",
                  row ? volume_percent(edit.saved, edit.ceiling) : (int)p->meter);
        p->value = edit.value;
        break;
    default:
        if (!row) {
            p->label = ui_tr(edit.page == UNLOCK ? "Enter Combination" :
                             edit.page == NEW_CODE ? "New Combination" : "Confirm Combination");
            for (int i = 0; i < 4; ++i) {
                edit.value[2 * i] = i < edit.digit ? '*' : i == edit.digit ? edit.input[i] : '-';
                edit.value[2 * i + 1] = ' ';
            }
            edit.value[7] = 0;
            p->value = edit.value;
        } else {
            p->label = ui_tr(edit.error);
        }
        break;
    }
}

static void present(struct rv_panel *p)
{
    if (edit.page == REGION) return;
    *p = (struct rv_panel){.meter = -1, .flags = RV_PANEL_ADJUST};
    switch (edit.page) {
    case PLAYBACK:
        p->count = 1;
        p->meter = player_volume_percent();
        break;
    case LIMIT:
        p->count = 2;
        p->meter = volume_percent(edit.limit, edit.ceiling);
        break;
    case WARNING:
    case ENABLE_EU:
    case REMOVE_LOCK:
        p->flags = 0;
        p->count = 2;
        break;
    default:
        p->count = edit.error ? 2 : 1;
        break;
    }
}

int panel_volume(struct rv_panel *p, int event, int arg)
{
    int result = RV_PANEL_OK;
    switch (event) {
    case RV_PANEL_OPEN:
        memset(&edit, 0, sizeof edit);
        if (arg) {
            edit.warning_only = arg == 2;
            edit.page = edit.warning_only ? WARNING : PLAYBACK;
            break;
        }
        edit.service = ScreenLockService_Get();
        if (!edit.service) return RV_PANEL_UNAVAILABLE;
        edit.regional = Platform_UsesVolumeWarningPolicy();
        if (edit.regional) return finish(p);
        result = choose(p, 0);
        break;
    case RV_PANEL_DISPOSE:
        memset(&edit, 0, sizeof edit);
        return RV_PANEL_CLOSE;
    case RV_PANEL_ROW:
        row_text(p, arg);
        return RV_PANEL_OK;
    case RV_PANEL_WHEEL:
        if (edit.page == PLAYBACK) {
            if (player_volume(arg)) edit.page = WARNING;
        } else if (edit.page == LIMIT) {
            edit.limit = volume_limit_step(edit.limit, arg, edit.ceiling);
        } else {
            char *digit = &edit.input[edit.digit];
            *digit = '0' + (*digit - '0' + arg % 10 + 10) % 10;
        }
        break;
    case RV_PANEL_PLAY:
        if (edit.page == LIMIT && edit.limit < edit.ceiling) enter_code(NEW_CODE);
        break;
    case RV_PANEL_SELECT:
        switch (edit.page) {
        case PLAYBACK: return finish(p);
        case WARNING:
            if (arg == 1) player_volume_acknowledge();
            if (edit.warning_only) return finish(p);
            edit.page = PLAYBACK;
            break;
        case REGION: result = choose(p, arg); break;
        case ENABLE_EU:
            if (arg == 1) Settings_SetEUVolumeLimit(browser(), 1);
            return finish(p);
        case LIMIT:
            if (!edit.locked) return save(p, 0);
            edit.page = REMOVE_LOCK;
            break;
        case REMOVE_LOCK:
            if (arg == 1) return save(p, 0);
            edit.page = LIMIT;
            break;
        default: result = accept_digit(p); break;
        }
        break;
    case RV_PANEL_BACK:
        if (edit.page == REGION) return RV_PANEL_CLOSE;
        if (edit.page == WARNING && !edit.warning_only) edit.page = PLAYBACK;
        else if (edit.page == REMOVE_LOCK) edit.page = LIMIT;
        else if (edit.page == NEW_CODE || edit.page == CONFIRM_CODE || edit.page == UNLOCK) {
            if (edit.digit) --edit.digit;
            else if (edit.page == UNLOCK) return finish(p);
            else {
                memset(edit.proposed, 0, sizeof edit.proposed);
                if (edit.page == CONFIRM_CODE) enter_code(NEW_CODE);
                else edit.page = LIMIT;
            }
        } else return finish(p);
        break;
    }
    if (result == RV_PANEL_OK) present(p);
    return result;
}
