/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "ui_shell.h"
#include <stdint.h>

struct rdb;

/* UI task. The catalog can use these before the RDB is mounted. TrackData
 * owns the records; paths are absolute UTF-8 on the built-in volume. */
void *player_track_data(void);
int player_path(const void *record, char out[258]);

/* The borrowed DB and display snapshot end at close. OSOS playback and
 * its one-shot occurrences live until the list changes or the module unloads. */
void player_open(const struct rdb *db, const struct rdb *spoken);
/* Resolve paths once, then read dates by UI track ID during one synchronous sort. */
typedef uint32_t (*player_date_fn)(unsigned track);
player_date_fn player_dates(void);
void player_close(void);
void player_unload(void);
uint32_t player_track_finished(void *track, uint32_t position, const void *next);
/* Adopt a running or paused native queue without changing it. */
int player_active_modes(unsigned *shuffle, unsigned *repeat);
void player_modes(unsigned shuffle, unsigned repeat);

/* order[first..first+count) contains UI (album-order) track indices. NULL
 * means consecutive indices. selected is relative. No order storage escapes.
 * Returns 1 when OSOS accepted the selected track, not a decoder result. */
int player_start(const uint16_t *order, unsigned first, unsigned count, unsigned selected);
int player_start_spoken(const uint16_t *order, unsigned count, unsigned selected);
int player_start_shuffled(const uint16_t *order, unsigned first, unsigned count,
                          unsigned selected, unsigned repeat);
/* A saved playback order is exact: never reshuffle it or omit missing tracks. */
int player_restore(const uint16_t *order, unsigned count, unsigned selected);

enum player_insert { PLAYER_INSERT, PLAYER_NEXT, PLAYER_LAST, PLAYER_SHUFFLED, PLAYER_REPLACE };

/* Same input order as player_start. Inserting into an empty queue starts it.
 * A queued occurrence disappears on leaving it; an added one stays. */
int player_insert(const uint16_t *order, unsigned first, unsigned count,
                  enum player_insert where, int queue_only);

/* Borrow playback-order rows until the next read or close. Returns 1 on
 * change, 0 if unchanged, -1 on failure. No current row = UINT32_MAX.
 * Actions only accept occurrences from the last successful snapshot. */
int player_queue_read(const uint16_t **rows, unsigned *count, unsigned *current);
/* Save/export needs a full refresh, not the screen's incremental poll. */
int player_queue_capture(const uint16_t **rows, unsigned *count, unsigned *current);
int player_queue_keep(unsigned index); /* only the selected one-shot occurrence */
int player_queue_play(unsigned index);
int player_queue_remove(unsigned index); /* never the current song */

int player_sync(ui_playback_t *playback, ui_status_t *status);
uint32_t player_elapsed_ms(void); /* from the same locked snapshot as player_sync */
int player_track_shared(unsigned id);
void player_step(int delta);
void player_toggle(void);
int player_seek(int seconds_delta); /* 1 when sent to a ready track; asynchronous */
uint32_t player_seek_serial(void);
int player_seek_to(unsigned id, uint32_t position_ms); /* matching ready track only */
int player_volume(int steps); /* 1: native warning stopped an increase */
void player_volume_acknowledge(void); /* explicit confirmation, no level change */
int player_volume_percent(void);
int player_volume_limit(void *volume);
int player_volume_perceptual(void);
int player_volume_toggle_curve(void);
int player_volume_set_zero_limit(int enabled);
void player_volume_settings(uint16_t key);
uint32_t player_volume_output(uint32_t samples, uint32_t frames, uint32_t context,
                              const void *next);
