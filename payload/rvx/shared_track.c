/* SPDX-License-Identifier: GPL-3.0-only */
#include "shared_track.h"
#include "shared_flac.h"
#include "shared_gapless.h"
#include "shared_ogg.h"
#include "../osos.h"
#include "../../rvx-sdk/rv_libc.h"

enum { TRACK_READ_BUF = 4096 };
struct input {
    void *file;
    uint32_t size;
    uint32_t buf_start, buf_len;
    uint32_t position;
    int io_error;
    uint8_t buf[TRACK_READ_BUF];
};
struct span { uint32_t at, end; };

/* The view lasts until the next read. Scan large windows in place, not
 * through a second stack buffer on the music-loading task. */
static const uint8_t *view(struct input *in, uint32_t at, uint32_t len)
{
    if (in->io_error || at > in->size || len > in->size - at || len > TRACK_READ_BUF)
        return NULL;
    if (at >= in->buf_start && at + len <= in->buf_start + in->buf_len)
        return in->buf + (at - in->buf_start);
    uint32_t got, want = in->size - at;
    if (want > TRACK_READ_BUF)
        want = TRACK_READ_BUF;
    if ((at != in->position && osos_file_seek(in->file, at, 0)) ||
        osos_file_read(in->file, in->buf, want, &got) || got < len) {
        in->io_error = 1;
        return NULL;
    }
    in->position = at + got;
    in->buf_start = at;
    in->buf_len = got;
    return in->buf;
}

static int read_at(struct input *in, uint32_t at, void *out, uint32_t len)
{
    if (!len)
        return at <= in->size;
    const uint8_t *p = view(in, at, len);
    if (!p)
        return 0;
    memcpy(out, p, len);
    return 1;
}

/* Search candidate starts backwards; include enough of the next window
 * to validate even a header split across the boundary. */
static const uint8_t *tail_window(struct input *in, struct span *tail, unsigned header, unsigned *n)
{
    unsigned overlap = in->size - tail->end;
    if (overlap >= header)
        overlap = header - 1;
    *n = tail->end - tail->at;
    if (*n > TRACK_READ_BUF - overlap)
        *n = TRACK_READ_BUF - overlap;
    tail->end -= *n;
    return view(in, tail->end, *n + overlap);
}

static uint32_t be(const uint8_t *b, unsigned count)
{
    uint32_t v = 0;
    while (count--)
        v = (v << 8) | *b++;
    return v;
}

static uint32_t synchsafe(const uint8_t *b)
{
    return (b[0] | b[1] | b[2] | b[3]) & 0x80 ? UINT32_MAX :
           (uint32_t)b[0] << 21 | (uint32_t)b[1] << 14 | (uint32_t)b[2] << 7 | b[3];
}

static uint32_t millis(uint64_t units, uint32_t rate)
{
    if (!rate || units > UINT64_MAX / 1000u)
        return 0;
    uint64_t ms = units * 1000 / rate;
    return ms <= UINT32_MAX ? ms : 0;
}

static int is_text(const char *s, const char *ascii, unsigned len)
{
    unsigned i;
    for (i = 0; i < len && ascii[i]; i++)
        if (shared_ascii_lower((uint8_t)s[i]) != shared_ascii_lower((uint8_t)ascii[i]))
            return 0;
    return i == len && !ascii[i];
}

enum tag {
    TITLE, ALBUM, ARTIST, ALBUM_ARTIST, GENRE, TRACK, TRACKS, DISC, DISCS, YEAR, COMPILATION,
    RELEASE_DATE, USER_TEXT, DAY_MONTH
};

static unsigned digits(const uint8_t *data, unsigned n)
{
    unsigned value = 0;
    while (n--) {
        if (*data < '0' || *data > '9')
            return 0;
        value = value * 10 + *data++ - '0';
    }
    return value;
}

static void date_tag(struct shared_track *t, enum tag what, const uint8_t *data, unsigned len)
{
    if (len < 4)
        return;
    /* ID3v2.3 splits DDMM and TYER, in either order. */
    if (what == DAY_MONTH) {
        if (len == 4 && !t->month) {
            t->day = digits(data, 2);
            t->month = digits(data + 2, 2);
        }
        return;
    }
    unsigned year = digits(data, 4);
    if (!year)
        return;
    if (!t->year)
        t->year = year;
    unsigned sep = len > 4 && data[4] == '-';
    unsigned end = 8 + 2 * sep;
    if (len < end || (sep && data[7] != '-') ||
        (len > end && data[end] != 'T' && data[end] != ' '))
        return;
    unsigned month = digits(data + 4 + sep, 2);
    unsigned day = digits(data + 6 + 2 * sep, 2);
    if (shared_published(year, month, day) &&
        (what == RELEASE_DATE || !shared_published(t->year, t->month, t->day))) {
        t->year = year;
        t->month = month;
        t->day = day;
    }
}

static void save_tag(struct shared_track *t, enum tag what, const uint8_t *data, unsigned len)
{
    unsigned end = 0;
    while (end < len && data[end])
        end++;
    len = end;
    if (what <= GENRE) {
        char *text[] = { t->title, t->album, t->artist, t->album_artist, t->genre };
        unsigned n = len < SHARED_TAG_BYTES ? len : SHARED_TAG_BYTES - 1;
        while (n && n < len && (data[n] & 0xc0) == 0x80)
            n--;
        if (!text[what][0] && shared_utf8(data, n)) {
            memcpy(text[what], data, n);
            text[what][n] = 0;
        }
        return;
    }
    unsigned value = 0, i = 0;
    while (i < len && data[i] == ' ')
        i++;
    if (what == COMPILATION) {
        while (len > i && data[len - 1] == ' ')
            len--;
        const char *flag = (const char *)data + i;
        t->compilation = is_text(flag, "1", len - i) || is_text(flag, "true", len - i) ||
                         is_text(flag, "yes", len - i);
        return;
    }
    if (what == YEAR || what == RELEASE_DATE || what == DAY_MONTH) {
        date_tag(t, what, data + i, len - i);
        return;
    }
    uint16_t *number[] = { &t->track, &t->tracks, &t->disc, &t->discs };
    for (; i < len && data[i] >= '0' && data[i] <= '9'; i++) {
        value = value * 10 + data[i] - '0';
        if (value > UINT16_MAX)
            return;
    }
    if (!*number[what - TRACK])
        *number[what - TRACK] = value;
    if ((what == TRACK || what == DISC) && i < len && data[i] == '/')
        save_tag(t, what + 1, data + i + 1, len - i - 1);
}

/* FLAC has contiguous Vorbis comments. Ogg packets may span pages and
 * share a page with the next packet. Keep just one page's lacing table. */
struct ogg_headers {
    uint32_t serial, sequence;
    uint8_t lace[255], next, count, continued;
};

struct packet {
    struct input *in;
    struct span block;
    struct ogg_headers *ogg;
    uint32_t budget;
};

static const uint8_t *ogg_page_at(struct input *in, uint32_t at, struct shared_ogg_page *page)
{
    uint32_t n = in->size - at;
    if (n > 27 + 255)
        n = 27 + 255;
    const uint8_t *p = view(in, at, n);
    if (!p || shared_ogg_page(p, n, page) != 1 || page->bytes > in->size - at)
        return NULL;
    return p;
}

static int ogg_slice(struct packet *p)
{
    struct ogg_headers *h = p->ogg;
    uint32_t at = p->block.end;
    if (h->next == h->count) {
        struct shared_ogg_page page;
        const uint8_t *raw = ogg_page_at(p->in, at, &page);
        if (!raw || !page.segments || page.serial != h->serial || page.flags != h->continued ||
            page.sequence != h->sequence + 1 || page.sequence >= SHARED_OGG_HEADER_PAGES)
            return 0;
        h->sequence = page.sequence;
        h->next = 0;
        h->count = page.segments;
        memcpy(h->lace, raw + 27, page.segments);
        at += 27 + page.segments;
    }
    unsigned bytes = 0;
    do {
        unsigned n = h->lace[h->next++];
        bytes += n;
        h->continued = n == 255;
    } while (h->continued && h->next < h->count);
    if (bytes > p->budget)
        return 0;
    p->budget -= bytes;
    p->block = (struct span){at, at + bytes};
    return 1;
}

static int packet_read(struct packet *p, uint8_t *out, uint32_t bytes)
{
    while (bytes) {
        if (p->block.at == p->block.end) {
            if (!p->ogg || !p->ogg->continued || !ogg_slice(p))
                return 0;
            continue;
        }
        uint32_t n = p->block.end - p->block.at;
        if (n > bytes)
            n = bytes;
        if (out) {
            if (!read_at(p->in, p->block.at, out, n))
                return 0;
            out += n;
        }
        p->block.at += n;
        bytes -= n;
    }
    return 1;
}

static int le_word(struct packet *p, uint32_t *word)
{
    uint8_t raw[4];
    if (!packet_read(p, raw, sizeof raw))
        return 0;
    *word = shared_ogg_le32(raw);
    return 1;
}

static int vorbis(struct packet *p, struct shared_track *t)
{
    static const char *const keys[] = {
        "TITLE", "ALBUM", "ARTIST", "ALBUMARTIST", "GENRE", "TRACKNUMBER",
        "TRACKTOTAL", "DISCNUMBER", "DISCTOTAL", "DATE", "COMPILATION", "RELEASEDATE"
    };
    uint32_t vendor, count;
    if (!le_word(p, &vendor) || !packet_read(p, NULL, vendor) || !le_word(p, &count) || count > 4096)
        return 0;
    while (count--) {
        uint32_t bytes;
        uint8_t raw[SHARED_TAG_BYTES + 32];
        if (!le_word(p, &bytes))
            return 0;
        unsigned n = bytes < sizeof raw ? bytes : sizeof raw;
        if (!packet_read(p, raw, n) || !packet_read(p, NULL, bytes - n))
            return 0;
        unsigned key = 0;
        while (key < n && raw[key] != '=')
            key++;
        if (key == n)
            continue;
        if (is_text((const char *)raw, "ALBUM ARTIST", key)) {
            save_tag(t, ALBUM_ARTIST, raw + key + 1, n - key - 1);
            continue;
        }
        for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++)
            if (is_text((const char *)raw, keys[i], key)) {
                save_tag(t, i, raw + key + 1, n - key - 1);
                break;
            }
    }
    return 1;
}

static int ogg(struct input *in, struct shared_track *t)
{
    struct shared_ogg_page bos;
    struct shared_ogg_info info;
    const uint8_t *first = ogg_page_at(in, 0, &bos);
    if (!first || bos.flags != 2 || bos.sequence || bos.granule || bos.segments != 1 ||
        !shared_ogg_identify(first + 28, first[27], &info))
        return 0;
    struct ogg_headers headers = {.serial = bos.serial};
    struct packet p = {in, {bos.bytes, bos.bytes}, &headers, SHARED_OGG_COMMENT_MAX};
    uint8_t sig[8];
    unsigned n = info.opus ? 8 : 7;
    if (!ogg_slice(&p) || !packet_read(&p, sig, n) ||
        memcmp(sig, info.opus ? "OpusTags" : "\3vorbis", n) || !vorbis(&p, t))
        return 0;
    if (!info.opus && (!packet_read(&p, sig, 1) || !(sig[0] & 1)))
        return 0;
    while (headers.continued)
        if (!ogg_slice(&p))
            return 0;
    if (!info.opus) {
        p.budget = SHARED_OGG_SETUP_MAX;
        if (!ogg_slice(&p) || !packet_read(&p, sig, 8) || memcmp(sig, "\5vorbis", 7))
            return 0;
        while (headers.continued)
            if (!ogg_slice(&p))
                return 0;
    }
    if (headers.next != headers.count)
        return 0;
    /* A complete final page must end exactly at EOF and belong to the
     * same stream. A chained file's terminal granule isn't its duration. */
    enum { PAGE_MAX = 27 + 255 + 255 * 255 };
    struct span tail = {p.block.end, in->size};
    if (in->size - tail.at > PAGE_MAX)
        tail.at = in->size - PAGE_MAX;
    while (tail.end > tail.at) {
        unsigned i;
        const uint8_t *w = tail_window(in, &tail, 27 + 255, &i);
        if (!w)
            return 0;
        while (i) {
            i--;
            uint32_t left = in->size - (tail.end + i);
            struct shared_ogg_page last;
            if (w[i] != 'O' || shared_ogg_page(w + i, left, &last) != 1 || last.bytes != left)
                continue;
            if ((last.flags & 6) != 4 || last.serial != bos.serial || last.sequence <= headers.sequence ||
                !last.segments || w[i + 26 + last.segments] == 255 ||
                last.granule == UINT64_MAX || last.granule <= info.preskip)
                return 0;
            t->format = info.opus ? SHARED_OPUS : SHARED_VORBIS;
            t->sample_rate = info.rate;
            t->duration_ms = millis(last.granule - info.preskip, info.rate);
            return t->duration_ms != 0;
        }
    }
    return 0;
}

static int id3_start(struct input *in, uint8_t sig[10], uint32_t *audio)
{
    if (!read_at(in, 0, sig, 10))
        return 0;
    *audio = 0;
    if (memcmp(sig, "ID3", 3))
        return 1;
    uint32_t len = synchsafe(sig + 6), header = 10 + (sig[3] == 4 && (sig[5] & 16) ? 10 : 0);
    if (in->size < header || len > in->size - header)
        return 0;
    *audio = len + header;
    return 1;
}

static const uint8_t *flac_view(void *context, uint64_t at, uint32_t bytes)
{
    return view(context, (uint32_t)at, bytes);
}

static int flac(struct input *in, struct shared_track *t)
{
    uint8_t tag[10], raw[SHARED_FLAC_STREAMINFO_BYTES];
    uint32_t at;
    if (!id3_start(in, tag, &at) || (at && (tag[3] == 0xff || tag[4] == 0xff)) ||
        !read_at(in, at, raw, 4) || memcmp(raw, "fLaC", 4))
        return 0;
    at += 4;
    if (!read_at(in, at, raw, 4) || (raw[0] & 0x7f) || be(raw + 1, 3) != sizeof raw)
        return 0;
    int last = raw[0] & 0x80;
    at += 4;
    if (!read_at(in, at, raw, sizeof raw))
        return 0;
    unsigned min_block = be(raw, 2), max_block = be(raw + 2, 2);
    unsigned channels = ((raw[12] >> 1) & 7) + 1, bps = ((be(raw + 12, 2) >> 4) & 31) + 1;
    t->sample_rate = be(raw + 10, 3) >> 4;
    uint32_t max_frame = be(raw + 7, 3);
    if (!shared_flac_supported(t->sample_rate, channels, bps, min_block, max_block, max_frame))
        return 0;
    uint64_t samples = (uint64_t)(raw[13] & 15) << 32 | be(raw + 14, 4);
    at += sizeof raw;
    for (unsigned i = 1; !last; i++) {
        if (i >= SHARED_FLAC_METADATA_MAX || !read_at(in, at, raw, 4))
            return 0;
        last = raw[0] & 0x80;
        unsigned type = raw[0] & 0x7f, len = be(raw + 1, 3);
        at += 4;
        if (!type || type == 127 || len >= in->size - at) {
            uint64_t first;
            if (shared_flac_recover(flac_view, in, at - 4, in->size, t->sample_rate, channels,
                                    bps, min_block, max_block, max_frame, samples, &first) <= 0)
                return 0;
            at = (uint32_t)first;
            break;
        }
        if (type == 4) {
            struct packet comments = {in, {at, at + len}, NULL, 0};
            vorbis(&comments, t);
        }
        at += len;
    }
    if (at == in->size)
        return 0;
    if (!samples) {
        struct span tail = {at, in->size};
        if (in->size - at > SHARED_FLAC_TAIL_BYTES)
            tail.at = in->size - SHARED_FLAC_TAIL_BYTES;
        while (!samples && tail.end > tail.at) {
            unsigned i;
            const uint8_t *w = tail_window(in, &tail, SHARED_FLAC_HEADER_MAX, &i);
            if (!w)
                return 0;
            while (i) {
                i--;
                uint64_t sample;
                uint32_t block, bytes;
                if (w[i] == 0xff && shared_flac_header(w + i, in->size - (tail.end + i),
                        t->sample_rate, channels, bps, min_block, max_block, &sample, &block, &bytes)) {
                    samples = sample + block;
                    break;
                }
            }
        }
    }
    t->format = SHARED_FLAC;
    t->duration_ms = millis(samples, t->sample_rate);
    return t->duration_ms != 0;
}

/* ID3 text is ISO-8859-1, UTF-16 with a BOM, UTF-16BE, or UTF-8. */
static void id3_text(struct shared_track *t, enum tag what, const uint8_t *p, unsigned n)
{
    if (n < 2 || p[0] > 3)
        return;
    unsigned encoding = *p++;
    n--;
    if (encoding == 3 && what != USER_TEXT) {
        save_tag(t, what, p, n);
        return;
    }
    unsigned little = 0;
    if (encoding == 1) {
        unsigned bom = be(p, n < 2 ? n : 2);
        if (bom != 0xfffe && bom != 0xfeff)
            return;
        little = bom == 0xfffe;
        p += 2;
        n -= 2;
    }
    uint8_t text[SHARED_TAG_BYTES];
    unsigned at = 0, end = 0;
    while (at < n && end + 4 <= sizeof text) {
        unsigned code = p[at++];
        if (encoding == 1 || encoding == 2) {
            if (at == n)
                break;
            code = little ? p[at] << 8 | code : code << 8 | p[at];
            at++;
            if (code >= 0xd800 && code <= 0xdbff && n - at >= 2) {
                unsigned lo = little ? (uint32_t)p[at + 1] << 8 | p[at] : be(p + at, 2);
                if (lo >= 0xdc00 && lo <= 0xdfff) {
                    code = 0x10000 + ((code - 0xd800) << 10) + lo - 0xdc00;
                    at += 2;
                }
            }
        }
        /* Some writers store flags and dates in TXXX description/value pairs. */
        if (what == USER_TEXT) {
            if (!code) {
                if (is_text((const char *)text, "RELEASEDATE", end))
                    what = RELEASE_DATE;
                else if (is_text((const char *)text, "DATE", end))
                    what = YEAR;
                else if (is_text((const char *)text, "TCMP", end) ||
                         is_text((const char *)text, "COMPILATION", end))
                    what = COMPILATION;
                else
                    return;
                end = 0;
                continue;
            }
            if (code > 127 || end >= sizeof "COMPILATION" - 1)
                return;
        }
        if (!end && code == 0xfeff)
            continue;
        if (!code || (code >= 0xd800 && code <= 0xdfff))
            break;
        if (code < 0x80) {
            text[end++] = code;
        } else {
            unsigned trail = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
            text[end++] = (0xf0 << (3 - trail) & 0xff) | (code >> (6 * trail));
            while (trail--)
                text[end++] = 0x80 | (code >> (6 * trail) & 0x3f);
        }
    }
    if (what != USER_TEXT)
        save_tag(t, what, text, end);
}

static void id3_tags(struct input *in, const uint8_t h[10], struct shared_track *t)
{
    static const char ids[][4] = {
        {'T','I','T','2'}, {'T','A','L','B'}, {'T','P','E','1'}, {'T','P','E','2'},
        {'T','C','O','N'}, {'T','R','C','K'}, {0}, {'T','P','O','S'}, {0}, {'T','D','R','C'},
        {'T','C','M','P'}, {'T','D','R','L'}, {'T','X','X','X'}, {'T','D','A','T'},
    };
    if ((h[3] != 3 && h[3] != 4) || (h[5] & 0x80))
        return;
    uint32_t at = 10, end = 10 + synchsafe(h + 6);
    uint8_t raw[SHARED_TAG_BYTES * 2 + 4];
    if (h[5] & 0x40) {
        if (end - at < 4 || !read_at(in, at, raw, 4))
            return;
        unsigned len = h[3] == 3 ? be(raw, 4) : synchsafe(raw);
        if (h[3] == 3)
            at += 4;
        if (len < 4 || len > end - at)
            return;
        at += len;
    }
    for (unsigned i = 0; i < 4096 && end - at >= 10; i++) {
        if (!read_at(in, at, raw, 10) || !raw[0])
            return;
        unsigned len = h[3] == 3 ? be(raw + 4, 4) : synchsafe(raw + 4);
        unsigned flags = raw[9];
        at += 10;
        if (len > end - at)
            return;
        for (unsigned id = 0; !flags && id < sizeof ids / sizeof *ids; id++) {
            if (memcmp(raw, ids[id], 4) && (id != YEAR || memcmp(raw, "TYER", 4)))
                continue;
            unsigned n = len < sizeof raw ? len : sizeof raw;
            if (read_at(in, at, raw, n))
                id3_text(t, id, raw, n);
            break;
        }
        at += len;
    }
}

struct mpeg_frame { unsigned rate, kbps, samples, length, side; };

static int mpeg_frame(uint32_t bits, struct mpeg_frame *f)
{
    static const uint16_t kbps[2][14] = {
        {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
        {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
    };
    static const uint16_t rate[] = { 44100, 48000, 32000 };
    unsigned version = bits >> 19 & 3, k = bits >> 12 & 15, r = bits >> 10 & 3;
    if ((bits & 0xffe60000u) != 0xffe20000u || version == 1 || !k || k == 15 || r == 3)
        return 0;
    int mpeg1 = version == 3, mono = (bits >> 6 & 3) == 3;
    f->rate = rate[r] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
    f->kbps = kbps[mpeg1][k - 1];
    f->samples = mpeg1 ? 1152 : 576;
    f->length = f->samples * 125 * f->kbps / f->rate + (bits >> 9 & 1);
    f->side = 4 + ((bits >> 16 & 1) ? 0 : 2) + (mpeg1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    return f->length >= f->side;
}

static int mp3(struct input *in, struct shared_track *t)
{
    uint8_t tag[10], raw[4];
    uint32_t at;
    if (!id3_start(in, tag, &at))
        return 0;
    if (at)
        id3_tags(in, tag, t);
    unsigned n = in->size - at;
    struct mpeg_frame first, next;
    unsigned bytes = n < 192 ? n : 192;
    const uint8_t *frame = view(in, at, bytes);
    if (!frame || bytes < 4 || !mpeg_frame(be(frame, 4), &first) || first.length > n)
        return 0;
    if (bytes > first.length)
        bytes = first.length;
    unsigned frames = 0;
    const uint8_t *xing = frame + first.side;
    if (bytes >= first.side + 12 && (!memcmp(xing, "Xing", 4) || !memcmp(xing, "Info", 4)) &&
        (xing[7] & 1)) {
        frames = be(xing + 8, 4);
        shared_mp3_gapless(frame, bytes, first.side, first.samples, frames, t);
    } else if (bytes >= 54 && !memcmp(frame + 36, "VBRI", 4)) {
        frames = be(frame + 50, 4);
    }
    if (!read_at(in, at + first.length, raw, 4) ||
        !mpeg_frame(be(raw, 4), &next) || next.rate != first.rate)
        return 0;
    uint8_t tail[3];
    if (!frames && n >= 128 && read_at(in, in->size - 128, tail, 3) && !memcmp(tail, "TAG", 3))
        n -= 128;
    t->sample_rate = first.rate;
    uint64_t samples = t->sample_count ? t->sample_count : (uint64_t)frames * first.samples;
    t->duration_ms = frames ? millis(samples, first.rate) : millis((uint64_t)n * 8, first.kbps * 1000);
    t->format = SHARED_MP3;
    return t->duration_ms != 0;
}

#define ATOM(a,b,c,d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (d))

static int box(struct input *in, struct span *parent, uint32_t *type, struct span *body)
{
    uint8_t raw[16];
    unsigned remaining = parent->end - parent->at, header = 8;
    if (remaining < header || !read_at(in, parent->at, raw, header))
        return 0;
    uint32_t size = be(raw, 4);
    *type = be(raw + 4, 4);
    if (size == 1) {
        header = 16;
        if (remaining < header || !read_at(in, parent->at + 8, raw + 8, 8) || be(raw + 8, 4))
            return 0;
        size = be(raw + 12, 4);
    } else if (!size) {
        size = remaining;
    }
    if (size < header || size > remaining)
        return 0;
    *body = (struct span){parent->at + header, parent->at + size};
    parent->at += size;
    return 1;
}

static int find_box(struct input *in, struct span parent, uint32_t wanted, struct span *body)
{
    uint32_t type;
    while (box(in, &parent, &type, body))
        if (type == wanted)
            return 1;
    return 0;
}

static int m4a_track(struct input *in, struct span mdia, struct shared_track *t, uint64_t *samples)
{
    struct span mdhd, minf, stbl, stsd, sample;
    uint8_t raw[32];
    if (!find_box(in, mdia, ATOM('m','d','h','d'), &mdhd) || mdhd.end - mdhd.at < 20 ||
        !read_at(in, mdhd.at, raw, 20) || raw[0] > 1)
        return 0;
    uint32_t scale = be(raw + 12, 4);
    uint64_t duration = be(raw + 16, 4);
    if (raw[0] == 1) {
        if (mdhd.end - mdhd.at < 32 || !read_at(in, mdhd.at + 20, raw, 12))
            return 0;
        scale = be(raw, 4);
        duration = (uint64_t)be(raw + 4, 4) << 32 | be(raw + 8, 4);
    }
    if (!find_box(in, mdia, ATOM('m','i','n','f'), &minf) ||
        !find_box(in, minf, ATOM('s','t','b','l'), &stbl) ||
        !find_box(in, stbl, ATOM('s','t','s','d'), &stsd) || stsd.end - stsd.at < 8 ||
        !read_at(in, stsd.at + 4, raw, 4) || be(raw, 4) != 1)
        return 0;
    stsd.at += 8;
    uint32_t codec;
    if (!box(in, &stsd, &codec, &sample) || stsd.at != stsd.end || sample.end - sample.at < 28 ||
        !read_at(in, sample.at, raw, 28))
        return 0;
    if (codec == ATOM('m','p','4','a'))
        t->format = SHARED_AAC;
    else if (codec == ATOM('a','l','a','c'))
        t->format = SHARED_ALAC;
    else
        return 0;
    t->sample_rate = be(raw + 24, 2);
    /* Reject protected sample entries even if the outer fourcc claims AAC. */
    unsigned version = be(raw + 8, 2), header = version ? 44 : 28;
    if (version > 1 || sample.end - sample.at < header)
        return 0;
    sample.at += header;
    while (sample.at < sample.end) {
        struct span child;
        uint32_t type;
        if (!box(in, &sample, &type, &child) || type == ATOM('s','i','n','f'))
            return 0;
    }
    t->duration_ms = millis(duration, scale);
    *samples = t->format == SHARED_AAC && scale == t->sample_rate ? duration : 0;
    return t->sample_rate && t->duration_ms;
}

static int freeform_text(struct input *in, struct span item, uint32_t type,
                         const char *text, unsigned len)
{
    struct span field;
    if (!find_box(in, item, type, &field) || field.end - field.at != len + 4)
        return 0;
    const uint8_t *value = view(in, field.at + 4, len);
    return value && !memcmp(value, text, len);
}

/* OSOS handles edit lists itself. Only use the iTunes trim values when
 * the unedited AAC media time is in samples and agrees with the tag. */
static void aac_trim(struct input *in, struct span item, struct span track,
                     uint64_t samples, struct shared_track *t)
{
    struct span data, edits;
    if (!freeform_text(in, item, ATOM('n','a','m','e'), "iTunSMPB", 8) ||
        !freeform_text(in, item, ATOM('m','e','a','n'), "com.apple.iTunes", 16) ||
        !find_box(in, item, ATOM('d','a','t','a'), &data) || data.end - data.at <= 8 ||
        find_box(in, track, ATOM('e','d','t','s'), &edits))
        return;
    unsigned n = data.end - data.at - 8;
    if (n > SHARED_TAG_BYTES)
        n = SHARED_TAG_BYTES;
    const uint8_t *value = view(in, data.at + 8, n);
    if (value) {
        shared_aac_gapless(value, n, samples, t);
        if (t->sample_count)
            t->duration_ms = millis(t->sample_count, t->sample_rate);
    }
}

static int m4a(struct input *in, struct shared_track *t)
{
    static const uint32_t tags[] = {
        ATOM(0xa9,'n','a','m'), ATOM(0xa9,'a','l','b'), ATOM(0xa9,'A','R','T'), ATOM('a','A','R','T'),
        ATOM(0xa9,'g','e','n'), ATOM('t','r','k','n'), 0, ATOM('d','i','s','k'), 0, ATOM(0xa9,'d','a','y'),
        ATOM('c','p','i','l'),
    };
    struct span moov, track = {0};
    if (!find_box(in, (struct span){0, in->size}, ATOM('m','o','o','v'), &moov))
        return 0;
    struct span child = moov;
    uint32_t type;
    uint64_t samples = 0;
    /* Inspect the whole movie: audio can precede video or protected tracks.
     * A separate text chapter track is normal in unprotected M4B files. */
    while (child.at < child.end) {
        struct span part, mdia, hdlr;
        if (!box(in, &child, &type, &part))
            return 0;
        if (type != ATOM('t','r','a','k'))
            continue;
        uint8_t handler[4];
        if (!find_box(in, part, ATOM('m','d','i','a'), &mdia) ||
            !find_box(in, mdia, ATOM('h','d','l','r'), &hdlr) || hdlr.end - hdlr.at < 12 ||
            !read_at(in, hdlr.at + 8, handler, 4))
            return 0;
        if (!memcmp(handler, "text", 4) || !memcmp(handler, "sbtl", 4) ||
            !memcmp(handler, "subt", 4) || !memcmp(handler, "meta", 4))
            continue;
        if (memcmp(handler, "soun", 4) || track.end || !m4a_track(in, mdia, t, &samples))
            return 0;
        track = part;
    }
    if (!track.end)
        return 0;
    struct span udta, meta, ilst, item, data;
    if (!find_box(in, moov, ATOM('u','d','t','a'), &udta) ||
        !find_box(in, udta, ATOM('m','e','t','a'), &meta) || meta.end - meta.at < 4)
        return 1;
    meta.at += 4;
    if (!find_box(in, meta, ATOM('i','l','s','t'), &ilst))
        return 1;
    while (box(in, &ilst, &type, &item)) {
        if (type == ATOM('-','-','-','-')) {
            if (samples && !t->sample_count)
                aac_trim(in, item, track, samples, t);
            continue;
        }
        for (unsigned i = 0; i < sizeof tags / sizeof *tags; i++) {
            if (!tags[i] || tags[i] != type || !find_box(in, item, ATOM('d','a','t','a'), &data) ||
                data.end - data.at < 8)
                continue;
            uint8_t raw[SHARED_TAG_BYTES];
            unsigned n = data.end - data.at - 8;
            if (n > sizeof raw)
                n = sizeof raw;
            if (!read_at(in, data.at + 8, raw, n))
                continue;
            if (i == COMPILATION) {
                t->compilation = n <= 4 && be(raw, n) == 1;
            } else if ((i == TRACK || i == DISC) && n >= 6) {
                if (i == TRACK) { t->track = be(raw + 2, 2); t->tracks = be(raw + 4, 2); }
                else { t->disc = be(raw + 2, 2); t->discs = be(raw + 4, 2); }
            } else if (i != TRACK && i != DISC) {
                save_tag(t, i, raw, n);
            }
            break;
        }
    }
    return t->duration_ms != 0;
}

int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int codecs,
                          struct shared_track *track)
{
    const char *ext = path->text + extension;
    int type = shared_audio_type(ext, strlen(ext), codecs);
    int (*parse)(struct input *, struct shared_track *) =
        type == SHARED_MP3 ? mp3 : type == SHARED_FLAC ? flac : type == SHARED_AAC ? m4a :
        type == SHARED_VORBIS || type == SHARED_OPUS ? ogg : NULL;
    struct input in;
    if (!parse)
        return 0;
    if (osos_file_open(path, 1, &in.file))
        return -1;
    in.position = in.buf_start = in.buf_len = 0;
    in.io_error = osos_file_size(in.file, &in.size) != 0;
    memset(track, 0, sizeof *track);
    int ok = !in.io_error && parse(&in, track);
    osos_file_close(in.file);
    if (in.io_error)
        return -1;
    if (ok)
        track->size = in.size;
    return ok;
}
