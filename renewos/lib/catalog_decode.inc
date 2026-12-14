/* SPDX-License-Identifier: GPL-3.0-only */
/* Streaming RGB565 image decoders and tag locators adapted from the GPL
 * renew_art.c in patches/extensions/renew-ui.patch. No Apple UI objects,
 * bitmap cache, or filename policy live here. */
/* ---- Streaming reader over a file slice [base, base + len) ---- */

/* Yield between complete units of work. Also bound malformed inputs that
 * never reach a unit boundary (e.g. endless empty chunks or JPEG padding). */
enum { SLICE_REFILLS = 6, MAX_REFILLS = 32, PNG_SLICE_BYTES = 8192, JPEG_SLICE_MCUS = 32 };
enum { IMAGE_BAD, IMAGE_DONE, IMAGE_PARTIAL };
enum { FORMAT_NONE, FORMAT_LOCATE, FORMAT_JPEG, FORMAT_PNG, FORMAT_BMP };

static void stream_slice(struct art_stream *s, uint32_t base, uint32_t len, int unsync)
{
    s->base = base;
    s->len = len;
    s->buf_start = s->buf_len = s->pos = 0;
    s->unsync = unsync;
    s->after_ff = 0;
}

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t le16(const uint8_t *p) { return (uint32_t)p[1] << 8 | p[0]; }
static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static uint16_t pack_rgb565(int r, int g, int b)
{
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

static int stream_read_at(struct art_stream *s, uint32_t at, void *out, uint32_t n)
{
    if (at > s->len || n > s->len - at)
        return 0;
    uint8_t *dst = (uint8_t *)out;
    uint8_t *buffer = s->ahead ? s->ahead : s->buf;
    while (n) {
        if (at < s->buf_start || at >= s->buf_start + s->buf_len) {
            /* A normal image is seekable. For an unsynchronised ID3 image,
             * filter the physical bytes in place, retaining logical buffer
             * offsets even across an FF 00 pair split at a read boundary. */
            if (s->refills >= MAX_REFILLS || s->io_error) {
                /* Short transfers can exhaust the hard cap mid-unit.
                 * That is not evidence the source has no picture. */
                s->io_error = true;
                return 0;
            }
            uint32_t pos = s->base + at;
            if (s->unsync) {
                if (!s->buf_len || at < s->buf_start) {
                    s->buf_start = s->after_ff = 0;
                    pos = s->base;
                } else {
                    s->buf_start += s->buf_len;
                    pos = s->next;
                }
            } else {
                s->buf_start = at;
            }
            uint32_t chunk = s->len - (pos - s->base);
            uint32_t window = s->ahead ? ART_NP_PIXELS * sizeof(uint16_t) : sizeof s->buf;
            if (chunk > window)
                chunk = window;
            s->buf_len = 0;
            if (!chunk)
                return 0;
            /* A CPU-only turn must not stat, reopen and seek a large song.
             * Recheck the source stamp before mixing in any new bytes. */
            if (!s->file) {
                uint32_t stat[0x48 / 4];
                if (File_GetStat(s->source, stat, NULL) || stat[2] != s->time ||
                    stat[6] != s->bytes || File_OpenLegacyPath(s->source, 0x64617461, 1, &s->file)) {
                    s->file = NULL;
                    s->io_error = true;
                    return 0;
                }
            }
            s->refills++;
            uint32_t got = 0;
            if (((s->seek || s->next != pos) && File_SeekLegacyHandle64(s->file, (int64_t)pos, 0)) ||
                File_ReadLegacyHandle(s->file, buffer, chunk, 0, &got) || !got) {
                s->io_error = true;
                return 0;
            }
            if (got > sizeof s->buf && s->refills < SLICE_REFILLS)
                s->refills = SLICE_REFILLS;
            s->seek = false;
            s->next = pos + got;
            s->buf_len = got;
            if (s->unsync) {
                unsigned nout = 0;
                for (unsigned i = 0; i < got; i++) {
                    uint8_t b = buffer[i];
                    if (!s->after_ff || b)
                        buffer[nout++] = b;
                    s->after_ff = b == 0xff;
                }
                s->buf_len = nout;
                if (!nout)
                    return 0;
                if (at >= s->buf_start + nout)
                    continue;
            }
        }
        uint32_t off = at - s->buf_start;
        uint32_t avail = s->buf_len - off;
        uint32_t take = n < avail ? n : avail;
        memcpy(dst, buffer + off, take);
        dst += take;
        at += take;
        n -= take;
    }
    return 1;
}

static int stream_get(struct art_stream *s)
{
    if (s->pos >= s->len)
        return -1;
    if (s->pos < s->buf_start || s->pos >= s->buf_start + s->buf_len) {
        uint8_t b;
        if (!stream_read_at(s, s->pos, &b, 1))
            return -1;
        s->pos++;
        return b;
    }
    return (s->ahead ? s->ahead : s->buf)[s->pos++ - s->buf_start];
}

static int stream_read(struct art_stream *s, void *out, uint32_t n)
{
    if (!stream_read_at(s, s->pos, out, n))
        return 0;
    s->pos += n;
    return 1;
}

static int stream_skip(struct art_stream *s, uint32_t n)
{
    if (n > s->len - s->pos)
        return 0;
    s->pos += n;
    return 1;
}

/* ---- Nearest/box RGB565 output canvas (center-cropped square) ---- */

struct art_canvas {
    uint16_t *out;
    int edge;      /* 128 or 40 */
    int src_w;
    int src_h;
    int crop_x;
    int crop_y;
    int crop_edge;
};

static void canvas_init(struct art_canvas *c, uint16_t *out, int edge, int w, int h)
{
    c->out = out;
    c->edge = edge;
    c->src_w = w;
    c->src_h = h;
    c->crop_edge = w < h ? w : h;
    c->crop_x = (w - c->crop_edge) / 2;
    c->crop_y = (h - c->crop_edge) / 2;
    memset(out, 0, (size_t)edge * (size_t)edge * sizeof(uint16_t));
}

/* =========================================================================
 * 1. BMP DECODER (16/24/32-bit uncompressed, top-down or bottom-up)
 * ========================================================================= */
static int decode_bmp(struct art_stream *s, uint16_t *out, int edge)
{
    uint8_t *hdr = s->bmp;
    if (!s->row && !stream_read_at(s, 0, hdr, 54))
        return IMAGE_BAD;
    uint32_t pix_off = le32(hdr + 10);
    int32_t w = (int32_t)le32(hdr + 18);
    int32_t h = (int32_t)le32(hdr + 22);
    uint16_t bpp = (uint16_t)le16(hdr + 28);
    uint32_t comp = le32(hdr + 30);
    int top_down = 0;
    if (h < -4096)
        return 0;
    if (h < 0) {
        top_down = 1;
        h = -h;
    }
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || (comp != 0 && comp != 3))
        return 0;
    if (bpp != 16 && bpp != 24 && bpp != 32)
        return 0;
    uint32_t row_stride = (((uint32_t)w * bpp + 31u) / 32u) * 4u;
    if (pix_off > s->len || row_stride * (uint32_t)h > s->len - pix_off)
        return 0;
    int crop = w < h ? w : h;
    uint8_t px[4];
    for (unsigned rows = 0; s->row < (unsigned)edge; s->row++, rows++) {
        if (rows && (rows == 16 || s->refills >= SLICE_REFILLS))
            return IMAGE_PARTIAL;
        int dy = top_down ? (int)s->row : edge - 1 - (int)s->row;
        int sy = (h - crop) / 2 + dy * crop / edge;
        int file_row = top_down ? sy : (h - 1 - sy);
        uint32_t row_off = pix_off + (uint32_t)file_row * row_stride;
        for (int dx = 0; dx < edge; dx++) {
            int sx = (w - crop) / 2 + dx * crop / edge;
            uint32_t off = row_off + (uint32_t)sx * (bpp / 8u);
            if (!stream_read_at(s, off, px, bpp / 8u))
                return 0;
            uint16_t rgb;
            if (bpp == 16) {
                uint16_t v = (uint16_t)le16(px);
                if (comp == 3)
                    rgb = v;
                else
                    rgb = (uint16_t)(((v & 0x7c00) << 1) | ((v & 0x03e0) << 1) | (v & 0x001f));
            } else {
                rgb = pack_rgb565(px[2], px[1], px[0]);
            }
            out[dy * edge + dx] = rgb;
        }
    }
    return 1;
}

/* =========================================================================
 * 2. FAST INTEGER JPEG DECODER (Baseline SOF0/SOF1 + Progressive SOF2 DC)
 *    - Supports 1/1, 1/2, 1/4, 1/8 downscaled decoding directly into RGB565!
 *    - One saved entropy state; stop at MCU boundaries.
 * ========================================================================= */

enum { JPG_LOOK_BITS = 8, JPG_LOOK_SIZE = 1 << JPG_LOOK_BITS };

struct jpg_huff {
    uint16_t lookup[JPG_LOOK_SIZE]; /* symbol << 8 | length; zero for long/invalid codes */
    uint8_t bits[17];
    uint8_t vals[256];
    uint16_t mincode[17];
    int32_t maxcode[17];
    int16_t valptr[17];
    int valid;
};

struct jpg_comp {
    uint8_t id;
    uint8_t hs, vs;
    uint8_t qt;
    uint8_t td, ta;
    int16_t dc_pred;
};

struct jpg_dec {
    struct art_stream *s;
    int width, height;
    int progressive;
    int ncomp;
    struct jpg_comp comp[3];
    int max_h, max_v;
    uint16_t qt[4][64];
    uint16_t restart_interval;
    uint32_t bitbuf;
    int bitcnt;
    int eof;
    int scale_shift; /* 0 = 8x8, 1 = 4x4, 2 = 2x2, 3 = 1x1 (DC only) */
    int dc_only, sos_al, mx, my, mcu_count;
    struct art_canvas canvas;
    struct jpg_huff huff_dc[2];
    struct jpg_huff huff_ac[2];
    uint8_t projection[4097];
};

static const uint8_t jpg_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

static void jpg_build_huff(struct jpg_huff *h)
{
    int code = 0, p = 0, filled = 0;
    for (int l = 1; l <= 16; l++) {
        if (h->bits[l]) {
            if (l <= JPG_LOOK_BITS) {
                /* Canonical codes tile the prefix space in order. Bound each
                 * run even if a corrupt DHT oversubscribes that space. */
                int run = 1 << (JPG_LOOK_BITS - l);
                for (int i = 0; i < h->bits[l] && filled + run <= JPG_LOOK_SIZE; i++) {
                    uint16_t entry = (uint16_t)(h->vals[p + i] << 8 | l);
                    int end = filled + run;
                    while (filled < end)
                        h->lookup[filled++] = entry;
                }
            }
            h->valptr[l] = (int16_t)p;
            h->mincode[l] = (uint16_t)code;
            p += h->bits[l];
            code += h->bits[l];
            h->maxcode[l] = code - 1;
        } else {
            h->maxcode[l] = -1;
        }
        code <<= 1;
    }
    /* DHT can redefine an existing table. */
    memset(h->lookup + filled, 0, (JPG_LOOK_SIZE - filled) * sizeof h->lookup[0]);
    h->valid = 1;
}

static void jpg_refill(struct jpg_dec *j)
{
    while (j->bitcnt <= 24) {
        int c = stream_get(j->s);
        if (c < 0)
            return;
        if (c == 0xff) {
            int next = stream_get(j->s);
            while (next == 0xff)
                next = stream_get(j->s);
            if (next != 0x00) {
                /* Leave a marker for the restart handler. Never fabricate
                 * entropy bytes from a truncated scan. */
                if (next >= 0)
                    j->s->pos -= 2;
                return;
            }
        }
        j->bitbuf = (j->bitbuf << 8) | (uint32_t)c;
        j->bitcnt += 8;
    }
}
static int jpg_get_bits(struct jpg_dec *j, int n)
{
    if (!n)
        return 0;
    if (j->bitcnt < n) {
        jpg_refill(j);
        if (j->bitcnt < n) {
            j->eof = 1;
            return 0;
        }
    }
    j->bitcnt -= n;
    return (int)((j->bitbuf >> j->bitcnt) & ((1u << n) - 1u));
}

static int jpg_extend(int v, int n)
{
    int vt = 1 << (n - 1);
    return v < vt ? v - ((1 << n) - 1) : v;
}

static int jpg_huff_more(struct jpg_dec *j, const struct jpg_huff *h, unsigned prefix)
{
    /* An undefined table has an all-zero lookup. */
    if (!h->valid)
        return -1;
    int bits = j->bitcnt < JPG_LOOK_BITS ? j->bitcnt : JPG_LOOK_BITS;
    int code = (int)(prefix >> (JPG_LOOK_BITS - bits));
    j->bitcnt -= bits;
    for (int l = bits + 1; l <= 16; l++) {
        if (j->bitcnt < 1) {
            jpg_refill(j);
            if (!j->bitcnt)
                return -1;
        }
        j->bitcnt--;
        code = (code << 1) | (int)((j->bitbuf >> j->bitcnt) & 1u);
        if (code >= h->mincode[l] && code <= h->maxcode[l]) {
            int idx = h->valptr[l] + (code - h->mincode[l]);
            return (unsigned)idx < 256u ? h->vals[idx] : -1;
        }
    }
    return -1;
}

static inline int jpg_huff_decode(struct jpg_dec *j, const struct jpg_huff *h)
{
    /* A short code can end just before a marker or EOF. Pad only for
     * indexing; consume real bits and refill only when the code needs it. */
    int shift = j->bitcnt - JPG_LOOK_BITS;
    unsigned prefix = (shift >= 0 ? j->bitbuf >> shift : j->bitbuf << -shift) & (JPG_LOOK_SIZE - 1);
    unsigned entry = h->lookup[prefix];
    int len = entry & 255;
    if (len && len <= j->bitcnt) {
        j->bitcnt -= len;
        return (int)(entry >> 8);
    }
    return jpg_huff_more(j, h, prefix);
}

static int jpg_clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

/* Fast 1D integer IDCT (Loeffler/AAN scaled) for 8x8 block (scale_shift == 0)
 * or fast 2x2 / 4x4 sub-block IDCT for downscaled decoding! */
static void jpg_idct_8x8(const int16_t coef[64], uint8_t out[64])
{
    int32_t tmp[64];
    /* Columns */
    for (int i = 0; i < 8; i++) {
        int32_t s0 = coef[i + 0],  s1 = coef[i + 8],  s2 = coef[i + 16], s3 = coef[i + 24];
        int32_t s4 = coef[i + 32], s5 = coef[i + 40], s6 = coef[i + 48], s7 = coef[i + 56];
        if ((s1 | s2 | s3 | s4 | s5 | s6 | s7) == 0) {
            int32_t dc = s0 * 4;
            tmp[i+0]=tmp[i+8]=tmp[i+16]=tmp[i+24]=tmp[i+32]=tmp[i+40]=tmp[i+48]=tmp[i+56]=dc;
            continue;
        }
        int32_t p2 = s2, p3 = s6;
        int32_t p1 = (p2 + p3) * 2217;
        int32_t t2 = p1 + p3 * -7567;
        int32_t t3 = p1 + p2 * 3135;
        int32_t t0 = (s0 + s4) * 4096;
        int32_t t1 = (s0 - s4) * 4096;
        int32_t x0 = t0 + t3 + 512, x3 = t0 - t3 + 512;
        int32_t x1 = t1 + t2 + 512, x2 = t1 - t2 + 512;
        t0 = s7; t1 = s5; t2 = s3; t3 = s1;
        p3 = t0 + t2; int32_t p4 = t1 + t3;
        p1 = t0 + t3; p2 = t1 + t2;
        int32_t p5 = (p3 + p4) * 4816;
        t0 *= 1223; t1 *= 8410; t2 *= 12586; t3 *= 6149;
        p1 *= -3685; p2 *= -10497;
        p3 = (s7 + s3) * -8034 + p5;
        p4 = (s5 + s1) * -1597 + p5;
        t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;
        tmp[i +  0] = (x0 + t3) >> 10; tmp[i + 56] = (x0 - t3) >> 10;
        tmp[i +  8] = (x1 + t2) >> 10; tmp[i + 48] = (x1 - t2) >> 10;
        tmp[i + 16] = (x2 + t1) >> 10; tmp[i + 40] = (x2 - t1) >> 10;
        tmp[i + 24] = (x3 + t0) >> 10; tmp[i + 32] = (x3 - t0) >> 10;
    }
    /* Rows */
    for (int i = 0; i < 8; i++) {
        int32_t *r = tmp + i * 8;
        int32_t s0 = r[0], s1 = r[1], s2 = r[2], s3 = r[3];
        int32_t s4 = r[4], s5 = r[5], s6 = r[6], s7 = r[7];
        if ((s1 | s2 | s3 | s4 | s5 | s6 | s7) == 0) {
            uint8_t v = (uint8_t)jpg_clamp8(((s0 + 16) >> 5) + 128);
            memset(out + i * 8, v, 8);
            continue;
        }
        int32_t p2 = s2, p3 = s6;
        int32_t p1 = (p2 + p3) * 2217;
        int32_t t2 = p1 + p3 * -7567;
        int32_t t3 = p1 + p2 * 3135;
        int32_t t0 = (s0 + s4) * 4096;
        int32_t t1 = (s0 - s4) * 4096;
        int32_t x0 = t0 + t3 + 65536, x3 = t0 - t3 + 65536;
        int32_t x1 = t1 + t2 + 65536, x2 = t1 - t2 + 65536;
        t0 = s7; t1 = s5; t2 = s3; t3 = s1;
        p1 = t0 + t3; p2 = t1 + t2;
        int32_t p5 = (t0 + t2 + t1 + t3) * 4816;
        int32_t p3b = (t0 + t2) * -8034 + p5;
        int32_t p4b = (t1 + t3) * -1597 + p5;
        t0 *= 1223; t1 *= 8410; t2 *= 12586; t3 *= 6149;
        p1 *= -3685; p2 *= -10497;
        t3 += p1 + p4b; t2 += p2 + p3b; t1 += p2 + p4b; t0 += p1 + p3b;
        uint8_t *o = out + i * 8;
        o[0] = (uint8_t)jpg_clamp8(((x0 + t3) >> 17) + 128);
        o[7] = (uint8_t)jpg_clamp8(((x0 - t3) >> 17) + 128);
        o[1] = (uint8_t)jpg_clamp8(((x1 + t2) >> 17) + 128);
        o[6] = (uint8_t)jpg_clamp8(((x1 - t2) >> 17) + 128);
        o[2] = (uint8_t)jpg_clamp8(((x2 + t1) >> 17) + 128);
        o[5] = (uint8_t)jpg_clamp8(((x2 - t1) >> 17) + 128);
        o[3] = (uint8_t)jpg_clamp8(((x3 + t0) >> 17) + 128);
        o[4] = (uint8_t)jpg_clamp8(((x3 - t0) >> 17) + 128);
    }
}

/* Fast 2x2 IDCT (scale_shift == 2: 1/4 resolution, super fast & crisp for covers!). */
static void jpg_idct_2x2(const int16_t coef[64], uint8_t out[4])
{
    int32_t dc = coef[0] * 256;
    int32_t acx = coef[1] * 231; /* cos(pi/4) ~ 0.906 * 256 */
    int32_t acy = coef[8] * 231;
    int32_t acxy = coef[9] * 208;
    out[0] = (uint8_t)jpg_clamp8(((dc + acx + acy + acxy + 1024) >> 11) + 128);
    out[1] = (uint8_t)jpg_clamp8(((dc - acx + acy - acxy + 1024) >> 11) + 128);
    out[2] = (uint8_t)jpg_clamp8(((dc + acx - acy - acxy + 1024) >> 11) + 128);
    out[3] = (uint8_t)jpg_clamp8(((dc - acx - acy + acxy + 1024) >> 11) + 128);
}

static uint16_t ycbcr_to_rgb565(int y, int cb, int cr)
{
    cb -= 128;
    cr -= 128;
    int r = y + ((cr * 359) >> 8);
    int g = y - ((cb * 88 + cr * 183) >> 8);
    int b = y + ((cb * 454) >> 8);
    return pack_rgb565(r, g, b);
}

static int jpg_decode_block(struct jpg_dec *j, struct jpg_comp *c, int16_t coef[64],
                            int dc_only, int al)
{
    if (j->scale_shift == 0)
        memset(coef, 0, 64 * sizeof(int16_t));
    else if (j->scale_shift == 2)
        coef[1] = coef[8] = coef[9] = 0;
    int t = jpg_huff_decode(j, &j->huff_dc[c->td]);
    if (t < 0 || t > 15)
        return 0;
    int diff = t ? jpg_extend(jpg_get_bits(j, t), t) : 0;
    c->dc_pred = (int16_t)(c->dc_pred + diff * (1 << al));
    const uint16_t *qt = j->qt[c->qt];
    int dc = c->dc_pred * (int)qt[0];
    if (dc < -2048 || dc > 2047)
        return 0;
    coef[0] = (int16_t)dc;
    if (dc_only)
        return 1;
    /* The 2x2 IDCT reads zigzag positions 1, 2 and 4; DC uses none. */
    int last = j->scale_shift == 0 ? 63 : j->scale_shift == 2 ? 4 : 0;
    const struct jpg_huff *ac_table = &j->huff_ac[c->ta];
    int k = 1;
    while (k < 64) {
        int rs = jpg_huff_decode(j, ac_table);
        if (rs < 0)
            return 0;
        int r = rs >> 4, s = rs & 0xf;
        if (!s) {
            if (r == 15) {
                k += 16;
                continue;
            }
            break; /* EOB */
        }
        k += r;
        if (k >= 64)
            break;
        if (k <= last && (last != 4 || k != 3)) {
            int val = jpg_extend(jpg_get_bits(j, s), s);
            int ac = val * (int)qt[k];
            if (ac < -2048 || ac > 2047)
                return 0;
            coef[jpg_zigzag[k]] = (int16_t)ac;
        } else if (j->bitcnt >= s) {
            j->bitcnt -= s;
        } else {
            (void)jpg_get_bits(j, s); /* retain refill and truncation checks */
        }
        k++;
    }
    return 1;
}

static int jpeg_header(struct art_stream *s, uint16_t *out, int edge, struct jpg_dec *j)
{
    uint8_t b2[2];
    if (!j->s) {
        j->s = s;
        s->pos = 2; /* SOI was checked by decode_stream. */
    }
    int sos_ss = 0, sos_se = 63, sos_al = 0;
    int got_sof = j->width != 0, got_sos = 0;

    while (!got_sos) {
        if (s->refills >= SLICE_REFILLS)
            return IMAGE_PARTIAL;
        int c = stream_get(s);
        if (c < 0)
            return 0;
        if (c != 0xff)
            continue;
        int marker = stream_get(s);
        while (marker == 0xff)
            marker = stream_get(s);
        if (marker < 0 || marker == 0xd9)
            return 0;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd8))
            continue;
        if (!stream_read(s, b2, 2))
            return 0;
        uint32_t seg_len = be16(b2);
        if (seg_len < 2)
            return 0;
        uint32_t seg_end = s->pos + seg_len - 2;
        if (seg_end > s->len)
            return 0;

        if (marker == 0xc0 || marker == 0xc1 || marker == 0xc2) {
            uint8_t p[16];
            if (seg_len < 8 || !stream_read(s, p, 6))
                return 0;
            if (p[0] != 8)
                return 0;
            j->progressive = (marker == 0xc2);
            j->height = (int)be16(p + 1);
            j->width = (int)be16(p + 3);
            j->ncomp = p[5];
            if (j->width <= 0 || j->height <= 0 || j->width > 4096 || j->height > 4096 ||
                (j->ncomp != 1 && j->ncomp != 3))
                return 0;
            j->max_h = j->max_v = 1;
            for (int i = 0; i < j->ncomp; i++) {
                uint8_t ci[3];
                if (!stream_read(s, ci, 3))
                    return 0;
                j->comp[i].id = ci[0];
                j->comp[i].hs = ci[1] >> 4;
                j->comp[i].vs = ci[1] & 0xf;
                j->comp[i].qt = ci[2] & 3;
                if (!j->comp[i].hs || j->comp[i].hs > 2 || !j->comp[i].vs || j->comp[i].vs > 2)
                    return 0;
                if (j->comp[i].hs > j->max_h) j->max_h = j->comp[i].hs;
                if (j->comp[i].vs > j->max_v) j->max_v = j->comp[i].vs;
            }
            got_sof = 1;
        } else if (marker == 0xdb) {
            while (s->pos < seg_end) {
                int pq_tq = stream_get(s);
                if (pq_tq < 0) return 0;
                int prec = pq_tq >> 4, tq = pq_tq & 3;
                for (int i = 0; i < 64; i++) {
                    if (prec) {
                        if (!stream_read(s, b2, 2)) return 0;
                        j->qt[tq][i] = (uint16_t)be16(b2);
                    } else {
                        int v = stream_get(s);
                        if (v < 0) return 0;
                        j->qt[tq][i] = (uint16_t)v;
                    }
                }
            }
        } else if (marker == 0xc4) {
            while (s->pos < seg_end) {
                int tc_th = stream_get(s);
                if (tc_th < 0) return 0;
                int tc = tc_th >> 4, th = tc_th & 1;
                struct jpg_huff *h = tc ? &j->huff_ac[th] : &j->huff_dc[th];
                if (!stream_read(s, h->bits + 1, 16))
                    return 0;
                int total = 0;
                for (int i = 1; i <= 16; i++)
                    total += h->bits[i];
                if (total > 256 || !stream_read(s, h->vals, (uint32_t)total))
                    return 0;
                jpg_build_huff(h);
            }
        } else if (marker == 0xdd) {
            if (!stream_read(s, b2, 2))
                return 0;
            j->restart_interval = (uint16_t)be16(b2);
        } else if (marker == 0xda) {
            if (!got_sof)
                return 0;
            int ns = stream_get(s);
            if (ns != j->ncomp)
                return 0;
            for (int i = 0; i < ns; i++) {
                uint8_t cs[2];
                if (!stream_read(s, cs, 2))
                    return 0;
                for (int k = 0; k < j->ncomp; k++) {
                    if (j->comp[k].id == cs[0]) {
                        j->comp[k].td = (cs[1] >> 4) & 1;
                        j->comp[k].ta = cs[1] & 1;
                    }
                }
            }
            uint8_t spec[3];
            if (!stream_read(s, spec, 3))
                return 0;
            sos_ss = spec[0];
            sos_se = spec[1];
            sos_al = spec[2] & 0xf;
            got_sos = 1;
        }
        s->pos = seg_end;
    }

    /* The chroma scratch buffers each hold one block per MCU. */
    if (j->ncomp == 3 && (j->comp[1].hs != 1 || j->comp[1].vs != 1 ||
                          j->comp[2].hs != 1 || j->comp[2].vs != 1))
        return 0;
    if (!got_sof || !got_sos || sos_ss != 0)
        return 0;

    int dc_only = j->progressive || (sos_se == 0);
    int min_dim = j->width < j->height ? j->width : j->height;
    if (dc_only || min_dim >= edge * 8)
        j->scale_shift = 3; /* 1x1 DC per 8x8 block (super fast!) */
    else if (min_dim >= edge * 4)
        j->scale_shift = 2; /* 2x2 IDCT per 8x8 block */
    else
        j->scale_shift = 0; /* full 8x8 IDCT */

    j->dc_only = dc_only;
    j->sos_al = sos_al;
    canvas_init(&j->canvas, out, edge, j->width, j->height);
    /* Ceil(source * edge / crop) maps half-open intervals without overlap.
     * Build it once instead of four software divisions per source sample. */
    int dst = 0, limit = 0;
    for (int i = 0; i <= j->canvas.crop_edge; i++) {
        while (limit < i * edge) {
            limit += j->canvas.crop_edge;
            dst++;
        }
        j->projection[i] = (uint8_t)dst;
    }
    return 1;
}

/* Project the boundaries of one MCU axis. Equal endpoints mean the entire
 * interval disappears under the crop or nearest-neighbor downsampling. */
static void jpg_project(const struct jpg_dec *j, uint8_t dst[17], int pos, int count)
{
    for (int i = 0; i <= count; i++, pos += 1 << j->scale_shift) {
        int at = pos < 0 ? 0 : pos > j->canvas.crop_edge ? j->canvas.crop_edge : pos;
        dst[i] = j->projection[at];
    }
}

static void jpg_render_block(const struct jpg_dec *j, const int16_t coef[64], uint8_t dst[64])
{
    if (j->scale_shift == 3)
        dst[0] = (uint8_t)jpg_clamp8(((coef[0] + 4) >> 3) + 128);
    else if (j->scale_shift == 2)
        jpg_idct_2x2(coef, dst);
    else
        jpg_idct_8x8(coef, dst);
}

static int decode_jpeg(struct art_stream *s, struct jpg_dec *j)
{
    int mcu_w = j->max_h * 8, mcu_h = j->max_v * 8;
    int mcus_x = (j->width + mcu_w - 1) / mcu_w;
    int mcus_y = (j->height + mcu_h - 1) / mcu_h;
    int16_t coef[64];
    uint8_t y_blk[4][64], cb_blk[64], cr_blk[64];
    int block_shift = 3 - j->scale_shift;
    int bdim = 1 << block_shift;
    int cols = j->max_h * bdim, rows = j->max_v * bdim;
    uint8_t xs[17], ys[17];
    unsigned units = 0;

    for (; j->my < mcus_y; j->my++, j->mx = 0) {
        jpg_project(j, ys, j->my * mcu_h - j->canvas.crop_y, rows);
        for (; j->mx < mcus_x; j->mx++) {
            if (units == JPEG_SLICE_MCUS || s->refills >= SLICE_REFILLS)
                return IMAGE_PARTIAL;
            units++;
            if (j->restart_interval && j->mcu_count && !(j->mcu_count % j->restart_interval)) {
                j->bitcnt = 0;
                j->bitbuf = 0;
                for (int i = 0; i < j->ncomp; i++)
                    j->comp[i].dc_pred = 0;
                /* Skip 0xFF 0xDn restart marker */
                int c = stream_get(s);
                if (c == 0xff) {
                    int m = stream_get(s);
                    while (m == 0xff)
                        m = stream_get(s);
                } else if (c >= 0 && s->pos > 0) {
                    s->pos--;
                }
            }
            j->mcu_count++;

            jpg_project(j, xs, j->mx * mcu_w - j->canvas.crop_x, cols);
            int visible = xs[0] != xs[cols] && ys[0] != ys[rows];

            /* Always consume and validate coefficients, including predictors
             * for off-canvas blocks. Only the transforms can be omitted. */
            for (int bv = 0; bv < j->max_v; bv++) {
                for (int bh = 0; bh < j->max_h; bh++) {
                    if (!jpg_decode_block(j, &j->comp[0], coef, j->dc_only, j->sos_al))
                        return 0;
                    if (xs[bh * bdim] != xs[(bh + 1) * bdim] &&
                        ys[bv * bdim] != ys[(bv + 1) * bdim])
                        jpg_render_block(j, coef, y_blk[bv * j->max_h + bh]);
                }
            }
            /* The header requires one block per chroma component. */
            for (int ci = 1; ci < j->ncomp; ci++) {
                if (!jpg_decode_block(j, &j->comp[ci], coef, j->dc_only, j->sos_al))
                    return 0;
                if (visible)
                    jpg_render_block(j, coef, ci == 1 ? cb_blk : cr_blk);
            }
            if (!visible)
                continue;

            for (int py = 0; py < rows; py++) {
                int y0 = ys[py], y1 = ys[py + 1];
                if (y0 == y1)
                    continue;
                for (int px = 0; px < cols; px++) {
                    int x0 = xs[px], x1 = xs[px + 1];
                    if (x0 == x1)
                        continue;
                    int bi = (py >> block_shift) * j->max_h + (px >> block_shift);
                    int yi = (py & (bdim - 1)) * bdim + (px & (bdim - 1));
                    int yv = y_blk[bi][yi];
                    uint16_t rgb;
                    if (j->ncomp == 1) {
                        rgb = pack_rgb565(yv, yv, yv);
                    } else {
                        int cx = px >> (j->max_h - 1);
                        int cy = py >> (j->max_v - 1);
                        int ci = cy * bdim + cx;
                        rgb = ycbcr_to_rgb565(yv, cb_blk[ci], cr_blk[ci]);
                    }
                    for (int y = y0; y < y1; y++) {
                        uint16_t *row = j->canvas.out + y * j->canvas.edge;
                        for (int x = x0; x < x1; x++)
                            row[x] = rgb;
                    }
                }
            }
        }
    }
    return !j->eof;
}

/* =========================================================================
 * 3. COMPACT PNG DECODER (RFC1950/1951 inflate + standard PNG filters)
 *    Grayscale, RGB, Palette, Gray+Alpha, RGBA (non-interlaced)
 * ========================================================================= */

struct png_huff {
    uint16_t count[16];
    uint16_t sym[288];
};

static int png_huff_build(struct png_huff *h, const uint8_t *lens, int n)
{
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++)
        if (lens[i] < 16)
            h->count[lens[i]]++;
    h->count[0] = 0;
    uint16_t sum = 0;
    for (int i = 1; i < 16; i++) {
        offs[i] = sum;
        sum = (uint16_t)(sum + h->count[i]);
    }
    for (int i = 0; i < n; i++)
        if (lens[i])
            h->sym[offs[lens[i]]++] = (uint16_t)i;
    return 1;
}

enum { PNG_WIN = 32768, PNG_ROW_MAX = 4096 * 4 + 1 };

struct png_dec {
    struct art_stream *s;
    uint32_t idat_left;
    uint32_t bitbuf;
    int bitcnt;
    int bfinal;
    int btype;
    int block_done;
    int stored_left;
    int match_len;
    int match_dist;
    struct png_huff litlen, dist;
    uint8_t win[PNG_WIN];
    uint32_t win_pos;
    uint8_t cur_row[4096 * 4];
    uint8_t prev_row[4096 * 4];
    uint8_t palette[256 * 3];
    int palette_entries;
    struct art_canvas canvas;
    int width, height, channels, depth, ctype, stride, bpp;
    int next_dy, y, x, filter;
    unsigned blocks;
};



static int png_next_idat_byte(struct png_dec *p)
{
    while (!p->idat_left) {
        /* Skip previous chunk CRC (4), read next chunk len + type (8) */
        if (!stream_skip(p->s, 4))
            return -1;
        uint8_t ch[8];
        if (!stream_read(p->s, ch, 8))
            return -1;
        uint32_t clen = be32(ch);
        if (!memcmp(ch + 4, "IDAT", 4)) {
            p->idat_left = clen;
        } else if (!memcmp(ch + 4, "IEND", 4)) {
            return -1;
        } else {
            if (!stream_skip(p->s, clen))
                return -1;
        }
    }
    p->idat_left--;
    return stream_get(p->s);
}

static int png_bits(struct png_dec *p, int n)
{
    while (p->bitcnt < n) {
        int b = png_next_idat_byte(p);
        if (b < 0)
            return -1;
        p->bitbuf |= (uint32_t)b << p->bitcnt;
        p->bitcnt += 8;
    }
    int v = (int)(p->bitbuf & ((1u << n) - 1u));
    p->bitbuf >>= n;
    p->bitcnt -= n;
    return v;
}

static int png_decode_sym(struct png_dec *p, const struct png_huff *h)
{
    int code = 0, first = 0, idx = 0;
    for (int l = 1; l <= 15; l++) {
        int bit = png_bits(p, 1);
        if (bit < 0)
            return -1;
        code |= bit;
        int cnt = h->count[l];
        if (code >= first && code - cnt < first)
            return h->sym[idx + (code - first)];
        idx += cnt;
        first = (first + cnt) << 1;
        code <<= 1;
    }
    return -1;
}

static int png_start_block(struct png_dec *p)
{
    int bf = png_bits(p, 1);
    int bt = png_bits(p, 2);
    if (bf < 0 || bt < 0 || bt == 3)
        return 0;
    p->bfinal = bf;
    p->btype = bt;
    p->block_done = 0;
    if (bt == 0) {
        p->bitbuf = 0;
        p->bitcnt = 0;
        int l0 = png_next_idat_byte(p), l1 = png_next_idat_byte(p);
        int n0 = png_next_idat_byte(p), n1 = png_next_idat_byte(p);
        if (l0 < 0 || l1 < 0 || n0 < 0 || n1 < 0)
            return 0;
        uint16_t len = (uint16_t)(l0 | (l1 << 8));
        uint16_t nlen = (uint16_t)(n0 | (n1 << 8));
        if ((uint16_t)(len ^ nlen) != 0xffffu)
            return 0;
        p->stored_left = len;
    } else if (bt == 1) {
        uint8_t ll[288], dl[32];
        for (int i = 0; i < 144; i++) ll[i] = 8;
        for (int i = 144; i < 256; i++) ll[i] = 9;
        for (int i = 256; i < 280; i++) ll[i] = 7;
        for (int i = 280; i < 288; i++) ll[i] = 8;
        for (int i = 0; i < 32; i++) dl[i] = 5;
        png_huff_build(&p->litlen, ll, 288);
        png_huff_build(&p->dist, dl, 32);
    } else {
        static const uint8_t ord[19] = {
            16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
        };
        int hlit = png_bits(p, 5) + 257;
        int hdist = png_bits(p, 5) + 1;
        int hclen = png_bits(p, 4) + 4;
        if (hlit < 257 || hlit > 286 || hdist < 1 || hdist > 30 || hclen < 4)
            return 0;
        uint8_t cl[19];
        memset(cl, 0, sizeof cl);
        for (int i = 0; i < hclen; i++) {
            int v = png_bits(p, 3);
            if (v < 0) return 0;
            cl[ord[i]] = (uint8_t)v;
        }
        struct png_huff ch;
        png_huff_build(&ch, cl, 19);
        uint8_t lens[320];
        int i = 0, total = hlit + hdist;
        while (i < total) {
            int sym = png_decode_sym(p, &ch);
            if (sym < 0) return 0;
            if (sym < 16) {
                lens[i++] = (uint8_t)sym;
            } else {
                int rep = 0;
                uint8_t val = 0;
                if (sym == 16) {
                    if (!i) return 0;
                    val = lens[i - 1];
                    rep = png_bits(p, 2) + 3;
                } else if (sym == 17) {
                    rep = png_bits(p, 3) + 3;
                } else {
                    rep = png_bits(p, 7) + 11;
                }
                if (rep < 0 || i + rep > total)
                    return 0;
                while (rep--)
                    lens[i++] = val;
            }
        }
        png_huff_build(&p->litlen, lens, hlit);
        png_huff_build(&p->dist, lens + hlit, hdist);
    }
    return 1;
}

static int png_inflate_byte(struct png_dec *p)
{
    static const uint16_t lbase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t lextra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t dbase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t dextra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    for (;;) {
        if (p->match_len > 0) {
            uint8_t b = p->win[(p->win_pos - (uint32_t)p->match_dist) & (PNG_WIN - 1)];
            p->win[p->win_pos++ & (PNG_WIN - 1)] = b;
            p->match_len--;
            return b;
        }
        if (p->block_done) {
            if (p->bfinal || ++p->blocks > 256)
                return -1;
            if (!png_start_block(p))
                return -1;
        }
        if (p->btype == 0) {
            if (!p->stored_left) {
                p->block_done = 1;
                continue;
            }
            int b = png_next_idat_byte(p);
            if (b < 0) return -1;
            p->stored_left--;
            p->win[p->win_pos++ & (PNG_WIN - 1)] = (uint8_t)b;
            return b;
        }
        int sym = png_decode_sym(p, &p->litlen);
        if (sym < 0) return -1;
        if (sym < 256) {
            p->win[p->win_pos++ & (PNG_WIN - 1)] = (uint8_t)sym;
            return sym;
        }
        if (sym == 256) {
            p->block_done = 1;
            continue;
        }
        int li = sym - 257;
        if (li >= 29) return -1;
        int le = png_bits(p, lextra[li]);
        if (le < 0) return -1;
        int dsym = png_decode_sym(p, &p->dist);
        if (dsym < 0 || dsym >= 30) return -1;
        int de = png_bits(p, dextra[dsym]);
        if (de < 0) return -1;
        p->match_len = lbase[li] + le;
        p->match_dist = dbase[dsym] + de;
        if ((uint32_t)p->match_dist > p->win_pos)
            return -1;
    }
}

static uint8_t png_paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    return pb <= pc ? (uint8_t)b : (uint8_t)c;
}

static int png_header(struct art_stream *s, uint16_t *out, int edge, struct png_dec *p)
{
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (!p->s) {
        p->s = s;
        p->block_done = 1;
        uint8_t hdr[8];
        if (!stream_read(s, hdr, 8) || memcmp(hdr, sig, 8))
            return IMAGE_BAD;
    }
    int w = p->width, h = p->height, depth = p->depth, ctype = p->ctype;
    int found_idat = 0;
    while (!found_idat) {
        if (s->refills >= SLICE_REFILLS)
            return IMAGE_PARTIAL;
        uint8_t ch[8];
        if (!stream_read(s, ch, 8))
            return 0;
        uint32_t clen = be32(ch);
        if (s->len - s->pos < 4 || clen > s->len - s->pos - 4)
            return 0;
        if (!memcmp(ch + 4, "IHDR", 4)) {
            uint8_t ih[13];
            if (clen != 13 || !stream_read(s, ih, 13) || !stream_skip(s, 4))
                return 0;
            p->width = w = (int)be32(ih);
            p->height = h = (int)be32(ih + 4);
            p->depth = depth = ih[8];
            p->ctype = ctype = ih[9];
            if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || ih[12] ||
                (depth != 8 && !(depth == 16 && ctype != 3) &&
                 !((ctype == 0 || ctype == 3) && (depth == 1 || depth == 2 || depth == 4))))
                return 0;
        } else if (!memcmp(ch + 4, "PLTE", 4)) {
            uint32_t take = clen <= sizeof(p->palette) ? clen : sizeof(p->palette);
            if (!stream_read(s, p->palette, take) || !stream_skip(s, clen - take + 4))
                return 0;
            p->palette_entries = (int)(take / 3);
        } else if (!memcmp(ch + 4, "IDAT", 4)) {
            p->idat_left = clen;
            found_idat = 1;
        } else if (!memcmp(ch + 4, "IEND", 4)) {
            return 0;
        } else {
            if (!stream_skip(s, clen + 4))
                return 0;
        }
    }
    int channels = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    int stride = (w * channels * depth + 7) / 8;
    int bpp = (channels * depth + 7) / 8;
    if (!w || !h || !channels || (uint32_t)stride > sizeof(p->cur_row) ||
        (ctype == 3 && !p->palette_entries))
        return 0;
    /* Skip 2-byte zlib header */
    int cmf = png_next_idat_byte(p), flg = png_next_idat_byte(p);
    if (cmf < 0 || flg < 0 || (cmf & 0xf) != 8 || ((cmf * 256 + flg) % 31) != 0)
        return 0;

    canvas_init(&p->canvas, out, edge, w, h);
    p->channels = channels;
    p->stride = stride;
    p->bpp = bpp;
    return 1;
}

static int decode_png(struct png_dec *p)
{
    const struct art_canvas canvas = p->canvas;
    int edge = canvas.edge, channels = p->channels, depth = p->depth, ctype = p->ctype;
    int bpp = p->bpp;
    unsigned left = PNG_SLICE_BYTES;
    p->blocks = 0;
    for (; p->y < canvas.src_h; p->y++, p->x = 0) {
        uint8_t *prev = p->y & 1 ? p->cur_row : p->prev_row;
        uint8_t *row = p->y & 1 ? p->prev_row : p->cur_row;
        if (!p->x) {
            if (!left || p->s->refills >= SLICE_REFILLS || p->blocks >= 32)
                return IMAGE_PARTIAL;
            p->filter = png_inflate_byte(p);
            if (p->filter < 0 || p->filter > 4)
                return IMAGE_BAD;
        }
        int filt = p->filter;
        for (; p->x < p->stride; p->x++) {
            int i = p->x;
            if (i && (!left || p->s->refills >= SLICE_REFILLS || p->blocks >= 32))
                return IMAGE_PARTIAL;
            left--;
            int raw = png_inflate_byte(p);
            if (raw < 0)
                return 0;
            uint8_t a = i >= bpp ? row[i - bpp] : 0;
            uint8_t b = prev[i];
            uint8_t c = i >= bpp ? prev[i - bpp] : 0;
            uint8_t v = (uint8_t)raw;
            if (filt == 1) v = (uint8_t)(v + a);
            else if (filt == 2) v = (uint8_t)(v + b);
            else if (filt == 3) v = (uint8_t)(v + ((a + b) >> 1));
            else if (filt == 4) v = (uint8_t)(v + png_paeth(a, b, c));
            row[i] = v;
        }
        while (p->next_dy < edge) {
            int want_y = canvas.crop_y + p->next_dy * canvas.crop_edge / edge;
            if (want_y > p->y)
                break;
            if (want_y == p->y) {
                for (int dx = 0; dx < edge; dx++) {
                    int sx = canvas.crop_x + (int)(dx * canvas.crop_edge / edge);
                    const uint8_t *px = row + sx * channels * depth / 8;
                    unsigned sample = px[0];
                    if (depth < 8)
                        sample = (sample >> (8 - depth - ((sx * depth) & 7))) & ((1u << depth) - 1);
                    uint16_t rgb;
                    if (ctype == 0 || ctype == 4) {
                        if (depth < 8)
                            sample *= 255u / ((1u << depth) - 1);
                        rgb = pack_rgb565(sample, sample, sample);
                    } else if (ctype == 3) {
                        if (sample >= (unsigned)p->palette_entries)
                            return 0;
                        const uint8_t *color = p->palette + sample * 3;
                        rgb = pack_rgb565(color[0], color[1], color[2]);
                    } else {
                        int step = depth == 16 ? 2 : 1;
                        rgb = pack_rgb565(px[0], px[step], px[step * 2]);
                    }
                    canvas.out[p->next_dy * edge + dx] = rgb;
                }
            }
            p->next_dy++;
        }
        if (p->next_dy >= edge)
            return IMAGE_DONE;
    }
    return IMAGE_BAD;
}

static int decode_stream(struct art_stream *s, uint16_t *out)
{
    if (!s->format) {
        uint8_t magic[4];
        if (!stream_read_at(s, 0, magic, sizeof magic))
            return IMAGE_BAD;
        uint32_t bytes;
        if (magic[0] == 0xff && magic[1] == 0xd8) {
            s->format = FORMAT_JPEG;
            bytes = sizeof(struct jpg_dec);
        } else if (magic[0] == 137 && !memcmp(magic + 1, "PNG", 3)) {
            s->format = FORMAT_PNG;
            bytes = sizeof(struct png_dec);
        } else if (magic[0] == 'B' && magic[1] == 'M') {
            s->format = FORMAT_BMP;
            return decode_bmp(s, out, ART_NP_W);
        } else {
            return IMAGE_BAD;
        }
        /* rv_alloc returns zeroed state, including the initial PNG row. */
        s->codec = rv_alloc(s->self, bytes);
        if (!s->codec) {
            s->io_error = true;
            return IMAGE_BAD;
        }
    }
    if (s->format == FORMAT_BMP)
        return decode_bmp(s, out, ART_NP_W);
    if (!s->header_done) {
        int result = s->format == FORMAT_JPEG ? jpeg_header(s, out, ART_NP_W, s->codec) :
                                                png_header(s, out, ART_NP_W, s->codec);
        if (result != IMAGE_DONE)
            return result;
        s->header_done = true;
    }
    return s->format == FORMAT_JPEG ? decode_jpeg(s, s->codec) : decode_png(s->codec);
}

/* =========================================================================
 * 4. EMBEDDED COVER ART LOCATORS (FLAC / MP3 ID3v2 / M4A)
 * ========================================================================= */

static uint32_t synchsafe(const uint8_t p[4])
{
    return (uint32_t)(p[0] & 0x7f) << 21 | (uint32_t)(p[1] & 0x7f) << 14 |
           (uint32_t)(p[2] & 0x7f) << 7 | (uint32_t)(p[3] & 0x7f);
}

enum locator_stage {
    DETECT, FLAC, ID3, WAV, AIFF,
    MP4_MOOV, MP4_UDTA, MP4_META, MP4_ILST, MP4_COVR, MP4_DATA
};

static int find_embedded_flac(struct art_stream *s, struct art_locator *a)
{
    uint32_t at = a->at;
    for (; a->count < 128; a->count++) {
        if (s->refills >= SLICE_REFILLS) {
            a->at = at;
            return IMAGE_PARTIAL;
        }
        uint8_t bh[4];
        if (!stream_read_at(s, at, bh, 4))
            break;
        int last = bh[0] & 0x80;
        int type = bh[0] & 0x7f;
        uint32_t blen = (uint32_t)bh[1] << 16 | (uint32_t)bh[2] << 8 | bh[3];
        at += 4;
        if (blen > s->len - at)
            break;
        if (type == 6 && blen >= 32) {
            uint8_t p[8];
            uint32_t cur = at;
            if (stream_read_at(s, cur, p, 8)) {
                uint32_t pic_type = be32(p);
                uint32_t mime_len = be32(p + 4);
                if (mime_len > blen - 8)
                    return 0;
                cur += 8 + mime_len;
                if (at + blen - cur >= 4 && stream_read_at(s, cur, p, 4)) {
                    uint32_t desc_len = be32(p);
                    if (desc_len > at + blen - cur - 4 || at + blen - cur - 4 - desc_len < 20)
                        return 0;
                    cur += 4 + desc_len + 16;
                    if (at + blen - cur >= 4 && stream_read_at(s, cur, p, 4)) {
                        uint32_t data_len = be32(p);
                        cur += 4;
                        if (data_len >= 16 && data_len <= at + blen - cur) {
                            if (!a->length || pic_type == 3) {
                                a->offset = cur;
                                a->length = data_len;
                                if (pic_type == 3)
                                    return 1;
                            }
                        }
                    }
                }
            }
        }
        at += blen;
        if (last)
            break;
    }
    return a->length ? IMAGE_DONE : IMAGE_BAD;
}

/* Keep the physical position so the decoder can reopen the image slice.
 * v2.3 counts frame sizes BEFORE escaping; v2.4 counts on-disk bytes. */
static int id3_byte(struct art_stream *s, uint32_t end, int unsync)
{
    if (s->pos >= end)
        return -1;
    int b = stream_get(s);
    if (unsync && b == 255 && s->pos < end) {
        int next = stream_get(s);
        if (next > 0)
            s->pos--;
    }
    return b;
}

static int id3_picture(struct art_stream *s, uint32_t end, int unsync, int pic)
{
    /* Neither an invalid MIME string nor a missing description terminator
     * should cause a scan through an entire APIC payload. */
    if (end - s->pos > 4096)
        end = s->pos + 4096;
    int enc = id3_byte(s, end, unsync);
    if (enc < 0 || enc > 3)
        return -1;
    if (pic) {
        for (unsigned i = 0; i < 3; i++)
            if (id3_byte(s, end, unsync) < 0)
                return -1;
    } else {
        while (id3_byte(s, end, unsync) > 0) {}
    }
    int type = id3_byte(s, end, unsync);
    while (s->pos < end) {
        int a = id3_byte(s, end, unsync);
        int b = enc == 1 || enc == 2 ? id3_byte(s, end, unsync) : 0;
        if (a < 0 || b < 0)
            break;
        if (!a && !b)
            return type;
    }
    return -1;
}

static int id3_begin(struct art_stream *s, struct art_locator *a, uint32_t start, uint32_t size)
{
    uint8_t h[10];
    if (size < 10 || !stream_read_at(s, start, h, 10) || memcmp(h, "ID3", 3) ||
        h[3] < 2 || h[3] > 4)
        return 0;
    uint32_t at = start + 10, n = synchsafe(h + 6);
    uint32_t end = n > size - 10 ? start + size : at + n;
    if (h[5] & 0x40) {
        uint8_t eh[4];
        if (h[3] == 2 || end - at < 4 || !stream_read_at(s, at, eh, 4))
            return 0;
        uint32_t elen = h[3] == 3 ? be32(eh) : synchsafe(eh);
        if (h[3] == 3)
            at += 4;
        if (elen > end - at)
            return 0;
        at += elen;
    }
    a->stage = ID3;
    a->version = h[3];
    a->escaped = (h[5] & 0x80) != 0;
    a->start = start;
    a->at = at;
    a->end = end;
    a->count = 0;
    return 1;
}

static int find_embedded_id3(struct art_stream *s, struct art_locator *a)
{
    int pic = a->version == 2;
    int logical = a->escaped && a->version < 4;
    uint32_t header = pic ? 6 : 10;
    uint32_t at = a->at, end = a->end;
    while (a->count < 512) {
        /* A v2.3 unsynchronised frame size is logical, not physical.
         * Preserve a partial skip instead of rescanning the frame. */
        while (a->skip) {
            if (s->refills >= SLICE_REFILLS)
                return IMAGE_PARTIAL;
            if (id3_byte(s, end, 1) < 0)
                return a->length ? IMAGE_DONE : IMAGE_BAD;
            a->skip--;
            at = s->pos;
        }
        if (end - at < header)
            break;
        if (s->refills >= SLICE_REFILLS) {
            a->at = at;
            return IMAGE_PARTIAL;
        }
        a->count++;
        uint8_t fh[10];
        if (!stream_read_at(s, at, fh, header) || !fh[0])
            break;
        uint32_t flen = pic ? (be32(fh + 2) & 0xffffffu) : be32(fh + 4);
        if (a->version == 4 && !(flen & 0x80808080u))
            flen = synchsafe(fh + 4);
        at += header;
        if (!flen || flen > end - at)
            break;
        int flags = pic ? 0 : fh[9];
        int unsync = a->escaped || (a->version == 4 && (flags & 2));
        int skip = a->version == 4 ? !!(flags & 0x40) + 4 * (flags & 1) : !!(flags & 0x20);
        int unsupported = flags & (a->version == 4 ? 0x0c : 0xc0); /* compressed/encrypted */
        if (!unsupported && flen > (unsigned)skip + 16 &&
            !memcmp(fh, pic ? "PIC" : "APIC", pic ? 3 : 4)) {
            uint32_t fend = logical ? end : at + flen;
            s->pos = at + skip;
            int type = id3_picture(s, fend, unsync, pic);
            if (type >= 0 && fend - s->pos >= 16 && (!a->length || type == 3)) {
                a->offset = s->pos;
                a->length = fend - s->pos;
                a->unsync = unsync;
                if (type == 3)
                    return 1;
            }
        }
        if (!logical) {
            at += flen;
        } else {
            if (at - a->start > 65536 || flen > 65536)
                break;
            s->pos = at;
            a->skip = flen;
        }
    }
    return a->length ? IMAGE_DONE : IMAGE_BAD;
}

static int mp4_find(struct art_stream *s, struct art_locator *a)
{
    static const char tags[][5] = {"moov", "udta", "meta", "ilst", "covr", "data"};
    uint32_t end = a->end;
    while (a->count < 512 && end - a->at >= 8) {
        if (s->refills >= SLICE_REFILLS)
            return IMAGE_PARTIAL;
        a->count++;
        uint32_t at = a->at;
        uint8_t bh[16];
        if (!stream_read_at(s, at, bh, 8))
            return 0;
        uint32_t sz = be32(bh);
        uint32_t hdr = 8;
        if (sz == 1) {
            if (end - at < 16 || !stream_read_at(s, at + 8, bh + 8, 8) || be32(bh + 8))
                return 0;
            sz = be32(bh + 12);
            hdr = 16;
        } else if (!sz) {
            sz = end - at;
        }
        if (sz < hdr || sz > end - at)
            return 0;
        if (!memcmp(bh + 4, tags[a->stage - MP4_MOOV], 4)) {
            a->at = at + hdr;
            a->end = at + sz;
            return IMAGE_DONE;
        }
        a->at += sz;
    }
    return IMAGE_BAD;
}

static int find_embedded_m4a(struct art_stream *s, struct art_locator *a)
{
    /* Apple normally writes moov/udta/meta (FullBox). Older QuickTime
     * writers also put meta directly under moov, without version/flags. */
    for (;;) {
        int result = mp4_find(s, a);
        if (result == IMAGE_PARTIAL)
            return result;
        a->count = 0;
        if (result == IMAGE_BAD || (a->stage == MP4_META && a->end - a->at < 8) ||
            (a->stage == MP4_DATA && a->end - a->at < 24)) {
            if (a->stage == MP4_ILST && !a->quicktime) {
                a->quicktime = true;
                a->at = a->meta;
            } else if (a->stage != MP4_MOOV && !a->direct) {
                a->direct = true;
                a->stage = MP4_META;
                a->at = a->moov;
                a->end = a->moov_end;
            } else {
                return IMAGE_BAD;
            }
            continue;
        }
        if (a->stage == MP4_MOOV) {
            a->moov = a->at;
            a->moov_end = a->end;
        } else if (a->stage == MP4_META) {
            a->quicktime = false;
            a->meta = a->at;
            a->at += 4;
        } else if (a->stage == MP4_DATA) {
            a->offset = a->at + 8;
            a->length = a->end - a->offset;
            return IMAGE_DONE;
        }
        a->stage++;
    }
}

static int find_embedded(struct art_stream *s)
{
    struct art_locator *a = &s->locator;
    uint8_t h[12];
    if (a->stage == DETECT) {
        if (!stream_read_at(s, 0, h, sizeof h))
            return IMAGE_BAD;
        if (!memcmp(h, "ID3", 3)) {
            /* Some FLAC writers prefix the stream with a separate tag. */
            a->start = 0;
            if (!id3_begin(s, a, 0, s->len))
                a->stage = ID3;
        } else if (!memcmp(h, "fLaC", 4)) {
            a->stage = FLAC;
            a->at = 4;
        } else if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) {
            a->stage = WAV;
            a->at = 12;
        } else if (!memcmp(h, "FORM", 4) && !memcmp(h + 8, "AIF", 3)) {
            a->stage = AIFF;
            a->at = 12;
        } else {
            a->stage = MP4_MOOV;
        }
    }
    if (a->stage == WAV || a->stage == AIFF) {
        while (a->count < 128 && a->at < s->len) {
            if (s->refills >= SLICE_REFILLS)
                return IMAGE_PARTIAL;
            if (!stream_read_at(s, a->at, h, 8))
                return IMAGE_BAD;
            a->count++;
            uint32_t len = a->stage == WAV ? le32(h + 4) : be32(h + 4);
            a->at += 8;
            if (len > s->len - a->at)
                return IMAGE_BAD;
            if (!memcmp(h, "ID3 ", 4) || !memcmp(h, "id3 ", 4)) {
                if (!id3_begin(s, a, a->at, len))
                    return IMAGE_BAD;
                break;
            }
            a->at += len;
            if (a->at < s->len)
                a->at += len & 1;
        }
        if (a->stage != ID3)
            return IMAGE_BAD;
    }
    if (a->stage == ID3) {
        int result = a->version ? find_embedded_id3(s, a) : IMAGE_BAD;
        if (result != IMAGE_BAD || a->start)
            return result;
        if (!stream_read_at(s, 0, h, 10))
            return IMAGE_BAD;
        a->at = 10 + synchsafe(h + 6) + (h[3] == 4 && (h[5] & 0x10) ? 10 : 0);
        if (!stream_read_at(s, a->at, h, 4) || memcmp(h, "fLaC", 4))
            return IMAGE_BAD;
        a->stage = FLAC;
        a->at += 4;
        a->count = 0;
    }
    return a->stage == FLAC ? find_embedded_flac(s, a) : find_embedded_m4a(s, a);
}
