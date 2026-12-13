/* SPDX-License-Identifier: GPL-3.0-only */
#include "shared_track.h"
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

static int read_at(struct input *in, uint32_t at, void *out, uint32_t len)
{
    if (in->io_error || at > in->size || len > in->size - at)
        return 0;
    if (!len)
        return 1;
    if (at >= in->buf_start && at + len <= in->buf_start + in->buf_len) {
        memcpy(out, in->buf + (at - in->buf_start), len);
        return 1;
    }
    uint32_t want = in->size - at;
    if (want > TRACK_READ_BUF)
        want = TRACK_READ_BUF;
    if (want < len)
        want = len;
    uint32_t got;
    void *buffer = len > TRACK_READ_BUF ? out : in->buf;
    if ((at != in->position && osos_file_seek(in->file, at, 0)) ||
        osos_file_read(in->file, buffer, want, &got) || got < len) {
        in->io_error = 1;
        return 0;
    }
    in->position = at + got;
    if (buffer != out) {
        in->buf_start = at;
        in->buf_len = got;
        memcpy(out, buffer, len);
    }
    return 1;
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
    if (!rate || units / rate > UINT32_MAX / 1000u)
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

enum tag { TITLE, ALBUM, ARTIST, ALBUM_ARTIST, GENRE, TRACK, TRACKS, DISC, DISCS, YEAR };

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
    uint16_t *number[] = { &t->track, &t->tracks, &t->disc, &t->discs, &t->year };
    unsigned value = 0, i = 0;
    while (i < len && data[i] == ' ')
        i++;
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

static int le_word(struct input *in, struct span *block, uint32_t *word)
{
    uint8_t raw[4];
    if (block->end - block->at < 4 || !read_at(in, block->at, raw, 4))
        return 0;
    block->at += 4;
    *word = (uint32_t)raw[3] << 24 | (uint32_t)raw[2] << 16 | (uint32_t)raw[1] << 8 | raw[0];
    return 1;
}

static void vorbis(struct input *in, struct span block, struct shared_track *t)
{
    static const char *const keys[] = {
        "TITLE", "ALBUM", "ARTIST", "ALBUMARTIST", "GENRE", "TRACKNUMBER",
        "TRACKTOTAL", "DISCNUMBER", "DISCTOTAL", "DATE"
    };
    uint32_t vendor, count;
    if (!le_word(in, &block, &vendor) || vendor > block.end - block.at)
        return;
    block.at += vendor;
    if (!le_word(in, &block, &count) || count > 4096)
        return;
    while (count--) {
        uint32_t bytes;
        uint8_t raw[SHARED_TAG_BYTES + 32];
        if (!le_word(in, &block, &bytes) || bytes > block.end - block.at)
            return;
        unsigned n = bytes < sizeof raw ? bytes : sizeof raw;
        if (n && !read_at(in, block.at, raw, n))
            return;
        block.at += bytes;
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

static int flac(struct input *in, struct shared_track *t)
{
    uint8_t tag[10], raw[34];
    uint32_t at;
    if (!id3_start(in, tag, &at) || !read_at(in, at, raw, 4) || memcmp(raw, "fLaC", 4))
        return 0;
    at += 4;
    for (unsigned i = 0; i < 256; i++) {
        if (!read_at(in, at, raw, 4))
            return 0;
        unsigned last = raw[0] & 0x80, type = raw[0] & 0x7f, len = be(raw + 1, 3);
        at += 4;
        if (len > in->size - at)
            return 0;
        if (i == 0) {
            if (type || len != sizeof raw || !read_at(in, at, raw, len))
                return 0;
            t->sample_rate = be(raw + 10, 3) >> 4;
            t->duration_ms = millis((uint64_t)(raw[13] & 15) << 32 | be(raw + 14, 4), t->sample_rate);
            if (!t->duration_ms)
                return 0;
        } else if (type == 4) {
            vorbis(in, (struct span){at, at + len}, t);
        }
        at += len;
        if (last) {
            t->format = SHARED_FLAC;
            return at < in->size;
        }
    }
    return 0;
}

/* ID3 text is ISO-8859-1, UTF-16 with a BOM, UTF-16BE, or UTF-8. */
static void id3_text(struct shared_track *t, enum tag what, const uint8_t *p, unsigned n)
{
    if (n < 2 || p[0] > 3)
        return;
    unsigned encoding = *p++;
    n--;
    if (encoding == 3) {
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
        if (encoding) {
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
    save_tag(t, what, text, end);
}

static void id3_tags(struct input *in, const uint8_t h[10], struct shared_track *t)
{
    static const char ids[][4] = {
        {'T','I','T','2'}, {'T','A','L','B'}, {'T','P','E','1'}, {'T','P','E','2'},
        {'T','C','O','N'}, {'T','R','C','K'}, {0}, {'T','P','O','S'}, {0}, {'T','D','R','C'},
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
    uint8_t tag[10], raw[64];
    uint32_t at;
    if (!id3_start(in, tag, &at))
        return 0;
    if (at)
        id3_tags(in, tag, t);
    unsigned n = in->size - at;
    struct mpeg_frame first, next;
    if (!read_at(in, at, raw, sizeof raw) || !mpeg_frame(be(raw, 4), &first))
        return 0;
    unsigned frames = 0;
    const uint8_t *xing = raw + first.side;
    if ((!memcmp(xing, "Xing", 4) || !memcmp(xing, "Info", 4)) && (xing[7] & 1))
        frames = be(xing + 8, 4);
    else if (!memcmp(raw + 36, "VBRI", 4))
        frames = be(raw + 50, 4);
    if (first.length > n || !read_at(in, at + first.length, raw, 4) ||
        !mpeg_frame(be(raw, 4), &next) || next.rate != first.rate)
        return 0;
    uint8_t tail[3];
    if (!frames && n >= 128 && read_at(in, in->size - 128, tail, 3) && !memcmp(tail, "TAG", 3))
        n -= 128;
    t->sample_rate = first.rate;
    t->duration_ms = frames ? millis((uint64_t)frames * first.samples, first.rate)
                            : millis((uint64_t)n * 8, first.kbps * 1000);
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

static int m4a_track(struct input *in, struct span track, struct shared_track *t)
{
    struct span mdia, hdlr, mdhd, minf, stbl, stsd, sample;
    uint8_t raw[32];
    if (!find_box(in, track, ATOM('m','d','i','a'), &mdia) ||
        !find_box(in, mdia, ATOM('h','d','l','r'), &hdlr) || hdlr.end - hdlr.at < 12 ||
        !read_at(in, hdlr.at, raw, 12) || memcmp(raw + 8, "soun", 4) ||
        !find_box(in, mdia, ATOM('m','d','h','d'), &mdhd) || mdhd.end - mdhd.at < 20 ||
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
        !find_box(in, stbl, ATOM('s','t','s','d'), &stsd) || stsd.end - stsd.at < 8)
        return 0;
    stsd.at += 8;
    uint32_t codec;
    if (!box(in, &stsd, &codec, &sample) || sample.end - sample.at < 28 ||
        !read_at(in, sample.at + 24, raw, 4))
        return 0;
    if (codec == ATOM('m','p','4','a'))
        t->format = SHARED_AAC;
    else if (codec == ATOM('a','l','a','c'))
        t->format = SHARED_ALAC;
    else
        return 0;
    t->sample_rate = be(raw, 2);
    t->duration_ms = millis(duration, scale);
    return t->sample_rate && t->duration_ms;
}

static int m4a(struct input *in, struct shared_track *t)
{
    static const uint32_t tags[] = {
        ATOM(0xa9,'n','a','m'), ATOM(0xa9,'a','l','b'), ATOM(0xa9,'A','R','T'), ATOM('a','A','R','T'),
        ATOM(0xa9,'g','e','n'), ATOM('t','r','k','n'), 0, ATOM('d','i','s','k'), 0, ATOM(0xa9,'d','a','y'),
    };
    struct span moov, track;
    if (!find_box(in, (struct span){0, in->size}, ATOM('m','o','o','v'), &moov))
        return 0;
    struct span child = moov;
    uint32_t type;
    int ok = 0;
    while (box(in, &child, &type, &track))
        if (type == ATOM('t','r','a','k') && (ok = m4a_track(in, track, t)))
            break;
    if (!ok)
        return 0;
    struct span udta, meta, ilst, item, data;
    if (!find_box(in, moov, ATOM('u','d','t','a'), &udta) ||
        !find_box(in, udta, ATOM('m','e','t','a'), &meta) || meta.end - meta.at < 4)
        return 1;
    meta.at += 4;
    if (!find_box(in, meta, ATOM('i','l','s','t'), &ilst))
        return 1;
    while (box(in, &ilst, &type, &item))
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
            if ((i == TRACK || i == DISC) && n >= 6) {
                if (i == TRACK) { t->track = be(raw + 2, 2); t->tracks = be(raw + 4, 2); }
                else { t->disc = be(raw + 2, 2); t->discs = be(raw + 4, 2); }
            } else if (i != TRACK && i != DISC) {
                save_tag(t, i, raw, n);
            }
            break;
        }
    return 1;
}

int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int allow_flac,
                          struct shared_track *track)
{
    const char *ext = path->text + extension;
    int type = shared_audio_type(ext, strlen(ext), allow_flac);
    int (*parse)(struct input *, struct shared_track *) =
        type == SHARED_MP3 ? mp3 : type == SHARED_FLAC ? flac : type == SHARED_AAC ? m4a : NULL;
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
