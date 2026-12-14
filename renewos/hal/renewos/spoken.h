/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "rv_panel.h"

int panel_books(struct rv_panel *, int event, int arg);
int panel_podcasts(struct rv_panel *, int event, int arg);
int spoken_jump_delta(const struct rv_panel *panel, int dir);
/* Bookmarks/listening history own the subsequent seek and navigation. */
int spoken_play_from(unsigned id);

/* The active panel owns one chapter list. Read by global track ID; a
 * negative count means allocation failed. Pass NULL for just the seek time. */
int read_chapters(int id);
uint32_t chapter_row(struct rv_panel *p, unsigned index);
void release_chapters(void);
