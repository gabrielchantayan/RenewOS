/* SPDX-License-Identifier: GPL-3.0-only */
#include "tag_reader.h"
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include "../../../payload/rvx/shared_path.h"
#ifdef __arm__
#include "../../../payload/usb_mode.h"
#endif

struct tag_reader *tag_open(const char *path)
{
#ifdef __arm__
    if (!cfw_disk_idle()) return NULL;
#endif
    struct legacy_path source = {0};
    if (!path || *path != '/') return NULL;
    size_t n = strlen(path);
    if (n >= sizeof source.text) return NULL;
    memcpy(source.text, path, n + 1);
    void *file;
    if (File_OpenLegacyPath(&source, 0x64617461, 1, &file)) return NULL;
    uint32_t size;
    struct tag_reader *r = NULL;
    if (!File_GetLegacyHandleSize(file, &size) && size)
        r = rv_alloc(renew_shell->owner, sizeof *r);
    if (!r) {
        File_CloseLegacyHandle(file);
        return NULL;
    }
    r->file = file;
    r->size = size;
    r->reads = r->start = r->end = 0;
    return r;
}

void tag_close(struct tag_reader *r)
{
    File_CloseLegacyHandle(r->file);
    rv_free(renew_shell->owner, r);
}

/* Bound both I/O and seeks even for adversarial sparse containers. Large
 * artwork and media payloads are skipped by offset, never scanned. */
int tag_read(struct tag_reader *r, uint32_t at, void *out, uint32_t n)
{
    if (at > r->size || n > r->size - at) return 0;
    uint8_t *dst = out;
    while (n) {
        if (at < r->start || at >= r->end) {
            uint32_t want = r->size - at, got = 0;
            if (want > sizeof r->buffer) want = sizeof r->buffer;
            if (r->reads >= 128 || (r->end != at && File_SeekLegacyHandle64(r->file, at, 0)) ||
                File_ReadLegacyHandle(r->file, r->buffer, want, 0, &got) || !got || got > want) {
                r->reads = 128;
                r->start = r->end = 0;
                return 0;
            }
            r->reads++;
            r->start = at;
            r->end = at + got;
        }
        uint32_t take = r->end - at;
        if (take > n) take = n;
        memcpy(dst, r->buffer + (at - r->start), take);
        at += take;
        dst += take;
        n -= take;
    }
    return 1;
}

uint32_t tag_be(const uint8_t *p, unsigned bytes)
{
    uint32_t v = 0;
    while (bytes--) v = v << 8 | *p++;
    return v;
}

uint32_t tag_sync(const uint8_t *p)
{
    if (tag_be(p, 4) & 0x80808080u) return UINT32_MAX;
    return (uint32_t)p[0] << 21 | (uint32_t)p[1] << 14 | (uint32_t)p[2] << 7 | p[3];
}

int tag_box(struct tag_reader *r, struct tag_span parent, const char name[4], struct tag_span *body)
{
    uint32_t at = parent.at, end = parent.end;
    if (at > end || end > r->size) return 0;
    for (unsigned i = 0; i < 512 && end - at >= 8; i++) {
        uint8_t h[16];
        if (!tag_read(r, at, h, 8)) return 0;
        uint32_t size = tag_be(h, 4), header = 8;
        if (size == 1) {
            if (end - at < 16 || !tag_read(r, at + 8, h + 8, 8) || tag_be(h + 8, 4)) return 0;
            size = tag_be(h + 12, 4);
            header = 16;
        } else if (!size) {
            size = end - at;
        }
        if (size < header || size > end - at) return 0;
        if (!memcmp(h + 4, name, 4)) {
            *body = (struct tag_span){at + header, at + size};
            return 1;
        }
        at += size;
    }
    return 0;
}

int tag_flac(struct tag_reader *r, unsigned type, struct tag_span *out)
{
    uint8_t h[10];
    uint32_t at = 0;
    if (!tag_read(r, 0, h, 10)) return 0;
    if (!memcmp(h, "ID3", 3)) {
        uint32_t n = tag_sync(h + 6);
        if (n > r->size - 10) return 0;
        at = 10 + n + (h[3] == 4 && (h[5] & 16) ? 10 : 0);
        if (!tag_read(r, at, h, 4)) return 0;
    }
    if (memcmp(h, "fLaC", 4)) return 0;
    at += 4;
    for (unsigned i = 0; i < 256; i++) {
        if (!tag_read(r, at, h, 4)) return 0;
        uint32_t n = tag_be(h + 1, 3);
        at += 4;
        if (n > r->size - at) return 0;
        if ((h[0] & 127u) == type) {
            *out = (struct tag_span){at, at + n};
            return 1;
        }
        if (h[0] & 128) break;
        at += n;
    }
    return 0;
}

/* Before v2.4 a tag-level escape can change the physical length of any
 * frame, even its header. Count logical bytes while advancing on disk. */
static int pull(struct tag_reader *r, struct tag_span *s, uint8_t *out, unsigned n, int escaped)
{
    if (n > s->end - s->at) return 0;
    if (!escaped) {
        if (out && !tag_read(r, s->at, out, n)) return 0;
        s->at += n;
        return 1;
    }
    while (n--) {
        uint8_t b;
        if (s->at == s->end || !tag_read(r, s->at++, &b, 1)) return 0;
        if (out) *out++ = b;
        if (b == 255 && s->at < s->end) {
            if (!tag_read(r, s->at, &b, 1)) return 0;
            if (!b) s->at++;
        }
    }
    return 1;
}

int tag_id3(struct tag_reader *r, const char name[4], tag_visit visit, void *ctx)
{
    uint8_t h[10];
    if (!tag_read(r, 0, h, 10) || memcmp(h, "ID3", 3)) return 0;
    unsigned v = h[3], flags = h[5], size = tag_sync(h + 6);
    if (v < 2 || v > 4 || size > r->size - 10) return 0;
    if (v == 2 && memcmp(name, "USLT", 4)) return 0;
    struct tag_span s = {10, 10 + size};
    int escaped = v < 4 && (flags & 128);
    if (flags & 64) {
        if (v == 2 || !pull(r, &s, h, 4, escaped)) return 0;
        unsigned ext = v == 3 ? tag_be(h, 4) : tag_sync(h) - 4;
        if (ext < (v == 3 ? 6u : 2u) || !pull(r, &s, NULL, ext, escaped)) return 0;
    }
    int found = 0;
    for (unsigned i = 0; s.at < s.end; i++) {
        if (!tag_read(r, s.at, h, 1)) return 0;
        if (!*h) break; /* padding */
        if (i == 512 || !pull(r, &s, h, v == 2 ? 6 : 10, escaped)) return 0;
        unsigned n = v == 4 ? tag_sync(h + 4) : v == 3 ? tag_be(h + 4, 4) : tag_be(h + 3, 3);
        if (!n || n > s.end - s.at) return 0;
        int match = v == 2 ? !memcmp(h, "ULT", 3) : !memcmp(h, name, 4);
        unsigned f = v == 2 ? 0 : h[9];
        if (!match || n > TAG_FIELD_MAX || (f & (v == 4 ? 0x0c : 0xc0))) {
            /* Skip compressed/encrypted frames, not just their flags. */
            if (!pull(r, &s, NULL, n, escaped)) return 0;
            continue;
        }
        uint8_t *data = rv_alloc(renew_shell->owner, n);
        if (!data) return 0;
        int ok = pull(r, &s, data, n, escaped);
        if (ok && v == 4 && ((flags & 128) || (f & 2))) {
            unsigned decoded = 0;
            for (unsigned j = 0; j < n; j++) {
                data[decoded++] = data[j];
                if (data[j] == 255 && j + 1 < n && !data[j + 1]) j++;
            }
            n = decoded;
        }
        unsigned skip = v == 4 ? !!(f & 64) + 4 * (f & 1) : !!(f & 32);
        int stop = ok && n > skip && visit(data + skip, n - skip, v, ctx);
        rv_free(renew_shell->owner, data);
        if (!ok || n <= skip) return 0;
        if (stop) return 1;
        found = 1;
    }
    return found;
}

static unsigned word(const uint8_t *p, unsigned enc)
{
    return enc == TAG_UTF16LE ? p[0] | (unsigned)p[1] << 8 : tag_be(p, 2);
}

int tag_text(char *out, unsigned capacity, const uint8_t *p, unsigned n, unsigned enc)
{
    if (!capacity) return 0;
    if (enc == TAG_UTF8) {
        if (n >= 3 && !memcmp(p, "\xef\xbb\xbf", 3)) {
            p += 3;
            n -= 3;
        }
        /* The catalog validator excludes all controls. Lyrics also allow
         * line breaks and tabs, but never feed malformed UTF-8 to layout. */
        unsigned at = 0;
        while (at < n && p[at]) {
            unsigned start = at;
            while (at < n && p[at] >= 32) at++;
            if (!shared_utf8(p + start, at - start)) goto invalid;
            if (at == n || !p[at]) break;
            if (p[at] != '\r' && p[at] != '\n' && p[at] != '\t') goto invalid;
            at++;
        }
        if (at >= capacity) {
            at = capacity - 1;
            while (at && (p[at] & 0xc0) == 0x80) at--;
        }
        if ((const uint8_t *)out != p) memmove(out, p, at);
        out[at] = 0;
        return at != 0;
    }
    if (enc > TAG_UTF16LE) goto invalid;
    if (enc != TAG_LATIN1) {
        if (n < 2 || (n & 1)) goto invalid;
        unsigned bom = tag_be(p, 2);
        if (bom == 0xfeff || bom == 0xfffe) {
            enc = bom == 0xfeff ? TAG_UTF16BE : TAG_UTF16LE;
            p += 2;
            n -= 2;
        } else if (enc == TAG_UTF16) goto invalid;
    }
    unsigned used = 0;
    while (n) {
        unsigned cp;
        if (enc == TAG_LATIN1) {
            cp = *p++;
            n--;
        } else {
            cp = word(p, enc);
            p += 2;
            n -= 2;
            if (cp >= 0xd800 && cp < 0xe000) {
                if (cp >= 0xdc00 || !n) goto invalid;
                unsigned low = word(p, enc);
                if (low < 0xdc00 || low >= 0xe000) goto invalid;
                cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
                p += 2;
                n -= 2;
            }
        }
        if (!cp) break;
        unsigned bytes = cp < 128 ? 1 : cp < 2048 ? 2 : cp < 65536 ? 3 : 4;
        if (bytes >= capacity - used) break;
        for (unsigned j = bytes - 1; j; j--) {
            out[used + j] = (char)(0x80 | (cp & 63));
            cp >>= 6;
        }
        static const uint8_t lead[] = {0, 0, 0xc0, 0xe0, 0xf0};
        out[used] = (char)(lead[bytes] | cp);
        used += bytes;
    }
    out[used] = 0;
    return used != 0;
invalid:
    *out = 0;
    return 0;
}
