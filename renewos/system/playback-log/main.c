/* SPDX-License-Identifier: GPL-3.0-only */
#include "../album-artists/service.h"
#include "../shared/legacy.h"
#include "columns.h"
#include "native.h"
#include "playback_log_config.h"
#include "rv_libc.h"
#include "rv_menus.h"
#include "rv_playback_log.h"
#include "rv_sites.h"
#include "rv_ui.h"

rv_extension_handle self; /* not static: the host test's generated header declares it */

enum {
    KEY_ENABLED = 1,
    KEY_FORMAT,
    KEY_COLUMNS,
    KEY_ORDER,
    KEY_PODCASTS,
    KEY_AUDIOBOOKS,
    KEY_FILE_TYPE,
};

/* Format values; the outputs are the value plus one. */
enum { FORMAT_SCROBBLER, FORMAT_DETAILED, FORMAT_BOTH };
/* File Type values for the detailed report. */
enum { FILE_TSV, FILE_CSV };

#define LOG_VERSION "3"
/* Native track session states: 5 = counted at the natural end, 6 = finished. */
#define SESSION_PLAYED 5
#define SESSION_FINISHED 6
/* Song record field: iTunes persistent ID (64-bit). */
#define RECORD_PERSISTENT_ID_OFFSET 0x110
/* Native file object: size in bytes. */
#define FILE_SIZE_OFFSET 0x20
#define MAC_EPOCH_OFFSET 2082844800u
#define NO_ROW 0xff

/* What the settings ask for. setting_changed (UI task) writes `staging` between two
 * increments of `staging_sequence`. A logged row copies it into `current` only from
 * an even sequence that holds across the copy, so the row sees one whole
 * configuration. Rows are logged only from the AdvanceFinish, ReleaseFinish and
 * TrackSession_Complete hooks, which run with MediaPlayer_mutex held, so one reader
 * at a time uses `scratch`, `current` and `failed_outputs`. */
struct output {
    uint8_t outputs, podcasts, audiobooks, csv;
    struct playback_log_layout layout;
    uint32_t header_size;
    char header[PLAYBACK_LOG_HEADER_MAX];
    char name[PLAYBACK_LOG_NAME_MAX];
};
static struct output staging, scratch, current;
static volatile uint32_t staging_sequence;
static uint32_t current_sequence;
static volatile uint8_t enabled;
static uint8_t order[PLAYBACK_LOG_COLUMN_COUNT];
/* Outputs a header mismatch or a failed write turned off until the settings change. */
static unsigned failed_outputs;

#define BARRIER() __asm__ volatile("" ::: "memory")

struct track_session {
    uint8_t state;
    uint8_t reserved[3];
    struct osos_media_item item;
};

enum ending { ENDED_END, ENDED_SKIP, ENDED_CHANGE };

static const char scrobbler_path[] = ".scrobbler.log";
static const char scrobbler_header[] =
    "#AUDIOSCROBBLER/1.1\n#TZ/UTC\n#CLIENT/RenewOS\n";
/* The config files of earlier versions, imported once. */
static const char *const config_paths[] = {
    "/RenewOS/playback-log.cfg",
    "iPod_Control\\Device\\playback-log.cfg",
};

static struct {
    struct track_session *object;
    struct osos_media_record *record;
    uint32_t last_tick, listened_ms, remainder, start_local, start_utc;
    unsigned running, started, finalized;
} listening;

/* Set while MediaPlayer_AdvanceTrack (next/previous) switches tracks. */
static int advancing;
static char session[16];

static struct {
    char data[2048];
    unsigned size;
} line;
/* Ends each field of the row being built: a tab, or a comma in a CSV report. */
static char separator;

static void raw(char c)
{
    if (line.size + 1 < sizeof(line.data))
        line.data[line.size++] = c;
}

static void append(const char *text)
{
    /* A CSV field holding a comma or a quote goes in quotes, with its quotes doubled. */
    int quoted = 0;
    for (unsigned i = 0; separator == ',' && text[i] && !quoted; i++)
        quoted = text[i] == ',' || text[i] == '"';
    /* Six tag fields must leave room for the remaining columns and newline, so a tag
     * keeps 255 bytes, doubled quotes included. */
    unsigned count = 0, bytes = 0;
    while (text[count]) {
        unsigned size = quoted && text[count] == '"' ? 2 : 1;
        if (bytes + size > 255)
            break;
        bytes += size;
        count++;
    }
    if (text[count])
        while (count && ((unsigned char)text[count] & 0xc0) == 0x80)
            count--;
    if (quoted)
        raw('"');
    for (unsigned i = 0; i < count; i++) {
        char c = text[i];
        /* Keep each row on one line and each field between its separators. */
        if (c == '\n' || c == '\r' || (c == '\t' && separator == '\t'))
            c = ' ';
        if (quoted && c == '"')
            raw('"');
        raw(c);
    }
    if (quoted)
        raw('"');
}

static void decimal(uint32_t value, unsigned width)
{
    char digits[11];
    unsigned start = sizeof(digits) - 1;
    digits[start] = 0;
    do {
        digits[--start] = '0' + value % 10;
        value /= 10;
    } while (value || sizeof(digits) - 1 - start < width);
    append(digits + start);
}

/* Eight uppercase hex digits, as iTunes writes persistent IDs. */
static void hex(uint32_t value)
{
    for (int shift = 28; shift >= 0; shift -= 4)
        raw("0123456789ABCDEF"[(value >> shift) & 15]);
}

static void field_number(uint32_t value)
{
    decimal(value, 1);
    raw(separator);
}

static void field_text(const char *text)
{
    append(text);
    raw(separator);
}

static void field_media_text(struct osos_media_item *item, enum osos_media_text field)
{
    struct osos_native_string string;
    osos_native_string_init(&string);
    if (field) {
        osos_media_item_text(item, field, &string);
    } else {
        const struct album_artists_service *albums =
            rv_extension_service(ALBUM_ARTISTS_ID);
        uint16_t text[255];
        uint32_t units = albums ? albums->read(item->record, text, 255) : 0;
        osos_native_string_assign_utf16(&string, text, units);
    }
    const char *text = osos_native_string_data(&string);
    if (text)
        append(text);
    osos_native_string_destroy(&string);
    raw(separator);
}

/* "YYYY-MM-DD HH:MM:SS" from seconds since 1970 (Howard Hinnant's civil date). */
static void datetime(uint32_t seconds, char date_separator, char middle)
{
    uint32_t days = seconds / 86400, rest = seconds % 86400;
    uint32_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint32_t day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    decimal(yoe + era * 400 + (month <= 2), 4);
    if (date_separator)
        raw(date_separator);
    decimal(month, 2);
    if (date_separator)
        raw(date_separator);
    decimal(day, 2);
    raw(middle);
    decimal(rest / 3600, 2);
    if (date_separator)
        raw(':');
    decimal(rest / 60 % 60, 2);
    if (date_separator)
        raw(':');
    decimal(rest % 60, 2);
}

/* Local clock and UTC as seconds since 1970, from one clock reading. */
static void clock_now(uint32_t *local, uint32_t *utc)
{
    /* The native clock record is at most 12 bytes; no libc memset in the payload. */
    uint32_t clock[4];
    for (unsigned i = 0; i < 4; i++)
        clock[i] = 0;
    osos_clock_read(clock);
    *local = osos_clock_seconds(clock);
    /* Mac-epoch seconds; the flag subtracts the configured time zone and DST. */
    *utc = osos_clock_mac_seconds(clock) - MAC_EPOCH_OFFSET;
}

static void utc_offset(uint32_t local, uint32_t utc)
{
    int32_t minutes = ((int32_t)(local - utc)) / 60;
    raw(minutes < 0 ? '-' : '+');
    if (minutes < 0)
        minutes = -minutes;
    decimal((uint32_t)minutes / 60, 2);
    raw(':');
    decimal((uint32_t)minutes % 60, 2);
    raw(separator);
}

/* A layout-specific filename keeps old reports; checking the header also
 * protects against collisions or a file replaced while connected over USB. */
static int detailed_header_matches(const struct output *out,
                                   const struct osos_path *path)
{
    void *handle;
    if (osos_file_open(path, 1, &handle) != 0)
        return 0;
    if (!*(uint32_t *)((uint8_t *)handle + FILE_SIZE_OFFSET)) {
        osos_file_close(handle);
        return 0;
    }
    char data[PLAYBACK_LOG_HEADER_MAX];
    uint32_t bytes = 0;
    int valid = osos_file_read(handle, data, out->header_size, &bytes) == 0 &&
                bytes == out->header_size;
    osos_file_close(handle);
    for (unsigned i = 0; valid && i < bytes; i++)
        valid = data[i] == out->header[i];
    return valid ? 1 : -1;
}

static void write_line(const struct output *out, unsigned output)
{
    if (failed_outputs & output)
        return;
    const char *header =
        output == PLAYBACK_LOG_SCROBBLER ? scrobbler_header : out->header;
    uint32_t bytes = output == PLAYBACK_LOG_SCROBBLER ? sizeof(scrobbler_header) - 1
                                                      : out->header_size;
    struct osos_path path;
    osos_path_init(&path,
                   output == PLAYBACK_LOG_SCROBBLER ? scrobbler_path : out->name);
    int header_matches =
        output == PLAYBACK_LOG_DETAILED ? detailed_header_matches(out, &path) : 1;
    if (header_matches < 0) {
        failed_outputs |= output;
        return;
    }
    void *handle;
    uint32_t written = 0;
    if (osos_file_open(&path, 2, &handle) != 0)
        return;
    if (!header_matches && *(uint32_t *)((uint8_t *)handle + FILE_SIZE_OFFSET)) {
        failed_outputs |= output;
        osos_file_close(handle);
        return;
    }
    if (osos_file_seek(handle, 0, 2) == 0) {
        if (!*(uint32_t *)((uint8_t *)handle + FILE_SIZE_OFFSET) &&
            (osos_file_write(handle, header, bytes, &written) != 0 ||
             written != bytes)) {
            failed_outputs |= output;
            osos_file_close(handle);
            return;
        }
        /* A partial row cannot be retried without duplicating its prefix. */
        if (osos_file_write(handle, line.data, line.size, &written) != 0 ||
            written != line.size)
            failed_outputs |= output;
    }
    osos_file_close(handle);
}

/* Read on existing player events and transitions; subtraction tolerates one
 * wrap of the native 32-bit microsecond clock (about 71 minutes). */
static void tick(uint32_t now)
{
    if (listening.running) {
        uint32_t delta = now - listening.last_tick;
        uint32_t ms = delta / 1000;
        listening.remainder += delta % 1000;
        ms += listening.remainder / 1000;
        listening.remainder %= 1000;
        listening.listened_ms = UINT32_MAX - listening.listened_ms < ms
                                    ? UINT32_MAX
                                    : listening.listened_ms + ms;
    }
    listening.last_tick = now;
}

static void observe(struct osos_player *player)
{
    if (!enabled)
        return;
    tick(osos_playback_clock());
    struct track_session *current = player->current;
    if (current != listening.object ||
        (current && current->item.record != listening.record) ||
        (current && listening.finalized &&
         (current->state == 3 || current->state == 4))) {
        listening.object = current;
        listening.record = current ? current->item.record : NULL;
        listening.listened_ms = listening.remainder = 0;
        listening.started = listening.finalized = 0;
    }
    const uint8_t *state = (const uint8_t *)player;
    listening.running = current && !listening.finalized && state[0x93d] == 1 &&
                        !state[0x93e] && (current->state == 3 || current->state == 4);
    if (listening.running && !listening.started) {
        clock_now(&listening.start_local, &listening.start_utc);
        listening.started = 1;
    }
}

static int qualified(uint32_t length, uint32_t listened)
{
    uint32_t threshold = length / 2 + length % 2;
    if (threshold > 240000)
        threshold = 240000;
    return length > 30000 && listened >= threshold;
}

static void scrobble(const struct output *out, struct osos_media_item *item,
                     uint32_t length, uint32_t elapsed)
{
    line.size = 0;
    separator = '\t';
    field_media_text(item, OSOS_MEDIA_ARTIST);
    field_media_text(item, OSOS_MEDIA_ALBUM);
    field_media_text(item, OSOS_MEDIA_TITLE);
    field_number(osos_media_item_track(item));
    field_number(length / 1000);
    field_text(qualified(length, elapsed) ? "L" : "S");
    field_number(listening.start_utc);
    raw('\n');
    write_line(out, PLAYBACK_LOG_SCROBBLER);
}

struct log_record {
    struct osos_player *player;
    struct osos_media_item *item;
    uint32_t length, position, local, utc, plays, skips, plays_before, skips_before;
    enum ending ending;
    uint8_t state;
};

static void detailed_column(unsigned column, const struct log_record *record)
{
    struct osos_media_item *item = record->item;
    struct osos_player *player = record->player;
    switch (column) {
    case PLAYBACK_LOG_COLUMN_VERSION:
        field_text(LOG_VERSION);
        break;
    case PLAYBACK_LOG_COLUMN_SESSION:
        field_text(session);
        break;
    case PLAYBACK_LOG_COLUMN_END_UTC:
        field_number(record->utc);
        break;
    case PLAYBACK_LOG_COLUMN_UTC_OFFSET:
        utc_offset(record->local, record->utc);
        break;
    case PLAYBACK_LOG_COLUMN_START_LOCAL:
        datetime(listening.start_local, '-', ' ');
        raw(separator);
        break;
    case PLAYBACK_LOG_COLUMN_END_LOCAL:
        datetime(record->local, '-', ' ');
        raw(separator);
        break;
    case PLAYBACK_LOG_COLUMN_LISTENED_MS:
        field_number(listening.listened_ms);
        break;
    case PLAYBACK_LOG_COLUMN_LENGTH_MS:
        field_number(record->length);
        break;
    case PLAYBACK_LOG_COLUMN_PERCENT:
        field_number(record->length ? (uint32_t)((uint64_t)listening.listened_ms * 100 /
                                                 record->length)
                                    : 0);
        break;
    case PLAYBACK_LOG_COLUMN_ENDED:
        field_text(record->ending == ENDED_END    ? "end"
                   : record->ending == ENDED_SKIP ? "skip"
                                                  : "change");
        break;
    case PLAYBACK_LOG_COLUMN_APPLE:
        field_text(record->state == SESSION_PLAYED ||
                           record->plays > record->plays_before
                       ? "played"
                   : record->skips > record->skips_before ? "skipped"
                                                          : "none");
        break;
    case PLAYBACK_LOG_COLUMN_ARTIST:
        field_media_text(item, OSOS_MEDIA_ARTIST);
        break;
    case PLAYBACK_LOG_COLUMN_ALBUM_ARTIST:
        field_media_text(item, 0);
        break;
    case PLAYBACK_LOG_COLUMN_ALBUM:
        field_media_text(item, OSOS_MEDIA_ALBUM);
        break;
    case PLAYBACK_LOG_COLUMN_TITLE:
        field_media_text(item, OSOS_MEDIA_TITLE);
        break;
    case PLAYBACK_LOG_COLUMN_TRACK:
        field_number(osos_media_item_track(item));
        break;
    case PLAYBACK_LOG_COLUMN_DISC:
        field_number(osos_media_item_disc(item));
        break;
    case PLAYBACK_LOG_COLUMN_YEAR:
        field_number(osos_media_item_year(item));
        break;
    case PLAYBACK_LOG_COLUMN_GENRE:
        field_media_text(item, OSOS_MEDIA_GENRE);
        break;
    case PLAYBACK_LOG_COLUMN_COMPOSER:
        field_media_text(item, OSOS_MEDIA_COMPOSER);
        break;
    case PLAYBACK_LOG_COLUMN_BITRATE:
        field_number(osos_media_item_bitrate(item));
        break;
    case PLAYBACK_LOG_COLUMN_SAMPLE_RATE:
        field_number(osos_media_item_sample_rate(item));
        break;
    case PLAYBACK_LOG_COLUMN_RATING:
        field_number((uint32_t)osos_media_item_rating(item) / 20);
        break;
    case PLAYBACK_LOG_COLUMN_PLAY_COUNT:
        field_number(record->plays);
        break;
    case PLAYBACK_LOG_COLUMN_SKIP_COUNT:
        field_number(record->skips);
        break;
    case PLAYBACK_LOG_COLUMN_SHUFFLE:
        field_text(osos_player_is_shuffled(player) ? "on" : "off");
        break;
    case PLAYBACK_LOG_COLUMN_REPEAT:
        field_text(osos_player_is_repeat_one(player)   ? "one"
                   : osos_player_is_repeat_all(player) ? "all"
                                                       : "off");
        break;
    case PLAYBACK_LOG_COLUMN_QUEUE_POS:
        field_number(osos_playback_list_valid(&player->playback)
                         ? (uint32_t)player->current_index + 1
                         : 0);
        break;
    case PLAYBACK_LOG_COLUMN_QUEUE_LEN:
        field_number(osos_playback_list_valid(&player->playback)
                         ? osos_list_root(player->playback.list)->tracks
                         : 0);
        break;
    case PLAYBACK_LOG_COLUMN_PERSISTENT_ID:
        if (item->record) {
            const uint32_t *id = (const uint32_t *)((uint8_t *)item->record +
                                                    RECORD_PERSISTENT_ID_OFFSET);
            hex(id[1]);
            hex(id[0]);
        }
        raw(separator);
        break;
    case PLAYBACK_LOG_COLUMN_START_UTC:
        field_number(listening.start_utc);
        break;
    case PLAYBACK_LOG_COLUMN_POSITION_MS:
        field_number(record->position);
        break;
    }
}

/* The settings for the next row: a newer consistent `staging`, else `current` as it
 * was. A settings change also turns the failed outputs back on. */
static const struct output *output_now(void)
{
    uint32_t sequence = staging_sequence;
    if (sequence == current_sequence || sequence & 1)
        return &current;
    BARRIER();
    scratch = staging;
    BARRIER();
    if (staging_sequence == sequence) {
        current = scratch;
        current_sequence = sequence;
        failed_outputs = 0;
    }
    return &current;
}

static void log_session(struct osos_media_item *item, uint8_t state, uint32_t position,
                        enum ending ending, uint32_t plays_before,
                        uint32_t skips_before)
{
    const struct output *out = output_now();
    unsigned outputs = out->outputs & ~failed_outputs;
    uint32_t elapsed = listening.listened_ms;
    if (!outputs || !elapsed)
        return;
    uint32_t kind = item->record ? *(uint32_t *)((uint8_t *)item->record + 0xbc) : 0;
    if (!playback_log_includes(kind, out->podcasts, out->audiobooks))
        return;
    uint32_t length = osos_media_item_duration(item);
    if (outputs & PLAYBACK_LOG_SCROBBLER)
        scrobble(out, item, length, elapsed);
    if (!(outputs & PLAYBACK_LOG_DETAILED) || !out->layout.count)
        return;
    uint32_t plays = osos_media_item_play_count(item);
    uint32_t skips = osos_media_item_skip_count(item);

    uint32_t local, utc;
    clock_now(&local, &utc);
    line.size = 0;
    separator = out->csv ? ',' : '\t';
    if (!session[0]) {
        datetime(local, 0, '-');
        for (unsigned i = 0; i < line.size && i + 1 < sizeof(session); i++)
            session[i] = line.data[i];
        line.size = 0;
    }

    const struct log_record record = {
        .player = osos_player_get(),
        .item = item,
        .length = length,
        .position = position,
        .local = local,
        .utc = utc,
        .plays = plays,
        .skips = skips,
        .plays_before = plays_before,
        .skips_before = skips_before,
        .ending = ending,
        .state = state,
    };
    for (unsigned i = 0; i < out->layout.count; i++)
        detailed_column(out->layout.columns[i], &record);
    line.data[line.size - 1] = '\n';
    write_line(out, PLAYBACK_LOG_DETAILED);
}

static void finish(struct track_session *session_object, uint32_t position,
                   enum ending ending, const void *next)
{
    struct osos_player *player = osos_player_get();
    struct osos_media_item *item = session_object ? &session_object->item : NULL;
    unsigned on = enabled;
    if (on)
        tick(osos_playback_clock());
    int logged = on && session_object && session_object == player->current &&
                 session_object == listening.object && listening.started &&
                 !listening.finalized && session_object->state != SESSION_FINISHED &&
                 osos_media_item_valid(item);
    if (logged) {
        listening.running = 0;
        listening.finalized = 1;
    }
    uint8_t state = logged ? session_object->state : 0;
    uint32_t plays = logged ? osos_media_item_play_count(item) : 0;
    uint32_t skips = logged ? osos_media_item_skip_count(item) : 0;
    /* The native finish updates the counters; the item outlives it in the caller. */
    rv_hook_next(next, (uintptr_t)session_object, position, 0, 0, 0, 0);
    if (logged)
        log_session(item, state, position, state == SESSION_PLAYED ? ENDED_END : ending,
                    plays, skips);
}

/* Next/previous: MediaPlayer_AdvanceTrack can finish the current track itself. */
static void on_skip(struct track_session *session_object, uint32_t position,
                    const void *next)
{
    finish(session_object, position, ENDED_SKIP, next);
}

/* Natural end, next/previous, a new selection or stop: the current-track release. */
static void on_release(struct track_session *session_object, uint32_t position,
                       const void *next)
{
    finish(session_object, position, advancing ? ENDED_SKIP : ENDED_CHANGE, next);
}

/* MediaPlayer_AdvanceTrack selects the next track, releasing the current one. */
static int on_advance(struct osos_player *player, int index, int flags,
                      const void *next)
{
    advancing = 1;
    int result = rv_hook_next(next, (uintptr_t)player, index, flags, 0, 0, 0);
    advancing = 0;
    return result;
}

static int on_notify(struct osos_player *player, uint32_t property, const void *next)
{
    observe(player);
    return rv_hook_next(next, (uintptr_t)player, property, 0, 0, 0, 0);
}

static int on_event(struct osos_player *player, void *event, const void *next)
{
    observe(player);
    int result = rv_hook_next(next, (uintptr_t)player, (uintptr_t)event, 0, 0, 0, 0);
    observe(player);
    return result;
}

static void on_complete(struct track_session *object, const void *next)
{
    unsigned on = enabled;
    if (on)
        tick(osos_playback_clock());
    int logged = on && object && object == osos_player_get()->current &&
                 object == listening.object && listening.started &&
                 !listening.finalized && object->state == 4 &&
                 osos_media_item_valid(&object->item);
    rv_hook_next(next, (uintptr_t)object, 0, 0, 0, 0, 0);
    if (logged && object->state == SESSION_PLAYED) {
        listening.running = 0;
        listening.finalized = 1;
        log_session(&object->item, SESSION_PLAYED,
                    osos_media_item_duration(&object->item), ENDED_END, 0, 0);
    }
}

/* Settings. */

/* Settings task only. Keep the prior selection so both presenters can
 * reject clearing the last check without ever staging a broader report. */
static uint32_t column_bits;

static uint32_t chosen_mask(void)
{
    return playback_log_mask_from_setting(column_bits);
}

static void load_order(void)
{
    if (rv_setting_read(self, KEY_ORDER, order, sizeof order) != sizeof order ||
        !playback_log_order_valid(order, sizeof order))
        playback_log_order_default(order);
}

static void configure(void)
{
    staging_sequence++;
    BARRIER();
    staging.outputs = (uint8_t)(rv_setting_get_int(self, KEY_FORMAT) + 1);
    staging.podcasts = (uint8_t)rv_setting_get_int(self, KEY_PODCASTS);
    staging.audiobooks = (uint8_t)rv_setting_get_int(self, KEY_AUDIOBOOKS);
    staging.csv = rv_setting_get_int(self, KEY_FILE_TYPE) == FILE_CSV;
    column_bits = (uint32_t)rv_setting_get_int(self, KEY_COLUMNS);
    playback_log_layout_build(&staging.layout, chosen_mask(), order);
    staging.header_size =
        playback_log_header(&staging.layout, staging.csv ? ',' : '\t', staging.header);
    playback_log_file_name(&staging.layout, staging.header, staging.header_size, staging.csv,
                           staging.name);
    BARRIER();
    staging_sequence++;
    enabled = (uint8_t)rv_setting_get_int(self, KEY_ENABLED);
}

static int store_int(uint16_t key, uint8_t type, int32_t value)
{
    return rv_setting_write(self, key, type, &value, sizeof value);
}

/* Format is the durable completion marker. Commit and verify all other
 * keys first: a reboot may resume any partial import while Format is absent.
 * Reset records the default instead of consulting legacy files again. */
static int import_config(int first_load)
{
    uint32_t value;
    if (rv_setting_read(self, KEY_FORMAT, &value, sizeof value) == sizeof value)
        return 1;
    if (reprise_legacy_preference &&
        rv_setting_read(self, KEY_ENABLED, &value, sizeof value) != sizeof value)
        return 0;
    struct osos_path path;
    void *file;
    int found = 0, imported = 0;
    for (unsigned i = 0; first_load && !found && i < 2; i++) {
        osos_path_init(&path, config_paths[i]);
        int error = osos_file_open(&path, 1, &file);
        /* Only FileError_NotFound means the file is absent. */
        if (error && error != (int)FileError_NotFound)
            return 0;
        found = !error;
    }
    struct playback_log_config config;
    playback_log_config_parse(&config, NULL, 0);
    if (found) {
        uint32_t size = *(uint32_t *)((uint8_t *)file + FILE_SIZE_OFFSET);
        if (size <= PLAYBACK_LOG_CONFIG_MAX) {
            char data[PLAYBACK_LOG_CONFIG_MAX];
            uint32_t bytes = 0;
            int error = size ? osos_file_read(file, data, size, &bytes) : 0;
            osos_file_close(file);
            if ((error && error != (int)FileError_EndOfFile) || bytes != size)
                return 0;
            playback_log_config_parse(&config, data, bytes);
            imported = 1;
        } else {
            osos_file_close(file);
        }
    }
    if (imported) {
        if (store_int(KEY_PODCASTS, RV_SETTING_TYPE_BOOL, config.podcasts) != RV_OK ||
            store_int(KEY_AUDIOBOOKS, RV_SETTING_TYPE_BOOL, config.audiobooks) != RV_OK)
            return 0;
        uint32_t mask = 0;
        for (unsigned i = 0; i < config.column_count; i++)
            mask |= 1u << config.columns[i];
        int32_t bits = (int32_t)playback_log_setting_from_mask(mask);
        if (bits != rv_setting_get_int(self, KEY_COLUMNS) &&
            store_int(KEY_COLUMNS, RV_SETTING_TYPE_INT, bits) != RV_OK)
            return 0;
        uint8_t listed[PLAYBACK_LOG_COLUMN_COUNT];
        playback_log_order_from_list(listed, config.columns, config.column_count);
        unsigned custom = 0;
        for (unsigned i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
            custom |= listed[i] != i;
        if ((custom || rv_setting_read(self, KEY_ORDER, &value, sizeof value)) &&
            rv_setting_write(self, KEY_ORDER, RV_SETTING_TYPE_BLOB, listed,
                             sizeof listed) != RV_OK)
            return 0;
        if (rv_setting_commit(self) != RV_OK)
            return 0;
    }
    if (store_int(KEY_FORMAT, RV_SETTING_TYPE_INT, config.format - 1) != RV_OK ||
        rv_setting_commit(self) != RV_OK)
        return 0;
    /* The /RenewOS file wins over the old path's, which goes with it. */
    for (unsigned i = 0; imported && i < 2; i++) {
        osos_path_init(&path, config_paths[i]);
        osos_file_delete(&path);
    }
    return 1;
}

static int settings_ready, loading;

static void changed(uint16_t key)
{
    /* The writes of the migration and the import are read by this load. */
    if (loading)
        return;
    if (key == KEY_COLUMNS && !rv_setting_get_int(self, KEY_COLUMNS) && column_bits) {
        store_int(KEY_COLUMNS, RV_SETTING_TYPE_INT, (int32_t)column_bits);
        return;
    }
    int loaded = 1;
    if (key == RV_SETTING_KEY_ALL) {
        loading = 1;
        migrate_switch(self, !settings_ready, KEY_ENABLED, 0x474f4c50, 1, 1, 0,
                       RV_SETTING_TYPE_BOOL);
        loaded = import_config(!settings_ready);
        /* Older versions displayed no checks for a full report. Make that
         * selection explicit once, never interpret a new empty mask as all. */
        if (!rv_setting_get_int(self, KEY_COLUMNS))
            store_int(KEY_COLUMNS, RV_SETTING_TYPE_INT, -1);
        loading = 0;
        load_order();
    }
    unsigned was_enabled = enabled;
    configure();
    if (!loaded)
        enabled = 0; /* Never log to a fallback output during an incomplete import. */
    if (key == RV_SETTING_KEY_ALL || key == KEY_ENABLED) {
        listening.object = NULL;
        listening.running = listening.started = listening.finalized = 0;
    }
    /* The player is constructed after boot preferences, so only a switch the user
     * turns on reads it; at boot the player's first event starts timing. */
    if (settings_ready && key == KEY_ENABLED && enabled && !was_enabled)
        observe(osos_player_get());
    settings_ready = 1;
    /* NULL also asks the panes' caption_text again. */
    if (key == KEY_FORMAT || key == KEY_FILE_TYPE || key == KEY_COLUMNS || key == KEY_ORDER)
        rv_ui_refresh(self, NULL);
}

static const rv_text_id format_labels[] = {
    RV_TEXT(format, scrobbler), RV_TEXT(format, detailed), RV_TEXT(format, both)};
static const rv_text_id format_captions[] = {
    RV_TEXT(format_caption, scrobbler),
    RV_TEXT(format_caption, detailed),
    RV_TEXT(format_caption, both),
};
static const rv_text_id file_type_labels[] = {RV_TEXT(file_type, tsv),
                                              RV_TEXT(file_type, csv)};
static const rv_text_id file_type_captions[] = {
    RV_TEXT(file_type_caption, tsv),
    RV_TEXT(file_type_caption, csv),
};

static const char *column_label(const struct rv_context *ctx, uint32_t index)
{
    (void)ctx;
    if (column_bits != (1u << index))
        return NULL;
    static char required[96];
    rv_format(required, sizeof required, rv_text(self, RV_TEXT(last_column)),
              rv_text(self, playback_log_column_labels[index]));
    return required;
}

static const struct rv_setting settings[] = {
    RV_SETTING_BOOL(KEY_ENABLED, RV_TEXT(enabled), 0),
    RV_SETTING_CHOICE(KEY_FORMAT, RV_TEXT(format, label), FORMAT_SCROBBLER,
                      format_labels, .captions = format_captions),
    RV_SETTING_CHOICE(KEY_FILE_TYPE, RV_TEXT(file_type, label), FILE_TSV,
                      file_type_labels, .captions = file_type_captions),
    RV_SETTING_MULTI(KEY_COLUMNS, RV_TEXT(columns), -1, playback_log_column_labels,
                     .label_text = column_label),
    RV_SETTING_BOOL(KEY_PODCASTS, RV_TEXT(podcasts), 0),
    RV_SETTING_BOOL(KEY_AUDIOBOOKS, RV_TEXT_STOCK(audiobooks), 0),
};

/* Column Order: the chosen columns in report order. Select picks a column up and a
 * second Select puts it on the highlighted row. */
static uint8_t picked = NO_ROW;
static struct playback_log_layout shown;

static uint32_t order_count(const struct rv_context *ctx)
{
    (void)ctx;
    playback_log_layout_build(&shown, chosen_mask(), order);
    return shown.count;
}

static const char *order_row(const struct rv_context *ctx, uint32_t index,
                             const char **detail)
{
    (void)ctx;
    *detail = index == picked ? rv_text(self, RV_TEXT(order, moving)) : NULL;
    uint8_t column = shown.columns[index];
    for (uint32_t i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        if (playback_log_column_at[i] == column)
            return rv_text(self, playback_log_column_labels[i]);
    return "";
}

static void move_column(uint32_t from, uint32_t to)
{
    picked = NO_ROW;
    playback_log_order_move(order, chosen_mask(), from, to);
    rv_setting_write(self, KEY_ORDER, RV_SETTING_TYPE_BLOB, order, sizeof order);
    rv_ui_refresh(self, "order");
    rv_ui_select(self, "order", to);
}

static int order_select(const struct rv_context *ctx, uint32_t index)
{
    (void)ctx;
    if (picked == NO_ROW) {
        picked = (uint8_t)index;
        rv_ui_refresh(self, "order");
    } else {
        move_column(picked, index);
    }
    return 0;
}

static void order_closed(const struct rv_context *ctx)
{
    (void)ctx;
    picked = NO_ROW;
}

static int can_move_up(const struct rv_context *ctx)
{
    return ctx->row > 0;
}

static int can_move_down(const struct rv_context *ctx)
{
    return ctx->row >= 0 && (uint32_t)ctx->row + 1 < shown.count;
}

static void move_top(const struct rv_context *ctx)
{
    move_column((uint32_t)ctx->row, 0);
}

static void move_up(const struct rv_context *ctx)
{
    move_column((uint32_t)ctx->row, (uint32_t)ctx->row - 1);
}

static void move_down(const struct rv_context *ctx)
{
    move_column((uint32_t)ctx->row, (uint32_t)ctx->row + 1);
}

static void move_bottom(const struct rv_context *ctx)
{
    move_column((uint32_t)ctx->row, shown.count - 1);
}

static void reset_order(const struct rv_context *ctx)
{
    (void)ctx;
    picked = NO_ROW;
    playback_log_order_default(order);
    rv_setting_write(self, KEY_ORDER, RV_SETTING_TYPE_BLOB, order, sizeof order);
    rv_ui_refresh(self, "order");
}

static const struct rv_context_row order_menu[] = {
    RV_CONTEXT_ROW(RV_ROW_ACTION(RV_TEXT_STOCK(move_to_top), move_top),
                   .available = can_move_up),
    RV_CONTEXT_ROW(RV_ROW_ACTION(RV_TEXT_STOCK(move_up), move_up),
                   .available = can_move_up),
    RV_CONTEXT_ROW(RV_ROW_ACTION(RV_TEXT_STOCK(move_down), move_down),
                   .available = can_move_down),
    RV_CONTEXT_ROW(RV_ROW_ACTION(RV_TEXT_STOCK(move_to_bottom), move_bottom),
                   .available = can_move_down),
    RV_CONTEXT_ROW(RV_ROW_ACTION(RV_TEXT(order, reset), reset_order)),
};

enum {
    ROW_ENABLED,
    ROW_FORMAT,
    ROW_FILE_TYPE,
    ROW_COLUMNS,
    ROW_ORDER,
    ROW_PODCASTS,
    ROW_AUDIOBOOKS,
};

/* File Type, Columns and Column Order belong to the detailed report; ordering needs two
 * columns. */
static int row_available(const struct rv_context *ctx, uint32_t row)
{
    (void)ctx;
    int detailed = rv_setting_get_int(self, KEY_FORMAT) != FORMAT_SCROBBLER;
    if (row == ROW_FILE_TYPE || row == ROW_COLUMNS)
        return detailed;
    if (row == ROW_ORDER) {
        struct playback_log_layout layout;
        playback_log_layout_build(&layout, chosen_mask(), order);
        return detailed && layout.count > 1;
    }
    return 1;
}

static char columns_caption[24];

static const char *columns_text(const struct rv_context *ctx)
{
    (void)ctx;
    struct playback_log_layout layout;
    playback_log_layout_build(&layout, chosen_mask(), order);
    if (layout.count == PLAYBACK_LOG_COLUMN_COUNT)
        return rv_text(self, RV_TEXT(columns_caption, all));
    if (layout.count == 1)
        return rv_text(self, RV_TEXT(columns_caption, one));
    rv_format(columns_caption, sizeof columns_caption,
              rv_text(self, RV_TEXT(columns_caption, n)), (unsigned)layout.count);
    return columns_caption;
}

/* Standard when the chosen columns come in table order. */
static const char *order_text(const struct rv_context *ctx)
{
    (void)ctx;
    struct playback_log_layout layout;
    playback_log_layout_build(&layout, chosen_mask(), order);
    for (uint32_t i = 1; i < layout.count; i++)
        if (layout.columns[i] < layout.columns[i - 1])
            return rv_text(self, RV_TEXT(order, custom));
    return rv_text(self, RV_TEXT(order, standard));
}

static const struct rv_row rows[] = {
    [ROW_ENABLED] = RV_ROW_SETTING(RV_TEXT(enabled), KEY_ENABLED),
    [ROW_FORMAT] = RV_ROW_SETTING(RV_TEXT(format, label), KEY_FORMAT),
    [ROW_FILE_TYPE] = RV_ROW_SETTING(RV_TEXT(file_type, label), KEY_FILE_TYPE),
    [ROW_COLUMNS] = RV_ROW_SETTING(RV_TEXT(columns), KEY_COLUMNS),
    [ROW_ORDER] = RV_ROW_PUSH(RV_TEXT(column_order), "order"),
    [ROW_PODCASTS] = RV_ROW_SETTING(RV_TEXT(podcasts), KEY_PODCASTS),
    [ROW_AUDIOBOOKS] = RV_ROW_SETTING(RV_TEXT_STOCK(audiobooks), KEY_AUDIOBOOKS),
};
static const struct rv_pane panes[] = {
    [ROW_ENABLED] = {.caption_setting = KEY_ENABLED,
                     .bitmap = RV_BITMAP("settings-playback-log")},
    [ROW_FORMAT] = {.caption_setting = KEY_FORMAT,
                    .bitmap = RV_BITMAP("settings-playback-log")},
    [ROW_FILE_TYPE] = {.caption_setting = KEY_FILE_TYPE,
                       .bitmap = RV_BITMAP("settings-playback-log")},
    [ROW_COLUMNS] = {.caption_text = columns_text,
                     .bitmap = RV_BITMAP("settings-playback-log")},
    [ROW_ORDER] = {.caption_text = order_text,
                   .bitmap = RV_BITMAP("settings-playback-log")},
    [ROW_PODCASTS] = {.caption_setting = KEY_PODCASTS,
                      .bitmap = RV_BITMAP("settings-playback-log")},
    [ROW_AUDIOBOOKS] = {.caption_setting = KEY_AUDIOBOOKS,
                        .bitmap = RV_BITMAP("settings-playback-log")},
};

static const struct rv_screen screens[] = {
    RV_SCREEN_LIST_PANES("log", RV_TEXT(playback_log), rows, panes,
                         .list.available = row_available),
    RV_SCREEN_DYNAMIC_LIST("order", RV_TEXT(column_order), order_count, order_row,
                           .dynamic.select = order_select, .layout = RV_LAYOUT_FULL,
                           RV_SCREEN_CONTEXT(order_menu), .closed = order_closed),
};

static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_SOUND_CHECK,
                  RV_ROW_PUSH(RV_TEXT(playback_log), "log"),
                  .pane = RV_PANE(.caption = RV_TEXT(save_your_listening_history),
                                  .bitmap = RV_BITMAP("settings-playback-log"))),
};

static const struct rv_hook hooks[] = {
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_AdvanceFinish_call, on_skip),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_ReleaseFinish_call, on_release),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_AdvanceSelect_call, on_advance),
    RV_HOOK_FILTER(RV_SITE_TrackSession_Complete_entry, on_complete),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_Notify_entry, on_notify),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_Event_entry, on_event),
};

static int scrobbling(void)
{
    return enabled && (staging.outputs & PLAYBACK_LOG_SCROBBLER);
}

static void set_scrobbling(int on)
{
    if (!!on == scrobbling())
        return;
    if (enabled && (staging.outputs & PLAYBACK_LOG_DETAILED)) {
        /* Keep the independent CSV/TSV report running. */
        store_int(KEY_FORMAT, RV_SETTING_TYPE_INT, on ? FORMAT_BOTH : FORMAT_DETAILED);
    } else {
        if (on && staging.outputs != PLAYBACK_LOG_SCROBBLER)
            store_int(KEY_FORMAT, RV_SETTING_TYPE_INT, FORMAT_SCROBBLER);
        store_int(KEY_ENABLED, RV_SETTING_TYPE_BOOL, !!on);
    }
    rv_setting_flush();
}

static const struct rv_playback_log service = {
    .scrobbling = scrobbling,
    .set_scrobbling = set_scrobbling,
};

static const struct rv_descriptor extension = {
    .size = sizeof extension,
    .service = &service,
    RV_HOOKS(hooks),
    RV_SETTINGS(settings),
    .setting_changed = changed,
    RV_SCREENS(screens),
    RV_ENTRIES(entries),
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    self = handle;
    playback_log_order_default(order);
    return &extension;
}
