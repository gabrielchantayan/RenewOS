/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "rv_panel.h"
#include "ui_shell.h"

int panel_books(struct rv_panel *, int event, int arg);
int panel_podcasts(struct rv_panel *, int event, int arg);
int spoken_jump_delta(const struct rv_panel *panel, int dir);
/* Bookmarks/listening history own the subsequent seek and navigation. */
int spoken_play_from(unsigned id);

/* Caller owns the playback-ordered list, independent of the open shelf. */
uint16_t *book_files(unsigned id, unsigned *count, unsigned *selected);
void book_update(ui_playback_t *playback, int allow_read);
void book_close(void);
/* After player_sync: 1 sought, 0 use native track step, -1 seek unavailable. */
int book_step(int dir);
int panel_book_chapters(struct rv_panel *, int event, int arg);

/* Either Now Playing or the active panel owns the chapter list. Read by global track ID; a
 * negative count means allocation failed. Pass NULL for just the seek time. */
int read_chapters(int id);
uint32_t chapter_row(struct rv_panel *p, unsigned index);
unsigned chapter_number(uint32_t elapsed_ms);
const char *chapter_title(unsigned index);
void release_chapters(void);
