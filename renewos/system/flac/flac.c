/* SPDX-License-Identifier: GPL-3.0-only */

/* FLAC streams for the decoder in libffmpegFLAC. The framer finds a frame's
 * end at the next header: one that passes its CRC-8, matches STREAMINFO and
 * follows the frame in sample number, which a sync pattern inside frame
 * data all but never does. The decoder checks each frame's CRC-16 and mutes
 * a frame that fails it, as libFLAC does. A seek brackets the
 * target with the SEEKTABLE's points, then probes the file where the sample
 * numbers found so far put the target, and walks the last frames by their
 * headers, each checked by its CRC-8. The frame header rules follow the
 * FLAC format specification (RFC 9639).
 *
 * Based on morgenman/repriseos-with-more-codecs payload/codecs/flac_source.c
 * (fca3a74) by morgenman. */

#include "flac.h"
#include <string.h>

enum {
    STREAMINFO = 0,
    SEEKTABLE = 3,
    ID3_BYTES = 10,
    SEEKPOINT_BYTES = 18,
    SCAN_BYTES = 4096,
    PROBES_MAX = 32,
    SEEK_BYTES = 2 << 20, /* all seek reads including table and window overlap */
};

static void quiet(void)
{
}

static uint32_t be(const uint8_t *at, int bytes)
{
    uint32_t value = 0;
    while (bytes--)
        value = value << 8 | *at++;
    return value;
}

/* The file length is known. Short data inside it is an I/O failure,
 * unlike a metadata block or seek point that extends beyond the file. */
static int read_exact(const struct flac_io *io, uint64_t at, void *out, uint32_t bytes)
{
    if (at > io->size || bytes > io->size - at)
        return FLAC_UNPLAYABLE;
    return io->read(io->context, at, out, bytes) == bytes ? 0 : FLAC_IO_ERROR;
}

/* The index of the first 0xff byte in at[0..bytes), or bytes: a word at a
 * time once aligned, as frame data holds few of them. */
static uint32_t find_ff(const uint8_t *at, uint32_t bytes)
{
    typedef uint32_t __attribute__((may_alias)) word_t;
    uint32_t i = 0;
    while (i < bytes && ((uintptr_t)(at + i) & 3))
        if (at[i++] == 0xff)
            return i - 1;
    for (; i + 4 <= bytes; i += 4) {
        uint32_t word = ~*(const word_t *)(at + i); /* a 0xff byte is a zero byte */
        if ((word - 0x01010101u) & ~word & 0x80808080u)
            break;
    }
    while (i < bytes && at[i] != 0xff)
        i++;
    return i;
}

/* The frame header at `at`, `bytes` long at most. Returns 1 with its first
 * sample, block size and length for a valid header of this stream, else 0. */
static int parse_header(const struct flac_info *info, const uint8_t *at, uint32_t bytes,
                        struct flac_header *out)
{
    return shared_flac_header(at, bytes, info->rate, info->channels, info->bps,
                              info->min_blocksize, info->max_blocksize, &out->sample,
                              &out->blocksize, &out->bytes);
}

/* ---- the framer ---- */

enum search { FIRST_HEADER, TARGET_FRAME, LAST_HEADER };

/* Header starts in [offset, limit). Keep enough lookahead for a header
 * crossing a window or probe boundary. Never scan a partial read: a
 * missing header can narrow a bracket, a failed read cannot. */
static int find_header(const struct flac *flac, uint64_t offset, uint64_t limit,
                       enum search mode, uint64_t target, uint32_t *budget,
                       uint64_t *at, struct flac_header *out)
{
    uint8_t window[SCAN_BYTES];
    int found = 0;
    while (offset < limit) {
        uint64_t remain = flac->io.size - offset;
        uint32_t starts = SCAN_BYTES - (SHARED_FLAC_HEADER_MAX - 1);
        if (starts > limit - offset)
            starts = (uint32_t)(limit - offset);
        uint32_t bytes = starts + SHARED_FLAC_HEADER_MAX - 1;
        if (bytes > remain)
            bytes = (uint32_t)remain;
        if (bytes > *budget)
            return FLAC_UNPLAYABLE;
        *budget -= bytes;
        int result = read_exact(&flac->io, offset, window, bytes);
        if (result)
            return result;
        for (uint32_t i = 0; i < starts;) {
            i += find_ff(window + i, starts - i);
            if (i == starts)
                break;
            struct flac_header h;
            if (!parse_header(&flac->info, window + i, bytes - i, &h) ||
                h.bytes + 4 > remain - i ||
                (flac->info.samples && h.sample + h.blocksize > flac->info.samples)) {
                i++;
                continue;
            }
            if (mode == TARGET_FRAME) {
                if (h.sample > target)
                    return 0;
                if (target >= h.sample + h.blocksize) {
                    i += h.bytes;
                    continue;
                }
            }
            *at = offset + i;
            *out = h;
            if (mode != LAST_HEADER)
                return 1;
            found = 1;
            i += h.bytes;
        }
        offset += starts;
    }
    return found;
}

static int length_from_end(struct flac *flac)
{
    uint64_t at, from = flac->info.first_frame, end = flac->io.size;
    if (end - from > SHARED_FLAC_TAIL_BYTES)
        from = end - SHARED_FLAC_TAIL_BYTES;
    uint32_t budget = SHARED_FLAC_TAIL_BYTES + SCAN_BYTES; /* window overlap */
    struct flac_header last;
    int result = find_header(flac, from, end, LAST_HEADER, 0, &budget, &at, &last);
    if (result <= 0)
        return result ? result : FLAC_UNPLAYABLE;
    flac->info.samples = last.sample + last.blocksize;
    return 0;
}

struct recovery {
    const struct flac_io *io;
    uint8_t window[SHARED_FLAC_RECOVERY_WINDOW];
};

static const uint8_t *recovery_view(void *context, uint64_t at, uint32_t bytes)
{
    struct recovery *r = context;
    return read_exact(r->io, at, r->window, bytes) ? 0 : r->window;
}

static int recover_audio(const struct flac_io *io, struct flac_info *f, uint64_t from)
{
    struct recovery r;
    r.io = io;
    int result = shared_flac_recover(recovery_view, &r, from, io->size, f->rate, f->channels,
                                     f->bps, f->min_blocksize, f->max_blocksize, f->max_framesize,
                                     f->samples, &f->first_frame);
    return result > 0 ? 0 : result < 0 ? FLAC_IO_ERROR : FLAC_UNPLAYABLE;
}

static int read_info(const struct flac_io *io, struct flac_info *f)
{
    uint8_t head[SHARED_FLAC_STREAMINFO_BYTES];
    uint64_t offset = 4;
    int result = read_exact(io, 0, head, ID3_BYTES);
    if (result)
        return result;
    if (!memcmp(head, "ID3", 3)) {
        if (head[3] == 0xff || head[4] == 0xff ||
            (head[6] | head[7] | head[8] | head[9]) & 0x80)
            return FLAC_UNPLAYABLE;
        uint32_t size = (uint32_t)head[6] << 21 | head[7] << 14 | head[8] << 7 | head[9];
        uint32_t marker = ID3_BYTES + size + (head[5] & 0x10 ? ID3_BYTES : 0);
        result = read_exact(io, marker, head, 4);
        if (result)
            return result;
        offset += marker;
    }
    if (memcmp(head, "fLaC", 4))
        return FLAC_UNPLAYABLE;
    for (unsigned n = 0; n < SHARED_FLAC_METADATA_MAX; n++) {
        result = read_exact(io, offset, head, 4);
        if (result)
            return result;
        uint32_t type = head[0] & 0x7f, last = head[0] & 0x80, bytes = be(head + 1, 3);
        offset += 4;
        if (bytes >= io->size - offset || type == 127 || (n && type == STREAMINFO))
            return n ? recover_audio(io, f, offset - 4) : FLAC_UNPLAYABLE;
        if (!n) {
            if (type != STREAMINFO || bytes != SHARED_FLAC_STREAMINFO_BYTES)
                return FLAC_UNPLAYABLE;
            result = read_exact(io, offset, head, bytes);
            if (result)
                return result;
            f->min_blocksize = (uint16_t)be(head, 2);
            f->max_blocksize = (uint16_t)be(head + 2, 2);
            f->min_framesize = be(head + 4, 3);
            f->max_framesize = be(head + 7, 3);
            f->rate = be(head + 10, 3) >> 4;
            f->channels = (uint8_t)((head[12] >> 1 & 7) + 1);
            f->bps = (uint8_t)(((head[12] & 1) << 4 | head[13] >> 4) + 1);
            f->samples = (uint64_t)(head[13] & 15) << 32 | be(head + 14, 4);
            if (!shared_flac_supported(f->rate, f->channels, f->bps, f->min_blocksize,
                                       f->max_blocksize, f->max_framesize))
                return FLAC_UNPLAYABLE;
            if (f->min_framesize > SHARED_FLAC_FRAME_MAX ||
                (f->max_framesize && f->min_framesize > f->max_framesize))
                f->min_framesize = 0;
        } else if (type == SEEKTABLE && !f->seektable && !(bytes % SEEKPOINT_BYTES)) {
            f->seektable = offset;
            f->seekpoints = bytes / SEEKPOINT_BYTES;
        }
        offset += bytes;
        if (last) {
            f->first_frame = offset;
            return 0;
        }
    }
    return FLAC_UNPLAYABLE;
}

int flac_open(struct flac *flac, const struct flac_io *io)
{
    memset(flac, 0, sizeof *flac);
    flac->io = *io;
    int result = read_info(io, &flac->info);
    if (result || flac->info.samples)
        return result;
    return length_from_end(flac);
}

/* Drops bytes before the next sync pattern when data[0] holds no header:
 * without one, a tail that may hold the start of a header stays, or at the
 * file's end everything goes. */
static void resync(uint8_t *data, uint32_t bytes, int at_end, struct codec_chunk *out)
{
    uint32_t i = 1;
    while (i + 1 < bytes) {
        i += find_ff(data + i, bytes - 1 - i);
        if (i + 1 < bytes && (data[i + 1] & 0xfe) == 0xf8)
            break;
        i++;
    }
    if (i + 1 < bytes)
        out->consumed = i;
    else if (at_end)
        out->consumed = bytes;
    else
        out->consumed = bytes > SHARED_FLAC_HEADER_MAX ? bytes - SHARED_FLAC_HEADER_MAX : 0;
}

/* Sets the scan on the frame whose header is at `offset`: the next header
 * lies past this one and the CRC-16, and no nearer than the shortest frame. */
static void scan_from(struct flac *flac, uint64_t offset, const struct flac_header *header)
{
    flac->scan.offset = offset;
    flac->scan.header = *header;
    flac->scan.known = 1;
    flac->scan.at = header->bytes + 2;
    if (flac->scan.at < flac->info.min_framesize)
        flac->scan.at = flac->info.min_framesize;
}

/* The frame under `header`, the first `bytes` at hand, as the chunk. */
static int frame_out(const struct flac_header *header, uint32_t bytes, struct codec_chunk *out)
{
    out->start = 0;
    out->bytes = out->consumed = bytes;
    out->frame = header->sample;
    out->frames = header->blocksize;
    return 1;
}

int flac_next(struct flac *flac, uint8_t *data, uint32_t bytes, uint64_t offset,
              struct codec_chunk *out)
{
    const struct flac_info *info = &flac->info;
    /* The metadata is dropped: the decoder reads it at start. */
    if (offset < info->first_frame) {
        uint64_t left = info->first_frame - offset;
        out->consumed = left < bytes ? (uint32_t)left : bytes;
        return 0;
    }
    int at_end = offset + bytes >= flac->io.size;
    if (!flac->scan.known || flac->scan.offset != offset) {
        if (!parse_header(info, data, bytes, &flac->scan.header)) {
            resync(data, bytes, at_end, out);
            return 0;
        }
        scan_from(flac, offset, &flac->scan.header);
    }
    const struct flac_header *first = &flac->scan.header;
    uint32_t longest = info->max_framesize ? info->max_framesize + SHARED_FLAC_HEADER_MAX
                                           : SHARED_FLAC_FRAME_MAX;
    uint64_t want = first->sample + first->blocksize;
    /* The stream's last frame has no header after it: it ends at the file's
     * end or after the longest frame, whichever comes first. The decoder
     * stops at its CRC-16, so a trailing tag does no harm. */
    if (want == info->samples) {
        if (bytes < longest && !at_end) {
            out->consumed = 0;
            return 0;
        }
        flac->scan.known = 0;
        return frame_out(first, bytes < longest ? bytes : longest, out);
    }
    uint32_t i = flac->scan.at;
    while (i + 1 < bytes) {
        i += find_ff(data + i, bytes - 1 - i);
        if (i + 1 >= bytes)
            break;
        if ((data[i + 1] & 0xfe) == 0xf8) {
            struct flac_header next;
            if (bytes - i < SHARED_FLAC_HEADER_MAX && !at_end)
                break; /* the candidate may run past the bytes at hand */
            if (parse_header(info, data + i, bytes - i, &next) && next.sample == want) {
                frame_out(first, i, out);
                scan_from(flac, offset + i, &next); /* the next call starts here */
                return 1;
            }
        }
        if (i > longest)
            break;
        i++;
    }
    if (i > longest) {
        out->consumed = 1; /* a false sync at the start */
        flac->scan.known = 0;
        return 0;
    }
    if (at_end) {
        /* A frame that no header follows before the file's end, as in a
         * file cut short, runs to the end. */
        flac->scan.known = 0;
        return frame_out(first, bytes, out);
    }
    flac->scan.at = i;
    out->consumed = 0;
    return 0;
}

struct bound {
    uint64_t offset, sample;
    uint32_t blocksize;
};

/* Seek points are hints, not evidence of a frame. Ignore a broken table
 * rather than allow a wrapped offset or reordered pair into the search. */
static int bracket(const struct flac *flac, uint64_t target, uint32_t *budget,
                   struct bound *low, struct bound *high)
{
    const struct flac_info *info = &flac->info;
    uint32_t lo = 0, hi = info->seekpoints;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint8_t point[SEEKPOINT_BYTES];
        if (*budget < sizeof point)
            return FLAC_UNPLAYABLE;
        *budget -= sizeof point;
        int result = read_exact(&flac->io, info->seektable + (uint64_t)mid * SEEKPOINT_BYTES,
                                point, sizeof point);
        if (result)
            return result;
        uint64_t sample = (uint64_t)be(point, 4) << 32 | be(point + 4, 4);
        if (sample == UINT64_MAX) {
            hi = mid; /* trailing placeholder */
            continue;
        }
        uint64_t relative = (uint64_t)be(point + 8, 4) << 32 | be(point + 12, 4);
        uint32_t count = be(point + 16, 2);
        if (!count || count > info->max_blocksize || sample < low->sample ||
            sample >= high->sample || count > high->sample - sample ||
            relative >= high->offset - info->first_frame ||
            (relative == 0) != (sample == 0))
            return 0;
        struct bound p = {info->first_frame + relative, sample, count};
        if (p.offset < low->offset || (p.offset == low->offset && sample != low->sample))
            return 0;
        if (sample > target) {
            *high = p;
            hi = mid;
        } else {
            *low = p;
            if (target < sample + count)
                break;
            lo = mid + 1;
        }
    }
    /* Validate only the selected points, not a random disk read per entry. */
    for (unsigned i = 0; i < 2; i++) {
        const struct bound *b = i ? high : low;
        if (!b->blocksize)
            continue;
        uint64_t at;
        struct flac_header h;
        int result = find_header(flac, b->offset, b->offset + 1, FIRST_HEADER, 0,
                                 budget, &at, &h);
        if (result <= 0)
            return result;
        if (h.sample != b->sample || h.blocksize != b->blocksize)
            return 0;
    }
    return 1;
}

/* Only report a frame whose checked header covers the requested sample.
 * Probe at most one maximum frame plus header lookahead, then walk the
 * final two frames (or one disk window for very short frames). */
int flac_seek(struct flac *flac, uint64_t frame, uint64_t *offset, uint64_t *start)
{
    const struct flac_info *info = &flac->info;
    if (!info->samples || info->first_frame >= flac->io.size)
        return FLAC_UNPLAYABLE;
    if (frame >= info->samples)
        frame = info->samples - 1;
    uint32_t budget = SEEK_BYTES;
    struct bound low = {info->first_frame, 0, 0}, high = {flac->io.size, info->samples, 0};
    if (info->seekpoints && frame >= info->min_blocksize) {
        int result = bracket(flac, frame, &budget, &low, &high);
        if (result < 0)
            return result;
        if (!result) {
            low = (struct bound){info->first_frame, 0, 0};
            high = (struct bound){flac->io.size, info->samples, 0};
        } else if (frame < low.sample + low.blocksize) {
            *offset = low.offset;
            *start = low.sample;
            return 0;
        }
    }
    uint32_t longest = info->max_framesize ? info->max_framesize : SHARED_FLAC_FRAME_MAX;
    uint32_t window = longest < SCAN_BYTES / 2 ? SCAN_BYTES : 2u * longest;
    int bisect = 0;
    for (unsigned probes = 0; probes < PROBES_MAX; probes++) {
        uint64_t span = high.offset - low.offset;
        int walk = span <= window || frame < info->min_blocksize;
        uint64_t guess = low.offset;
        if (!walk) {
            /* Fixed point interpolation; fall back to the middle when a
             * variable-rate stream leaves most of the bracket intact. */
            uint64_t num = frame - low.sample, den = high.sample - low.sample;
            while (den > 0xffff) {
                num >>= 1;
                den >>= 1;
            }
            uint32_t ratio = bisect ? 32768 : ((uint32_t)num << 16) / (uint32_t)den;
            uint64_t delta = (span >> 16) * ratio + (((span & 65535) * ratio) >> 16);
            if (delta < window / 2)
                delta = window / 2;
            if (delta > span - window / 2)
                delta = span - window / 2;
            guess += delta;
        }
        uint64_t limit = walk ? high.offset : guess + longest;
        if (frame < info->min_blocksize)
            limit = low.offset + 1;
        uint64_t at;
        struct flac_header h;
        int result = find_header(flac, guess, limit, walk ? TARGET_FRAME : FIRST_HEADER,
                                 frame, &budget, &at, &h);
        /* A trailing tag can be longer than many silent frames. Only at
         * the unverified upper end, recover the real last frame once. */
        if (!result && !walk && high.offset == flac->io.size &&
            high.offset - guess <= SHARED_FLAC_TAIL_BYTES) {
            uint64_t from = span > SHARED_FLAC_TAIL_BYTES
                                ? high.offset - SHARED_FLAC_TAIL_BYTES : low.offset;
            result = find_header(flac, from, high.offset, TARGET_FRAME, info->samples - 1,
                                 &budget, &at, &h);
        }
        if (result <= 0)
            return result ? result : FLAC_UNPLAYABLE;
        if (h.sample < low.sample || h.sample + h.blocksize > high.sample) {
            return FLAC_UNPLAYABLE;
        } else if (h.sample > frame) {
            high = (struct bound){at, h.sample, h.blocksize};
        } else if (frame < h.sample + h.blocksize) {
            *offset = at;
            *start = h.sample;
            return 0;
        } else {
            low = (struct bound){at, h.sample, h.blocksize};
        }
        bisect = high.offset - low.offset > span - span / 4;
    }
    return FLAC_UNPLAYABLE;
}

/* ---- the decoder ---- */

int flac_decoder_init(struct flac_decoder *d, const struct flac_info *info,
                      void *(*alloc)(void *context, uint32_t bytes), void *context)
{
    FLACContext *c = &d->context;
    memset(d, 0, sizeof *d);
    d->info = *info;
    c->min_blocksize = info->min_blocksize;
    c->max_blocksize = info->max_blocksize;
    c->samplerate = (int)info->rate;
    c->channels = info->channels;
    c->bps = c->stream_bps = info->bps;
    for (int i = 0; i < c->channels; i++) {
        c->decoded[i] = alloc(context, (uint32_t)info->max_blocksize * sizeof(int32_t));
        if (!c->decoded[i])
            return FLAC_NO_MEMORY;
    }
    if (info->bps == 32 && info->channels == 2) {
        c->side = alloc(context, (uint32_t)info->max_blocksize * sizeof(int64_t));
        if (!c->side)
            return FLAC_NO_MEMORY;
    }
    return 0;
}

int flac_decode(struct flac_decoder *d, const uint8_t *chunk, uint32_t bytes, int32_t **planes)
{
    FLACContext *c = &d->context;
    struct flac_header header;
    if (!parse_header(&d->info, chunk, bytes, &header))
        return -1;
    /* A frame whose body the decoder cannot read, or whose CRC-16 over
     * everything before it fails, comes out as silence of its length: the
     * stream keeps its timing. */
    int damaged = flac_decode_frame(c, (uint8_t *)chunk, (int)bytes, quiet) ||
                  (uint32_t)c->framesize > bytes;
    if (!damaged) {
        uint32_t frame_bytes = (uint32_t)c->framesize - 2;
        damaged = flac_crc16(chunk, frame_bytes) != be(chunk + frame_bytes, 2);
    }
    for (int i = 0; i < c->channels; i++) {
        if (damaged)
            memset(c->decoded[i], 0, header.blocksize * sizeof(int32_t));
        planes[i] = c->decoded[i];
    }
    return (int)header.blocksize;
}
