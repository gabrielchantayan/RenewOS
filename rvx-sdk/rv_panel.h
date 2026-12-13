/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef RV_PANEL_H
#define RV_PANEL_H
#include <stdint.h>

/* Synchronous, on the UI task. The presenter owns selection, scrolling and
 * pixels. Each provider owns its specific state until BACK returns CLOSE or
 * DISPOSE (screen teardown). Refill count/flags on every state change. */
enum rv_panel_event {
    RV_PANEL_OPEN,    /* arg: provider-specific root ID */
    RV_PANEL_ROW,     /* arg: zero-based row; fill label/value for immediate draw */
    RV_PANEL_SELECT,  /* arg: selected row */
    RV_PANEL_BACK,    /* Menu: pop one level, or return CLOSE at root */
    RV_PANEL_WHEEL,   /* arg: signed steps, only when ADJUST is set */
    RV_PANEL_HOLD,    /* long Center on selected row */
    RV_PANEL_PLAY,    /* Play on selected row */
    RV_PANEL_DISPOSE  /* release without committing any incomplete edit */
};
enum rv_panel_result { RV_PANEL_OK, RV_PANEL_CLOSE, RV_PANEL_UNAVAILABLE };
enum rv_panel_flags {
    RV_PANEL_ADJUST = 1, /* wheel edits the field, not selection */
    RV_PANEL_TEXT = 2,   /* labels are paragraphs; wrap and scroll as text */
    RV_PANEL_READONLY = 4, /* information page: no selection pill */
    RV_PANEL_DEVICE = 8 /* Device menu: show the matching system symbols */
};
struct rv_panel {
    int32_t count, selected, flags;
    const char *label, *value; /* valid through next provider call; value optional */
    int32_t meter; /* -1: none, else 0..100; below selected row */
};
typedef int (*rv_panel_fn)(struct rv_panel *, int event, int arg);
#endif
