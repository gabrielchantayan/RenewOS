/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "rv_api.h"
#include "ui_shell.h"
#include "renew_db.h"

/* Borrowed on the UI task only, until the shell closes. Track IDs here are
 * always album-order indices. Do not hold a native record or a queue row. */
extern rv_extension_handle g_self;
const struct rdb *music_db(void);
const struct rdb *spoken_db(void);
unsigned music_count(void);
unsigned media_count(void);
void spoken_rate(unsigned quarters);
int panel_speed(struct rv_panel *, int event, int arg);
const ui_shell_t *music_shell(void);
const struct rdb_track *music_track(unsigned id);
const char *music_path(unsigned id);

/* Defer navigation until the panel callback has returned CLOSE. */
void music_show_album(unsigned album);
void music_show_artist(unsigned artist);
void music_show_player(void);

int panel_song(struct rv_panel *, int event, int arg);
int panel_health(struct rv_panel *, int event, int arg);
int panel_letters(struct rv_panel *, int event, int arg);
int song_tick(struct rv_panel *p);
int letter_selection(void);
const char *music_state(void);
const struct catalog_art_cache *music_art(void);
int panel_search(struct rv_panel *, int event, int arg);
int panel_folders(struct rv_panel *, int event, int arg);
int panel_listening(struct rv_panel *, int event, int arg);
int panel_sets(struct rv_panel *, int event, int arg);
int panel_words(struct rv_panel *, int event, int arg);
int panel_chapters(struct rv_panel *, int event, int arg);
int panel_sleep(struct rv_panel *, int event, int arg);
int panel_audio(struct rv_panel *, int event, int arg);

void listening_open(void);
void listening_update(void);
void listening_close(void);
int listening_is_favorite(unsigned id);
int listening_favorite(unsigned id);
int listening_bookmark(unsigned id, unsigned seconds);
int words_tick(struct rv_panel *p);
void audio_open(void);
void audio_update(void);
void audio_close(void);
uint32_t audio_upcoming(uint32_t engine, uint32_t path, uint32_t out_id, uint32_t params,
                        const void *next);
uint32_t audio_output(uint32_t samples, uint32_t frames, uint32_t context, const void *next);
