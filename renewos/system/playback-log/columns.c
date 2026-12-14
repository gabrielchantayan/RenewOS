/* SPDX-License-Identifier: GPL-3.0-only */
#include "columns.h"
#include "osos-2.0.5.h"

_Static_assert(PLAYBACK_LOG_COLUMN_COUNT <= 32, "the masks hold one bit per column");

const char *const playback_log_column_names[PLAYBACK_LOG_COLUMN_COUNT] = {
    [PLAYBACK_LOG_COLUMN_VERSION] = "version",
    [PLAYBACK_LOG_COLUMN_SESSION] = "session",
    [PLAYBACK_LOG_COLUMN_END_UTC] = "end_utc",
    [PLAYBACK_LOG_COLUMN_UTC_OFFSET] = "utc_offset",
    [PLAYBACK_LOG_COLUMN_START_LOCAL] = "start_local",
    [PLAYBACK_LOG_COLUMN_END_LOCAL] = "end_local",
    [PLAYBACK_LOG_COLUMN_LISTENED_MS] = "listened_ms",
    [PLAYBACK_LOG_COLUMN_LENGTH_MS] = "length_ms",
    [PLAYBACK_LOG_COLUMN_PERCENT] = "percent",
    [PLAYBACK_LOG_COLUMN_ENDED] = "ended",
    [PLAYBACK_LOG_COLUMN_APPLE] = "apple",
    [PLAYBACK_LOG_COLUMN_ARTIST] = "artist",
    [PLAYBACK_LOG_COLUMN_ALBUM_ARTIST] = "album_artist",
    [PLAYBACK_LOG_COLUMN_ALBUM] = "album",
    [PLAYBACK_LOG_COLUMN_TITLE] = "title",
    [PLAYBACK_LOG_COLUMN_TRACK] = "track",
    [PLAYBACK_LOG_COLUMN_DISC] = "disc",
    [PLAYBACK_LOG_COLUMN_YEAR] = "year",
    [PLAYBACK_LOG_COLUMN_GENRE] = "genre",
    [PLAYBACK_LOG_COLUMN_COMPOSER] = "composer",
    [PLAYBACK_LOG_COLUMN_BITRATE] = "bitrate",
    [PLAYBACK_LOG_COLUMN_SAMPLE_RATE] = "sample_rate",
    [PLAYBACK_LOG_COLUMN_RATING] = "rating",
    [PLAYBACK_LOG_COLUMN_PLAY_COUNT] = "play_count",
    [PLAYBACK_LOG_COLUMN_SKIP_COUNT] = "skip_count",
    [PLAYBACK_LOG_COLUMN_SHUFFLE] = "shuffle",
    [PLAYBACK_LOG_COLUMN_REPEAT] = "repeat",
    [PLAYBACK_LOG_COLUMN_QUEUE_POS] = "queue_pos",
    [PLAYBACK_LOG_COLUMN_QUEUE_LEN] = "queue_len",
    [PLAYBACK_LOG_COLUMN_PERSISTENT_ID] = "persistent_id",
    [PLAYBACK_LOG_COLUMN_START_UTC] = "start_utc",
    [PLAYBACK_LOG_COLUMN_POSITION_MS] = "position_ms",
};

/* The track, then times, listening, the queue and the row format. */
const uint8_t playback_log_column_at[PLAYBACK_LOG_COLUMN_COUNT] = {
    PLAYBACK_LOG_COLUMN_TITLE,        PLAYBACK_LOG_COLUMN_ARTIST,
    PLAYBACK_LOG_COLUMN_ALBUM_ARTIST, PLAYBACK_LOG_COLUMN_ALBUM,
    PLAYBACK_LOG_COLUMN_COMPOSER,     PLAYBACK_LOG_COLUMN_GENRE,
    PLAYBACK_LOG_COLUMN_YEAR,         PLAYBACK_LOG_COLUMN_TRACK,
    PLAYBACK_LOG_COLUMN_DISC,         PLAYBACK_LOG_COLUMN_RATING,
    PLAYBACK_LOG_COLUMN_LENGTH_MS,    PLAYBACK_LOG_COLUMN_BITRATE,
    PLAYBACK_LOG_COLUMN_SAMPLE_RATE,  PLAYBACK_LOG_COLUMN_PERSISTENT_ID,
    PLAYBACK_LOG_COLUMN_START_LOCAL,  PLAYBACK_LOG_COLUMN_END_LOCAL,
    PLAYBACK_LOG_COLUMN_START_UTC,    PLAYBACK_LOG_COLUMN_END_UTC,
    PLAYBACK_LOG_COLUMN_UTC_OFFSET,   PLAYBACK_LOG_COLUMN_SESSION,
    PLAYBACK_LOG_COLUMN_LISTENED_MS,  PLAYBACK_LOG_COLUMN_PERCENT,
    PLAYBACK_LOG_COLUMN_POSITION_MS,  PLAYBACK_LOG_COLUMN_ENDED,
    PLAYBACK_LOG_COLUMN_APPLE,        PLAYBACK_LOG_COLUMN_PLAY_COUNT,
    PLAYBACK_LOG_COLUMN_SKIP_COUNT,   PLAYBACK_LOG_COLUMN_SHUFFLE,
    PLAYBACK_LOG_COLUMN_REPEAT,       PLAYBACK_LOG_COLUMN_QUEUE_POS,
    PLAYBACK_LOG_COLUMN_QUEUE_LEN,    PLAYBACK_LOG_COLUMN_VERSION,
};

const rv_text_id playback_log_column_labels[PLAYBACK_LOG_COLUMN_COUNT] = {
    RV_TEXT(column, title),
    RV_TEXT_STOCK(artist),
    RV_TEXT_STOCK(album_artist),
    RV_TEXT_STOCK(album),
    RV_TEXT(column, composer),
    RV_TEXT(column, genre),
    RV_TEXT_STOCK(year),
    RV_TEXT(column, track_number),
    RV_TEXT(column, disc_number),
    RV_TEXT(column, rating),
    RV_TEXT(column, length),
    RV_TEXT(column, bit_rate),
    RV_TEXT(column, sample_rate),
    RV_TEXT(column, persistent_id),
    RV_TEXT(column, start_time),
    RV_TEXT(column, end_time),
    RV_TEXT(column, start_time_utc),
    RV_TEXT(column, end_time_utc),
    RV_TEXT(column, time_zone),
    RV_TEXT(column, session),
    RV_TEXT(column, time_listened),
    RV_TEXT(column, percent_listened),
    RV_TEXT(column, stop_position),
    RV_TEXT(column, how_it_ended),
    RV_TEXT(column, counted_as),
    RV_TEXT(column, play_count),
    RV_TEXT(column, skip_count),
    RV_TEXT(column, shuffle),
    RV_TEXT(column, repeat),
    RV_TEXT(column, queue_position),
    RV_TEXT(column, queue_length),
    RV_TEXT(column, row_version),
};

void playback_log_order_default(uint8_t order[PLAYBACK_LOG_COLUMN_COUNT])
{
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        order[i] = (uint8_t)i;
}

int playback_log_order_valid(const uint8_t *order, uint32_t size)
{
    if (size != PLAYBACK_LOG_COLUMN_COUNT)
        return 0;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < size; i++) {
        if (order[i] >= PLAYBACK_LOG_COLUMN_COUNT || seen & (1u << order[i]))
            return 0;
        seen |= 1u << order[i];
    }
    return 1;
}

uint32_t playback_log_mask_from_setting(uint32_t setting)
{
    uint32_t mask = 0;
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        if (setting & (1u << i))
            mask |= 1u << playback_log_column_at[i];
    return mask;
}

uint32_t playback_log_setting_from_mask(uint32_t mask)
{
    uint32_t setting = 0;
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        if (mask & (1u << playback_log_column_at[i]))
            setting |= 1u << i;
    return setting;
}

void playback_log_order_from_list(uint8_t order[PLAYBACK_LOG_COLUMN_COUNT],
                                  const uint8_t *columns, uint32_t count)
{
    uint32_t listed = 0, size = 0;
    for (uint32_t i = 0; i < count; i++) {
        order[size++] = columns[i];
        listed |= 1u << columns[i];
    }
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        if (!(listed & (1u << i)))
            order[size++] = (uint8_t)i;
}

void playback_log_layout_build(struct playback_log_layout *layout, uint32_t mask,
                               const uint8_t order[PLAYBACK_LOG_COLUMN_COUNT])
{
    layout->count = 0;
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        if (mask & (1u << order[i]))
            layout->columns[layout->count++] = order[i];
}

void playback_log_order_move(uint8_t order[PLAYBACK_LOG_COLUMN_COUNT], uint32_t mask,
                             uint32_t from, uint32_t to)
{
    uint8_t slots[PLAYBACK_LOG_COLUMN_COUNT];
    uint32_t count = 0;
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        if (mask & (1u << order[i]))
            slots[count++] = (uint8_t)i;
    if (from >= count || to >= count || from == to)
        return;
    uint8_t column = order[slots[from]];
    if (from < to)
        for (uint32_t row = from; row < to; row++)
            order[slots[row]] = order[slots[row + 1]];
    else
        for (uint32_t row = from; row > to; row--)
            order[slots[row]] = order[slots[row - 1]];
    order[slots[to]] = column;
}

uint32_t playback_log_header(const struct playback_log_layout *layout, char separator,
                             char header[PLAYBACK_LOG_HEADER_MAX])
{
    uint32_t size = 0;
    for (uint32_t i = 0; i < layout->count; i++) {
        const char *name = playback_log_column_names[layout->columns[i]];
        while (*name && size + 1 < PLAYBACK_LOG_HEADER_MAX)
            header[size++] = *name++;
        header[size++] = i + 1 < layout->count ? separator : '\n';
    }
    return size;
}

void playback_log_file_name(const struct playback_log_layout *layout,
                            const char *header, uint32_t size, int csv,
                            char name[PLAYBACK_LOG_NAME_MAX])
{
    static const char prefix[] = "playback-v3";
    const char *suffix = csv ? ".csv" : ".tsv";
    int custom = layout->count != PLAYBACK_LOG_COLUMN_COUNT;
    for (uint32_t i = 0; i < layout->count; i++)
        custom |= layout->columns[i] != i;
    uint32_t length = 0;
    for (const char *c = prefix; *c; c++)
        name[length++] = *c;
    if (custom) {
        uint32_t hash = 2166136261u;
        for (uint32_t i = 0; i < size; i++)
            hash = (hash ^ (uint8_t)header[i]) * 16777619u;
        name[length++] = '-';
        for (int shift = 28; shift >= 0; shift -= 4)
            name[length++] = "0123456789ABCDEF"[(hash >> shift) & 15];
    }
    for (const char *c = suffix; *c; c++)
        name[length++] = *c;
    name[length] = 0;
}

int playback_log_includes(uint32_t kind, int podcasts, int audiobooks)
{
    if (kind & MediaKind_Podcast)
        return podcasts;
    if (kind & MediaKind_Audiobook)
        return audiobooks;
    return kind == 0 || kind == MediaKind_Music;
}
