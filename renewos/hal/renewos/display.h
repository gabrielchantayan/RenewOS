/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "art_worker.h"
#include "ui_shell.h"

#define RENEW_TICK_ANIM_MS 33u
#define RENEW_ART_SETTLE_US 90000u

enum display_change {
    DISPLAY_NONE, DISPLAY_PROGRESS, DISPLAY_SELECTION, DISPLAY_DECK, DISPLAY_BODY,
    DISPLAY_FRAME, DISPLAY_TRACK
};

/* A transport command can also advance the native queue. Compare before
 * publishing either half of the snapshot, even on a volume or seek event. */
static inline enum display_change display_player(ui_shell_t *sh, ui_playback_t next,
                                                  ui_status_t status)
{
    int np = ui_shell_screen(sh) == UI_SCREEN_NOW_PLAYING;
    int track = sh->playback.track_index != next.track_index;
    if (track)
        next.overlay = UI_OVERLAY_NONE;
    enum display_change change = DISPLAY_NONE;
    if (track && np)
        change = DISPLAY_TRACK;
    else if (__builtin_memcmp(&sh->status, &status, sizeof status))
        change = DISPLAY_FRAME;
    else if (np && (next.overlay != sh->playback.overlay ||
                    next.elapsed_sec != sh->playback.elapsed_sec ||
                    (next.overlay == UI_OVERLAY_VOLUME && next.volume_pct != sh->playback.volume_pct)))
        change = DISPLAY_PROGRESS;
    sh->playback = next;
    sh->status = status;
    return change;
}

struct display_motion {
    uint32_t moved_at, frame_at;
    int row, scroll; /* last rasterized, not the last input */
    bool active, pending;
};

static inline void display_painted(struct display_motion *m, const ui_shell_t *sh)
{
    m->row = ui_shell_selected(sh);
    m->scroll = ui_shell_scroll(sh);
}

/* Lead immediately, then sample the latest selection once per timer frame.
 * Zero is a valid clock reading; unsigned subtraction spans a clock wrap. */
static inline bool display_moved(struct display_motion *m, uint32_t now)
{
    bool first = !m->active || now - m->moved_at >= RENEW_ART_SETTLE_US;
    m->active = m->pending = true;
    m->moved_at = now;
    if (first)
        m->frame_at = now - RENEW_TICK_ANIM_MS * 1000u;
    return first;
}

static inline enum display_change display_advance(struct display_motion *m, ui_shell_t *sh,
                                                   uint32_t now)
{
    if (!m->active)
        return DISPLAY_NONE;
    ui_screen_t screen = ui_shell_screen(sh);
    uint32_t elapsed = now - m->frame_at;
    enum display_change change = DISPLAY_NONE;
    /* A repeating timer may already be running for artwork. Don't advance
     * twice back-to-back, but allow a few ms of timer quantization. */
    if (elapsed >= 30000u) {
        if (screen == UI_SCREEN_COVER_FLOW) {
            if (ui_shell_tick(sh, elapsed))
                change = DISPLAY_DECK;
            if (m->pending && m->row != ui_shell_selected(sh))
                change = DISPLAY_BODY; /* include the caption */
        } else if (m->pending) {
            if (screen == UI_SCREEN_NOW_PLAYING)
                change = DISPLAY_PROGRESS;
            else if (screen == UI_SCREEN_PANEL || m->row != ui_shell_selected(sh) ||
                     m->scroll != ui_shell_scroll(sh))
                change = DISPLAY_SELECTION;
        }
        m->frame_at = now;
        m->pending = false;
    }
    if (!m->pending && now - m->moved_at >= RENEW_ART_SETTLE_US &&
        (screen != UI_SCREEN_COVER_FLOW || sh->cf_anim_q8 == ui_shell_selected(sh) * 256))
        m->active = false;
    return change;
}

static inline int display_selection(struct display_motion *m, const ui_shell_t *sh,
                                    ui_fb_t *fb, int *y, int *height)
{
    int scroll = ui_shell_scroll(sh), row = ui_shell_selected(sh);
    /* After a coalesced reversal the newly exposed row might not be the
     * highlight. The one-row memmove path only repaints the highlights. */
    int visible = ui_shell_screen(sh) == UI_SCREEN_ALBUMS ? 4 : 7;
    if ((scroll > m->scroll && row != scroll + visible - 1) ||
        (scroll < m->scroll && row != scroll))
        return 0;
    if (!ui_shell_redraw_selection(sh, fb, m->row, m->scroll, y, height))
        return 0;
    display_painted(m, sh);
    return 1;
}

/* Only the two opening viewports in their independent sort orders. Even
 * when every thumbnail requires a full decode, the centers stay resident. */
static inline void display_prime(const ui_shell_t *sh, struct art_worker *worker)
{
    const ui_library_t *lib = sh->lib;
    for (unsigned i = 0; i < lib->album_count && i < 6; i++) {
        unsigned flow = lib->flow_order ? lib->flow_order[i] : i;
        art_worker_prefetch(worker, flow, i < 2 ? ART_KIND_NP : ART_KIND_THUMB);
        if (i < 4)
            art_worker_prefetch(worker, lib->album_order ? lib->album_order[i] : i, ART_KIND_THUMB);
    }
    unsigned track = sh->playback.track_index;
    if (track < lib->track_count)
        art_worker_prefetch(worker, lib->tracks[track].album_index, ART_KIND_NP);
}

/* Album pointers borrow evictable slots. Rebind before rasterizing any
 * newly visible row or card, including the cache-miss/placeholder case. */
static inline void display_cover(struct art_worker *worker, ui_album_t *album,
                                 unsigned id, bool full, bool enqueue)
{
    const uint16_t *pixels;
    if (enqueue && full)
        art_worker_request_np(worker, id, &pixels);
    else
        pixels = art_worker_lookup_np(worker, id);
    unsigned edge = ART_NP_W;
    if (!pixels) {
        if (enqueue && !full)
            art_worker_request_thumb(worker, id, &pixels);
        else
            pixels = art_worker_lookup_thumb(worker, id);
        edge = pixels ? ART_THUMB_W : 0;
    }
    album->art_pixels = pixels;
    album->art_w = album->art_h = edge;
}

static inline void display_album(struct art_worker *worker, ui_album_t *albums,
                                 unsigned id, bool full, bool enqueue)
{
    display_cover(worker, albums + id, id, full, enqueue);
}

/* Sample only settled rows. Animation frames may reverse before the next
 * art generation, and a filtered list's IDs need not be consecutive. */
static inline int display_direction(struct art_worker *worker, ui_screen_t view, int row)
{
    if (worker->browse_view != view)
        worker->browse_direction = 1;
    else if (row != worker->browse_row)
        worker->browse_direction = row > worker->browse_row ? 1 : -1;
    worker->browse_view = view;
    worker->browse_row = row;
    return worker->browse_direction;
}

static inline void display_art(const ui_shell_t *sh, struct art_worker *worker,
                               ui_album_t *albums, bool enqueue)
{
    const ui_library_t *lib = sh->lib;
    if (!worker || !albums || (!lib->album_count && ui_shell_screen(sh) != UI_SCREEN_NOW_PLAYING))
        return;
    int selected = ui_shell_selected(sh);
    switch (ui_shell_screen(sh)) {
    case UI_SCREEN_NOW_PLAYING: {
        unsigned track = sh->playback.track_index;
        if (track < lib->track_count) {
            unsigned id = lib->tracks[track].album_index;
            if (id < lib->album_count)
                display_album(worker, albums, id, true, enqueue);
        } else if (track < lib->total_tracks) {
            /* Episodes in the same show can carry different embedded art. */
            unsigned key = lib->album_count + track - lib->track_count;
            display_cover(worker, albums + lib->tracks[track].album_index, key, true, enqueue);
        }
        break;
    }
    case UI_SCREEN_ALBUMS: {
        int first = ui_shell_scroll(sh);
        int id = ui_visible_album(sh, selected);
        if (id >= 0)
            display_album(worker, albums, id, false, enqueue);
        for (int row = first; row < first + 4; ++row) {
            if (row == selected) continue;
            id = ui_visible_album(sh, row);
            if (id >= 0)
                display_album(worker, albums, id, false, enqueue);
        }
        if (enqueue) {
            int dir = display_direction(worker, UI_SCREEN_ALBUMS, selected);
            int edge = dir > 0 ? first + 3 : first;
            for (int d = 1; d <= 4; ++d) {
                id = ui_visible_album(sh, edge + dir * d);
                if (id >= 0)
                    art_worker_prefetch(worker, id, ART_KIND_THUMB);
            }
        }
        break;
    }
    case UI_SCREEN_COVER_FLOW: {
        /* Match render_deck's rounded center and five exposed cards per wing. */
        int center = (sh->cf_anim_q8 + 128) / 256;
        if (center < 0) center = 0;
        if (center >= lib->album_count) center = lib->album_count - 1;
        int dir = enqueue ? display_direction(worker, UI_SCREEN_COVER_FLOW, center) : 1;
        display_album(worker, albums, ui_visible_album(sh, center), true, enqueue);
        for (int d = 1; d <= 5; ++d) {
            unsigned ahead = center + dir * d, behind = center - dir * d;
            if (ahead < lib->album_count)
                display_album(worker, albums, ui_visible_album(sh, ahead), false, enqueue);
            if (behind < lib->album_count)
                display_album(worker, albums, ui_visible_album(sh, behind), false, enqueue);
        }
        if (enqueue) {
            /* Upgrade the next center and stage two slides beyond the edge.
             * All three yield to visible art, even on a long source scan. */
            unsigned next = center + dir;
            if (next < lib->album_count)
                art_worker_prefetch(worker, ui_visible_album(sh, next), ART_KIND_NP);
            for (int d = 6; d <= 7; ++d) {
                unsigned id = center + dir * d;
                if (id < lib->album_count)
                    art_worker_prefetch(worker, ui_visible_album(sh, id), ART_KIND_THUMB);
            }
        }
        break;
    }
    default:
        break;
    }
}
