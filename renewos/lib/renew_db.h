/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef RENEW_DB_H
#define RENEW_DB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * RenewOS Flat Binary Music Database (RDB1)
 *
 * Contiguous, 4-byte aligned, little-endian binary blob:
 *   [rdb_header]
 *   [rdb_track          x track_count]
 *   [rdb_album_artist   x album_artist_count]
 *   [rdb_artist         x artist_count]
 *   [rdb_album          x album_count]
 *   [rdb_genre          x genre_count]
 *   [uint32_t           x track_count]        album_tracks[]
 *   [uint32_t           x track_count]        artist_tracks[]
 *   [uint32_t           x album_count]        album_artist_albums[]
 *   [uint32_t           x track_count]        genre_tracks[]
 *   [uint32_t           x track_count]        title_order[]
 *   [UTF-8 string pool  x string_pool_size]   NUL-terminated, offset 0 == ""
 *
 * Zero-copy mount: renew_db_mount() validates magic, version, alignment,
 * bounds, CRC32, and referential integrity, then exposes direct O(1) views
 * with zero dynamic allocations.
 */

#define RDB_MAGIC       0x31424452u /* "RDB1" */
#define RDB_VERSION     1u
#define RDB_INVALID_ID  0xFFFFFFFFu

enum rdb_status {
    RDB_OK              = 0,
    RDB_ERR_INVALID_ARG = -1,
    RDB_ERR_NOMEM       = -2,
    RDB_ERR_ALIGNMENT   = -3,
    RDB_ERR_TRUNCATED   = -4,
    RDB_ERR_BAD_MAGIC   = -5,
    RDB_ERR_BAD_VERSION = -6,
    RDB_ERR_BAD_CRC     = -7,
    RDB_ERR_CORRUPT     = -8,
    RDB_ERR_OVERFLOW    = -9
};

enum rdb_art_kind {
    RDB_ART_NONE     = 0,
    RDB_ART_FOLDER   = 1, /* standalone image path at art_str_off */
    RDB_ART_EMBEDDED = 2, /* embedded in file at art_str_off [art_offset, +art_length) */
    RDB_ART_CACHE    = 3  /* RGB565 cache ID in art_offset, independent of album order */
};

enum rdb_codec {
    RDB_CODEC_UNKNOWN = 0,
    RDB_CODEC_MP3     = 1,
    RDB_CODEC_AAC     = 2,
    RDB_CODEC_ALAC    = 3,
    RDB_CODEC_FLAC    = 4,
    RDB_CODEC_WAV     = 5,
    RDB_CODEC_AIFF    = 6,
    RDB_CODEC_OGG     = 7,
    RDB_CODEC_OPUS    = 8
};

enum rdb_track_flags {
    RDB_TRACK_FLAG_LOSSLESS    = (1u << 0),
    RDB_TRACK_FLAG_COMPILATION = (1u << 1),
    RDB_TRACK_FLAG_AUDIOBOOK   = (1u << 2),
    RDB_TRACK_FLAG_PODCAST     = (1u << 3),
    RDB_TRACK_FLAG_SPOKEN      = RDB_TRACK_FLAG_AUDIOBOOK | RDB_TRACK_FLAG_PODCAST
};

enum rdb_album_flags {
    RDB_ALBUM_FLAG_COMPILATION = (1u << 0),
    RDB_ALBUM_FLAG_AUDIOBOOK   = RDB_TRACK_FLAG_AUDIOBOOK,
    RDB_ALBUM_FLAG_PODCAST     = RDB_TRACK_FLAG_PODCAST
};

/* --- On-disk structures (all naturally 4-byte aligned, no implicit padding) --- */

struct rdb_header {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size;
    uint32_t total_size;
    uint32_t crc32;
    uint32_t flags;

    uint32_t track_count;
    uint32_t album_artist_count;
    uint32_t artist_count;
    uint32_t album_count;
    uint32_t genre_count;
    uint32_t string_pool_size;

    uint32_t tracks_off;
    uint32_t album_artists_off;
    uint32_t artists_off;
    uint32_t albums_off;
    uint32_t genres_off;
    uint32_t album_tracks_off;
    uint32_t artist_tracks_off;
    uint32_t album_artist_albums_off;
    uint32_t genre_tracks_off;
    uint32_t title_order_off;
    uint32_t string_pool_off;
};

struct rdb_track {
    uint32_t path_off;
    uint32_t title_off;
    uint32_t artist_off;
    uint32_t album_artist_off;
    uint32_t album_off;
    uint32_t genre_off;

    uint32_t album_id;
    uint32_t album_artist_id;
    uint32_t artist_id;
    uint32_t genre_id;

    uint32_t duration_ms;
    uint32_t sample_rate;

    uint16_t disc_number;
    uint16_t track_number;
    uint16_t year;
    uint16_t bitrate_kbps;

    uint8_t bit_depth;
    uint8_t codec;
    uint8_t flags;
    uint8_t reserved;
};

struct rdb_album_artist {
    uint32_t name_off;
    uint32_t first_album;
    uint32_t album_count;
    uint32_t track_count;
};

struct rdb_artist {
    uint32_t name_off;
    uint32_t first_track_idx;
    uint32_t track_count;
};

struct rdb_album {
    uint32_t name_off;
    uint32_t album_artist_id;
    uint32_t first_track_idx;
    uint32_t track_count;

    uint32_t art_str_off;
    uint32_t art_offset;
    uint32_t art_length;

    uint16_t year;
    uint8_t art_kind;
    uint8_t flags;
};

struct rdb_genre {
    uint32_t name_off;
    uint32_t first_track_idx;
    uint32_t track_count;
};

_Static_assert(sizeof(struct rdb_header) == 92u, "rdb_header size mismatch");
_Static_assert(sizeof(struct rdb_track) == 60u, "rdb_track size mismatch");
_Static_assert(sizeof(struct rdb_album_artist) == 16u, "rdb_album_artist size mismatch");
_Static_assert(sizeof(struct rdb_artist) == 12u, "rdb_artist size mismatch");
_Static_assert(sizeof(struct rdb_album) == 32u, "rdb_album size mismatch");
_Static_assert(sizeof(struct rdb_genre) == 12u, "rdb_genre size mismatch");

/* --- Builder input & allocator --- */

typedef void *(*rdb_alloc_fn)(void *ctx, size_t size);
typedef void (*rdb_free_fn)(void *ctx, void *ptr);

struct rdb_allocator {
    rdb_alloc_fn alloc;
    rdb_free_fn free;
    void *ctx;
};

/*
 * Rockbox-compatible tag precedence for Album Artist resolution:
 * ALBUMARTIST / ALBUM ARTIST -> TPE2 -> aART -> ARTIST.
 */
struct rdb_artist_tags {
    const char *album_artist; /* Vorbis/APE ALBUMARTIST or ALBUM ARTIST */
    const char *tpe2;         /* ID3v2 TPE2 */
    const char *aart;         /* MP4 aART */
    const char *artist;       /* ARTIST / TPE1 / ©ART */
};

struct rdb_track_input {
    const char *path;
    const char *title;
    const char *artist;       /* Track artist */
    const char *album_artist; /* Real album artist (NULL/"" falls back to artist) */
    const char *album;
    const char *genre;

    uint32_t duration_ms;
    uint32_t sample_rate;

    uint16_t disc_number;
    uint16_t track_number;
    uint16_t year;
    uint16_t bitrate_kbps;

    uint8_t bit_depth;
    uint8_t codec;
    uint8_t flags;
    uint8_t art_kind; /* enum rdb_art_kind */

    const char *art_path; /* NULL/"" for EMBEDDED defaults to track path */
    uint32_t art_offset;
    uint32_t art_length;
    uint32_t published; /* spoken only: YYYYMMDD, zero if unknown */
};

/* --- Mounted zero-copy database handle --- */

struct rdb {
    const uint8_t *blob;
    uint32_t blob_size;

    uint32_t track_count;
    uint32_t album_artist_count;
    uint32_t artist_count;
    uint32_t album_count;
    uint32_t genre_count;
    uint32_t string_pool_size;

    const struct rdb_track *tracks;
    const struct rdb_album_artist *album_artists;
    const struct rdb_artist *artists;
    const struct rdb_album *albums;
    const struct rdb_genre *genres;

    const uint32_t *album_tracks;
    const uint32_t *artist_tracks;
    const uint32_t *album_artist_albums;
    const uint32_t *genre_tracks;
    const uint32_t *title_order;

    const char *string_pool;
};

/* --- Core API --- */

/*
 * Build a flat RDB1 binary blob from `tracks[0..track_count-1]`.
 * All scratch memory is allocated and freed via `alloc`.
 * On RDB_OK, `*out_blob` (allocated via `alloc`) and `*out_size` hold the
 * serialized database; caller frees `*out_blob` via `alloc->free`.
 */
enum rdb_status renew_db_build(const struct rdb_track_input *tracks,
                               uint32_t track_count,
                               const struct rdb_allocator *alloc,
                               uint8_t **out_blob,
                               size_t *out_size);

/*
 * Validate and mount an RDB1 binary blob in-place with zero allocations.
 * `blob` must be 4-byte aligned and remain valid while `db` is used.
 */
enum rdb_status renew_db_mount(struct rdb *db, const void *blob, size_t blob_size);

/* A sequential source may reuse all of its storage on the next call. NULL
 * aborts the build. Inherit explicit CACHE IDs by album and album artist;
 * source file locators do not prove a cache entry exists. */
typedef const struct rdb_track_input *(*rdb_source_fn)(void *context, uint32_t index);
enum rdb_status renew_db_build_stream(rdb_source_fn read_track, void *context,
                                      uint32_t track_count, const struct rdb *artwork,
                                      const struct rdb_allocator *alloc,
                                      uint8_t **out_blob, size_t *out_size);

/* Resolve Album Artist following Rockbox tag precedence. Never returns NULL. */
const char *rdb_resolve_album_artist(const char *album_artist, const char *artist);
const char *rdb_resolve_album_artist_tags(const struct rdb_artist_tags *tags);

/* Utilities */
uint32_t rdb_crc32(const void *data, size_t len);
/* Advance over one UTF-8 character with the same folding as the database.
 * An invalid byte advances by one and sorts above all Unicode code points. */
uint32_t rdb_fold_next(const char **p);
int rdb_strcasecmp_utf8(const char *a, const char *b);
/* Playlist keys only: compose decomposed filenames without changing stored paths. */
uint32_t rdb_path_hash(const char *path);
bool rdb_path_equal(const char *a, const char *b);

/* --- O(1) inline query helpers --- */

/* Spoken RDB1 rows use the bitrate, bit depth and reserved bytes for the
 * publication date, least significant first. Music rows remain unchanged. */
static inline uint32_t rdb_published(const struct rdb_track *track)
{
    if (!track || !(track->flags & RDB_TRACK_FLAG_SPOKEN))
        return 0;
    return track->bitrate_kbps | ((uint32_t)track->bit_depth << 16) |
           ((uint32_t)track->reserved << 24);
}

static inline const char *rdb_str(const struct rdb *db, uint32_t off)
{
    if (!db || !db->string_pool || off >= db->string_pool_size) {
        return "";
    }
    return db->string_pool + off;
}

static inline const struct rdb_track *rdb_get_track(const struct rdb *db,
                                                    uint32_t track_id)
{
    if (!db || track_id >= db->track_count) {
        return NULL;
    }
    return &db->tracks[track_id];
}

static inline const struct rdb_album_artist *
rdb_get_album_artist(const struct rdb *db, uint32_t aa_id)
{
    if (!db || aa_id >= db->album_artist_count) {
        return NULL;
    }
    return &db->album_artists[aa_id];
}

static inline const struct rdb_artist *rdb_get_artist(const struct rdb *db,
                                                      uint32_t artist_id)
{
    if (!db || artist_id >= db->artist_count) {
        return NULL;
    }
    return &db->artists[artist_id];
}

static inline const struct rdb_album *rdb_get_album(const struct rdb *db,
                                                    uint32_t album_id)
{
    if (!db || album_id >= db->album_count) {
        return NULL;
    }
    return &db->albums[album_id];
}

static inline const struct rdb_genre *rdb_get_genre(const struct rdb *db,
                                                    uint32_t genre_id)
{
    if (!db || genre_id >= db->genre_count) {
        return NULL;
    }
    return &db->genres[genre_id];
}

static inline uint32_t rdb_album_track_id(const struct rdb *db,
                                          uint32_t album_id,
                                          uint32_t idx)
{
    if (!db || album_id >= db->album_count) {
        return RDB_INVALID_ID;
    }
    const struct rdb_album *al = &db->albums[album_id];
    if (idx >= al->track_count) {
        return RDB_INVALID_ID;
    }
    return db->album_tracks[al->first_track_idx + idx];
}

static inline uint32_t rdb_album_artist_album_id(const struct rdb *db,
                                                 uint32_t aa_id,
                                                 uint32_t idx)
{
    if (!db || aa_id >= db->album_artist_count) {
        return RDB_INVALID_ID;
    }
    const struct rdb_album_artist *aa = &db->album_artists[aa_id];
    if (idx >= aa->album_count) {
        return RDB_INVALID_ID;
    }
    return db->album_artist_albums[aa->first_album + idx];
}

static inline uint32_t rdb_artist_track_id(const struct rdb *db,
                                           uint32_t artist_id,
                                           uint32_t idx)
{
    if (!db || artist_id >= db->artist_count) {
        return RDB_INVALID_ID;
    }
    const struct rdb_artist *ar = &db->artists[artist_id];
    if (idx >= ar->track_count) {
        return RDB_INVALID_ID;
    }
    return db->artist_tracks[ar->first_track_idx + idx];
}

static inline uint32_t rdb_genre_track_id(const struct rdb *db,
                                          uint32_t genre_id,
                                          uint32_t idx)
{
    if (!db || genre_id >= db->genre_count) {
        return RDB_INVALID_ID;
    }
    const struct rdb_genre *g = &db->genres[genre_id];
    if (idx >= g->track_count) {
        return RDB_INVALID_ID;
    }
    return db->genre_tracks[g->first_track_idx + idx];
}

static inline uint32_t rdb_title_order_track_id(const struct rdb *db, uint32_t idx)
{
    if (!db || idx >= db->track_count) {
        return RDB_INVALID_ID;
    }
    return db->title_order[idx];
}

#ifdef __cplusplus
}
#endif

#endif /* RENEW_DB_H */
