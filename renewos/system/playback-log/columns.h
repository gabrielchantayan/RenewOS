/* SPDX-License-Identifier: GPL-3.0-only */

/* The detailed report's columns: which ones, in what order, its header and its file
 * name. Pure functions, shared with the tests. */

#ifndef PLAYBACK_LOG_COLUMNS_H
#define PLAYBACK_LOG_COLUMNS_H
#include <stdint.h>

/* Table order: the report with every column in this order is playback-v3.tsv. */
enum playback_log_column {
    PLAYBACK_LOG_COLUMN_VERSION,
    PLAYBACK_LOG_COLUMN_SESSION,
    PLAYBACK_LOG_COLUMN_END_UTC,
    PLAYBACK_LOG_COLUMN_UTC_OFFSET,
    PLAYBACK_LOG_COLUMN_START_LOCAL,
    PLAYBACK_LOG_COLUMN_END_LOCAL,
    PLAYBACK_LOG_COLUMN_LISTENED_MS,
    PLAYBACK_LOG_COLUMN_LENGTH_MS,
    PLAYBACK_LOG_COLUMN_PERCENT,
    PLAYBACK_LOG_COLUMN_ENDED,
    PLAYBACK_LOG_COLUMN_APPLE,
    PLAYBACK_LOG_COLUMN_ARTIST,
    PLAYBACK_LOG_COLUMN_ALBUM_ARTIST,
    PLAYBACK_LOG_COLUMN_ALBUM,
    PLAYBACK_LOG_COLUMN_TITLE,
    PLAYBACK_LOG_COLUMN_TRACK,
    PLAYBACK_LOG_COLUMN_DISC,
    PLAYBACK_LOG_COLUMN_YEAR,
    PLAYBACK_LOG_COLUMN_GENRE,
    PLAYBACK_LOG_COLUMN_COMPOSER,
    PLAYBACK_LOG_COLUMN_BITRATE,
    PLAYBACK_LOG_COLUMN_SAMPLE_RATE,
    PLAYBACK_LOG_COLUMN_RATING,
    PLAYBACK_LOG_COLUMN_PLAY_COUNT,
    PLAYBACK_LOG_COLUMN_SKIP_COUNT,
    PLAYBACK_LOG_COLUMN_SHUFFLE,
    PLAYBACK_LOG_COLUMN_REPEAT,
    PLAYBACK_LOG_COLUMN_QUEUE_POS,
    PLAYBACK_LOG_COLUMN_QUEUE_LEN,
    PLAYBACK_LOG_COLUMN_PERSISTENT_ID,
    PLAYBACK_LOG_COLUMN_START_UTC,
    PLAYBACK_LOG_COLUMN_POSITION_MS,
    PLAYBACK_LOG_COLUMN_COUNT,
};

enum {
    PLAYBACK_LOG_SCROBBLER = 1,
    PLAYBACK_LOG_DETAILED = 2,
    PLAYBACK_LOG_HEADER_MAX = 512,
    PLAYBACK_LOG_NAME_MAX = 32,
};

/* The header names, in table order. */
extern const char *const playback_log_column_names[PLAYBACK_LOG_COLUMN_COUNT];
/* The Columns screen: label n names column playback_log_column_at[n]. */
extern const rv_text_id playback_log_column_labels[PLAYBACK_LOG_COLUMN_COUNT];
extern const uint8_t playback_log_column_at[PLAYBACK_LOG_COLUMN_COUNT];

/* The columns the report writes, in order. */
struct playback_log_layout {
    uint8_t count;
    uint8_t columns[PLAYBACK_LOG_COLUMN_COUNT];
};

/* Every column in table order. */
void playback_log_order_default(uint8_t order[PLAYBACK_LOG_COLUMN_COUNT]);
/* 1 when `size` bytes at `order` name each column once. */
int playback_log_order_valid(const uint8_t *order, uint32_t size);
/* The Columns setting (bit n for label n) as a mask of columns (bit c for column c). */
uint32_t playback_log_mask_from_setting(uint32_t setting);
/* A mask of columns as the Columns setting. */
uint32_t playback_log_setting_from_mask(uint32_t mask);
/* The `count` columns of `columns` first, then the others in table order. */
void playback_log_order_from_list(uint8_t order[PLAYBACK_LOG_COLUMN_COUNT],
                                  const uint8_t *columns, uint32_t count);
/* Exactly the chosen columns of `mask` in `order`. */
void playback_log_layout_build(struct playback_log_layout *layout, uint32_t mask,
                               const uint8_t order[PLAYBACK_LOG_COLUMN_COUNT]);
/* Moves the chosen column at row `from` of the layout to row `to`. The other columns
 * keep their places, so an unchosen column returns to its place when chosen again. */
void playback_log_order_move(uint8_t order[PLAYBACK_LOG_COLUMN_COUNT], uint32_t mask,
                             uint32_t from, uint32_t to);
/* The header line, its names split by `separator`, with its newline into `header`;
 * returns its length. */
uint32_t playback_log_header(const struct playback_log_layout *layout, char separator,
                             char header[PLAYBACK_LOG_HEADER_MAX]);
/* playback-v3.tsv for every column in table order, else playback-v3-XXXXXXXX.tsv with
 * the FNV-1a hash of the header; .csv instead of .tsv when `csv` is set. */
void playback_log_file_name(const struct playback_log_layout *layout,
                            const char *header, uint32_t size, int csv,
                            char name[PLAYBACK_LOG_NAME_MAX]);
/* Whether a record of MediaRecord_media_kind `kind` is logged. */
int playback_log_includes(uint32_t kind, int podcasts, int audiobooks);

#endif
