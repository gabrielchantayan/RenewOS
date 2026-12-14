/* SPDX-License-Identifier: GPL-3.0-only */
#include "ogg_audio.h"
#include "rv_libc.h"

enum { HEADER_MAX = 27 + 255, PAGE_MAX = HEADER_MAX + 255 * 255 };

static int checksum(const uint8_t *data, uint32_t n);

struct stream {
    struct ogg_headers headers;
    struct codec_stream *file;
    uint64_t size, first, frames;
    uint32_t serial, first_sequence;
    int io_error;
    /* The cache can end between any two packets, including mid-page. */
    uint64_t frame;
    uint32_t sequence;
    struct shared_ogg_page page;
    uint8_t laces[255], index, skip;
    uint8_t search[1024];
};

static int read_at(struct stream *s, uint64_t off, void *buf, uint32_t n)
{
    if (off > s->size || n > s->size - off)
        return 0;
    if (codec_read(s->file, off, buf, n) == n)
        return 1;
    s->io_error = 1;
    return 0;
}

static int page_at(struct stream *s, uint64_t off, uint8_t *header, struct shared_ogg_page *p)
{
    uint32_t n = s->size - off < HEADER_MAX ? (uint32_t)(s->size - off) : HEADER_MAX;
    return read_at(s, off, header, n) && shared_ogg_page(header, n, p) == 1 &&
           p->bytes <= s->size - off && p->segments;
}

/* Look for the next page in a bounded interval, never buffering a whole
 * audio page. Used only for the final granule and logarithmic seeks. */
static int find_page(struct stream *s, uint64_t *at, uint64_t end, int eos,
                     uint8_t *header, struct shared_ogg_page *p)
{
    if (end - *at > PAGE_MAX)
        end = *at + PAGE_MAX;
    while (*at < end) {
        uint32_t n = s->size - *at < sizeof s->search ? (uint32_t)(s->size - *at) : sizeof s->search;
        if (n < 27 || !read_at(s, *at, s->search, n))
            return 0;
        for (uint32_t i = 0; i + 3 < n && *at < end; i++, (*at)++) {
            if (s->search[i] == 'O' && shared_ogg_le32(s->search + i) == 0x5367674f &&
                page_at(s, *at, header, p) && p->serial == s->serial && !(p->flags & 2) &&
                (!eos || ((p->flags & 4) && *at + p->bytes == s->size)))
                return 1;
        }
    }
    return 0;
}

/* Comments may contain many megabytes of artwork. Read only the signature
 * and lacing tables. Retain the identification and Vorbis setup packets so
 * a sleeping disk need not be touched by decoder.start. */
static int headers(struct stream *s, int opus)
{
    uint8_t h[HEADER_MAX];
    struct shared_ogg_page p;
    struct ogg_headers *a = &s->headers;
    if (!page_at(s, 0, h, &p) || p.flags != 2 || p.sequence || p.granule || p.segments != 1 ||
        h[27] > sizeof a->id || !checksum(h, p.bytes) ||
        !shared_ogg_identify(h + 28, h[27], &a->info))
        return 0;
    if (a->info.opus != opus)
        return -1; /* Let the other mapping claim this container. */
    memcpy(a->id, h + 28, h[27]);
    s->serial = p.serial;
    uint64_t at = p.bytes;
    uint32_t sequence = 1, used = 0;
    int setup = 0, done = 0;
    while (!done) {
        if (sequence >= SHARED_OGG_HEADER_PAGES || !page_at(s, at, h, &p) ||
            p.serial != s->serial || p.sequence != sequence++ || p.flags != (used != 0))
            return 0;
        uint64_t body = at + 27 + p.segments;
        unsigned i = 0;
        while (i < p.segments) {
            uint32_t n = 0;
            do {
                n += h[27 + i++];
            } while (h[26 + i] == 255 && i < p.segments);
            int complete = h[26 + i] != 255;
            if (setup) {
                if (n > SHARED_OGG_SETUP_MAX - used)
                    return 0;
                if (!used) {
                    if (n < 7)
                        return 0;
                    a->setup = rv_alloc(ogg_self, complete ? n : SHARED_OGG_SETUP_MAX);
                    if (!a->setup)
                        return -1;
                }
                if (!read_at(s, body, a->setup + used, n))
                    return 0;
                a->setup_bytes += n;
            } else {
                uint8_t magic[8];
                uint32_t bytes = opus ? 8 : 7;
                if (n > SHARED_OGG_COMMENT_MAX - used ||
                    (!used && (n < bytes || !read_at(s, body, magic, bytes) ||
                               memcmp(magic, opus ? "OpusTags" : "\003vorbis", bytes))))
                    return 0;
            }
            body += n;
            used += n;
            if (complete) {
                used = 0;
                if (opus || setup) {
                    if (i != p.segments || (setup && memcmp(a->setup, "\005vorbis", 7)))
                        return 0;
                    done = 1;
                }
                setup = 1;
            }
        }
        at += p.bytes;
    }
    s->first = at;
    s->sequence = s->first_sequence = sequence;
    if (s->size - at > PAGE_MAX)
        at = s->size - PAGE_MAX;
    if (!find_page(s, &at, s->size, 1, h, &p) || p.sequence < sequence ||
        h[26 + p.segments] == 255 || p.granule <= a->info.preskip)
        return 0;
    s->frames = p.granule - a->info.preskip;
    return s->frames <= (uint64_t)UINT32_MAX * a->info.rate / 1000;
}

static void close_stream(void *state)
{
    struct stream *s = state;
    rv_free(ogg_self, s->headers.setup);
    rv_free(ogg_self, s);
}

static enum codec_open_result open_stream(struct codec_stream *file, struct codec_format *format,
                                          void **state, int opus)
{
    struct stream *s = rv_alloc(ogg_self, sizeof *s);
    if (!s)
        return CODEC_OPEN_APPLE;
    s->file = file;
    s->size = codec_file_size(file);
    int ok = headers(s, opus);
    if (ok != 1) {
        int pass = ok < 0 || s->io_error;
        close_stream(s);
        return pass ? CODEC_OPEN_APPLE : CODEC_OPEN_REFUSED;
    }
    const struct shared_ogg_info *info = &s->headers.info;
    uint32_t max = opus ? OPUS_FRAMES : 1u << ((s->headers.id[28] >> 4) - 1);
    *format = (struct codec_format){.rate = info->rate, .frames = s->frames,
        .channels = info->channels, .depth = opus ? 16 : 25, .bits = opus ? 16 : 25,
        .preroll = opus ? 4800 : max, .chunk_frames_max = max};
    *state = s;
    return CODEC_OPEN_STARTED;
}

static enum codec_open_result open_opus(struct codec_stream *f, struct codec_format *a, void **s)
{
    return open_stream(f, a, s, 1);
}

static enum codec_open_result open_vorbis(struct codec_stream *f, struct codec_format *a, void **s)
{
    return open_stream(f, a, s, 0);
}

/* A granule is the end of the last packet completed on its page. Start
 * there, decoding that packet once to prime Vorbis overlap/add or Opus
 * prediction. If the packet itself started earlier, pick an earlier page. */
static int seek(void *state, uint64_t frame, uint64_t *offset, uint64_t *start)
{
    struct stream *s = state;
    uint64_t lo = s->first, hi = s->size, best = lo, pos = 0;
    uint32_t sequence = s->first_sequence;
    uint8_t skip = 0;
    s->io_error = 0;
    while (frame && lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2, at = mid;
        uint8_t h[HEADER_MAX];
        struct shared_ogg_page p;
        if (!find_page(s, &at, hi, 0, h, &p) || p.granule > frame + s->headers.info.preskip) {
            if (s->io_error)
                return -1;
            hi = mid;
            continue;
        }
        unsigned i = p.segments;
        while (i && h[26 + i] == 255)
            i--;
        if (i)
            i--;
        while (i && h[26 + i] == 255)
            i--;
        if ((!i && (p.flags & 1)) || p.granule <= s->headers.info.preskip) {
            hi = mid;
            continue;
        }
        best = at;
        pos = p.granule - s->headers.info.preskip;
        sequence = p.sequence;
        skip = (uint8_t)i;
        lo = at + p.bytes;
    }
    *offset = best;
    *start = s->frame = pos;
    s->sequence = sequence;
    s->skip = skip;
    s->index = s->page.segments = 0;
    return 0;
}

/* A 16-entry table for the non-reflected Ogg CRC-32. */
static int checksum(const uint8_t *data, uint32_t n)
{
    static const uint32_t table[] = {
        0, 0x04c11db7, 0x09823b6e, 0x0d4326d9, 0x130476dc, 0x17c56b6b, 0x1a864db2, 0x1e475005,
        0x2608edb8, 0x22c9f00f, 0x2f8ad6d6, 0x2b4bcb61, 0x350c9b64, 0x31cd86d3, 0x3c8ea00a, 0x384fbdbd,
    };
    uint32_t crc = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (i < 22 || i >= 26)
            crc ^= (uint32_t)data[i] << 24;
        crc = (crc << 4) ^ table[crc >> 28];
        crc = (crc << 4) ^ table[crc >> 28];
    }
    return crc == shared_ogg_le32(data + 22);
}

/* Only commit state once the complete packet is available: the codec may
 * retry from the same offset after a group read or in a fresh cache block. */
static int next(void *state, uint8_t *data, uint32_t bytes, uint64_t offset, struct codec_chunk *out)
{
    struct stream *s = state;
    struct shared_ogg_page p = s->page;
    const uint8_t *laces = s->laces;
    uint32_t seq = s->sequence, i = s->index, used = 0, first = 0, total = 0, start = 0;
    if (!bytes)
        return 0;
    for (;;) {
        if (i == p.segments) {
            int have = shared_ogg_page(data + used, bytes - used, &p);
            if (have < 0 || (have && (!p.segments || p.serial != s->serial || p.sequence != seq ||
                (p.flags & 2) || (!s->skip && (p.flags & 1) != (total != 0)) ||
                p.bytes > s->size - offset - used)))
                return -1;
            if (!have || p.bytes > bytes - used)
                return 0;
            if (!checksum(data + used, p.bytes))
                return -1;
            seq++;
            laces = data + used + 27;
            used += 27 + p.segments;
            i = 0;
            if (!total) {
                if (s->skip >= p.segments)
                    return -1;
                while (i < s->skip)
                    used += laces[i++];
                start = used;
            }
        }
        uint32_t n = 0;
        do {
            n += laces[i++];
        } while (laces[i - 1] == 255 && i < p.segments);
        if (n > bytes - used)
            return 0;
        if (!total)
            first = n;
        used += n;
        total += n;
        if (used > CODEC_CHUNK_MAX || !total)
            return -1;
        if (laces[i - 1] != 255)
            break;
    }
    out->frame = s->frame;
    out->frames = 0;
    out->start = start;
    out->bytes = total;
    out->consumed = used;
    unsigned end = p.segments;
    while (end > i && laces[end - 1] == 255)
        end--;
    if (end == i) {
        uint16_t preskip = s->headers.info.preskip;
        uint64_t frame = p.granule > preskip ? p.granule - preskip : 0;
        if (frame < s->frame || frame > s->frames || frame - s->frame > UINT32_MAX)
            return -1;
        out->frames = (uint32_t)(frame - s->frame);
        s->frame = frame;
    }
    if (laces != s->laces && i < p.segments)
        memcpy(s->laces + i, laces + i, p.segments - i);
    s->page = p;
    s->index = (uint8_t)i;
    s->sequence = seq;
    s->skip = 0;
    /* Rare continued packets: close the page-header gaps in the cache,
     * without allocating or touching the payload of the next packet. */
    uint32_t src = start + first;
    while (first < total) {
        struct shared_ogg_page continuation;
        if (shared_ogg_page(data + src, used - src, &continuation) != 1)
            return -1;
        uint32_t header = 27 + continuation.segments, n = continuation.bytes - header;
        if (n > total - first)
            n = total - first;
        memmove(data + start + first, data + src + header, n);
        first += n;
        src += continuation.bytes;
    }
    return 1;
}

const struct codec_framer opus_framer = {open_opus, next, seek, close_stream};
const struct codec_framer vorbis_framer = {open_vorbis, next, seek, close_stream};
