#include <limits.h>
#include <stddef.h>
#include "ui_font.h"
#include "ui_font_data.h"
#include "ui_font_cjk.h"

#ifdef RENEW_RVX
/* Module order in hal/renewos/manifest.toml. Never page from a draw hook. */
enum { CJK_MODULE = 1 };
static const struct ui_cjk_atlas *cjk;

int ui_font_open(rv_extension_handle self) {
    if (rv_module_load(self, CJK_MODULE) != RV_OK) return 0;
    const struct ui_cjk_atlas *atlas = rv_module_service(self, CJK_MODULE);
    if (atlas && atlas->lookup && atlas->halves && atlas->left && atlas->right) {
        cjk = atlas;
        return 1;
    }
    rv_module_unload(self, CJK_MODULE);
    return 0;
}

void ui_font_close(rv_extension_handle self) {
    if (cjk) {
        cjk = NULL;
        rv_module_unload(self, CJK_MODULE);
    }
}
#else
static const struct ui_cjk_atlas *const cjk = &embedded_cjk;
#endif

/* Decode next UTF-8 codepoint; advances *p. Returns 0 on NUL. */
static uint32_t utf8_next(const char **p) {
    const uint8_t *s = (const uint8_t *)(*p);
    uint8_t c0 = s[0];
    if (c0 == 0u) return 0u;
    if (c0 < 0x80u) {
        *p = (const char *)(s + 1);
        return c0;
    }
    if (c0 >= 0xC2u && c0 <= 0xDFu && (s[1] & 0xC0u) == 0x80u) {
        *p = (const char *)(s + 2);
        return (((uint32_t)(c0 & 0x1Fu)) << 6) | (uint32_t)(s[1] & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u &&
        !(c0 == 0xE0u && s[1] < 0xA0u) && !(c0 == 0xEDu && s[1] >= 0xA0u)) {
        *p = (const char *)(s + 3);
        return (((uint32_t)(c0 & 0x0Fu)) << 12) |
               (((uint32_t)(s[1] & 0x3Fu)) << 6) |
               (uint32_t)(s[2] & 0x3Fu);
    }
    if (c0 >= 0xF0u && c0 <= 0xF4u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u &&
        !(c0 == 0xF0u && s[1] < 0x90u) && !(c0 == 0xF4u && s[1] >= 0x90u)) {
        *p = (const char *)(s + 4);
        return (((uint32_t)(c0 & 0x07u)) << 18) |
               (((uint32_t)(s[1] & 0x3Fu)) << 12) |
               (((uint32_t)(s[2] & 0x3Fu)) << 6) |
               (uint32_t)(s[3] & 0x3Fu);
    }
    /* Invalid byte: skip 1 */
    *p = (const char *)(s + 1);
    return '?';
}

static const ui_font_face_t *get_face(ui_font_id_t id) {
    unsigned idx = (unsigned)id;
    if (idx >= 4u) idx = 1u;
    return &ui_font_faces[idx];
}

static inline int glyph_advance(const ui_glyph_t *g) {
    return (int)(g->metrics >> UI_GLYPH_OFFSET_BITS);
}

static inline unsigned glyph_offset(const ui_glyph_t *g) {
    return g->metrics & ((1u << UI_GLYPH_OFFSET_BITS) - 1);
}

/* Theme data is a borrowed little-endian image, not a set of pointers.
 * Per face: count, sorted records, tightly packed row bitmaps, zero padding.
 * Publish all four at once so a bad tail cannot replace a working atlas. */
typedef struct {
    uint16_t cp, reserved;
    ui_glyph_t glyph;
} custom_record_t;

typedef struct {
    const custom_record_t *records;
    const uint8_t *bitmap;
    unsigned count;
} custom_face_t;

_Static_assert(sizeof(custom_record_t) == 12, "theme glyph layout");
enum { ASCII_COUNT = 0x7f - 0x20, FACE_COUNT = sizeof(ui_font_faces) / sizeof(*ui_font_faces) };
static custom_face_t custom[FACE_COUNT];

static int custom_ink(const ui_glyph_t *g, const uint8_t *pixels) {
    unsigned stride = (g->w + 1) >> 1;
    for (unsigned y = 0; y < g->h; ++y) {
        for (unsigned i = 0; i < g->w / 2u; ++i)
            if (pixels[i]) return 1;
        if ((g->w & 1) && (pixels[g->w / 2] & 0xf0)) return 1;
        pixels += stride;
    }
    return 0;
}

int ui_font_set_custom(const void *data, unsigned bytes) {
    if (!data) {
        for (unsigned i = 0; i < FACE_COUNT; ++i) custom[i] = (custom_face_t){0};
        return 1;
    }
    if (((uintptr_t)data & 3) || bytes > 256u * 1024) return 0;
    const uint8_t *p = data;
    custom_face_t next[FACE_COUNT];
    for (unsigned i = 0; i < FACE_COUNT; ++i) {
        if (bytes < 4) return 0;
        unsigned count = p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
        p += 4;
        bytes -= 4;
        if (count < ASCII_COUNT || count > bytes / sizeof(custom_record_t)) return 0;
        const custom_record_t *records = (const void *)p;
        p += count * sizeof(*records);
        bytes -= count * sizeof(*records);
        next[i] = (custom_face_t){records, p, count};
        unsigned offset = 0;
        for (unsigned j = 0; j < count; ++j) {
            unsigned cp = records[j].cp;
            const ui_glyph_t *g = &records[j].glyph;
            if (records[j].reserved || (cp >= 0xd800 && cp <= 0xdfff) ||
                (j < ASCII_COUNT ? cp != j + 0x20 : cp <= records[j - 1].cp) ||
                glyph_offset(g) != offset || !glyph_advance(g) || glyph_advance(g) > 32 * 16 ||
                g->w > 40 || g->x_off < -8 || g->x_off > 8 ||
                g->y_off < 0 || g->y_off + g->h > ui_font_faces[i].line_height) return 0;
            unsigned size = ((g->w + 1) >> 1) * g->h;
            if (size > bytes - offset) return 0;
            if (cp == ' ' || cp == 0xa0) {
                if (size) return 0;
            } else if (!custom_ink(g, p + offset)) {
                return 0;
            }
            offset += size;
        }
        while (offset & 3u) {
            if (offset == bytes || p[offset]) return 0;
            ++offset;
        }
        p += offset;
        bytes -= offset;
    }
    if (bytes) return 0;
    for (unsigned i = 0; i < FACE_COUNT; ++i) custom[i] = next[i];
    return 1;
}

static inline const ui_glyph_t *ascii_glyph(const ui_font_face_t *face, unsigned cp) {
    unsigned index = cp - 0x20;
    if (custom[0].records) return &custom[face - ui_font_faces].records[index].glyph;
    return &face->glyphs[index];
}

static const ui_glyph_t *custom_extra(const ui_font_face_t *face, uint32_t cp) {
    const custom_face_t *f = &custom[face - ui_font_faces];
    int lo = ASCII_COUNT, hi = (int)f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (cp == f->records[mid].cp) return &f->records[mid].glyph;
        if (cp < f->records[mid].cp) hi = mid - 1;
        else lo = mid + 1;
    }
    return NULL;
}

static const ui_glyph_t *find_glyph(const ui_font_face_t *face, uint32_t cp) {
    if (cp >= 0x20 && cp <= 0x7e) return ascii_glyph(face, cp);
    if (cp > 0xffff) return NULL;
    if (custom[0].records) {
        const ui_glyph_t *g = custom_extra(face, cp);
        if (g) return g;
    }
    int lo = 1, hi = sizeof(ui_font_ranges) / sizeof(*ui_font_ranges) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (cp < ui_font_ranges[mid].first) hi = mid - 1;
        else if (cp > ui_font_ranges[mid].last) lo = mid + 1;
        else return &face->glyphs[ui_font_ranges[mid].index + cp - ui_font_ranges[mid].first];
    }
    return NULL;
}

static const ui_glyph_t *lookup_glyph(const ui_font_face_t *face, uint32_t cp) {
    const ui_glyph_t *g = find_glyph(face, cp);
    return g ? g : ascii_glyph(face, '?');
}

static inline int div16_round(int v) {
    return (v + 8) >> 4;
}

static int lookup_kern_16(const ui_font_face_t *face, uint32_t prev_cp, uint32_t cp) {
    if (custom[0].records || face->kern_count == 0u) return 0;
    if (prev_cp < 0x21u || prev_cp > 0x7Eu || cp < 0x21u || cp > 0x7Eu) return 0;
    uint16_t key = (uint16_t)((prev_cp << 8) | cp);
    int lo = 0;
    int hi = (int)face->kern_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint16_t mk = face->kerns[mid].pair_key;
        if (mk == key) return (int)face->kerns[mid].kern_16;
        if (mk < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

enum { HAS_MARKS = 1, JOINS_NEXT = 2, CJK = 4, HALF_WIDTH = 8, LATIN_PAIR = 16, TILED = 32 };
#include "ui_arabic.h"

/* A cluster is one advancing glyph, possibly carrying Arabic vowel marks.
 * Save the common, screen-sized case on the stack; longer lines replay the
 * tail from UTF-8 rather than imposing a limit on catalog strings. */
enum { CACHE_SIZE = 48 };
typedef struct {
    const char *end;
    union {
        const ui_glyph_t *glyph;
        const uint16_t *bits;
    };
    uint16_t cp;
    int8_t kern;
    uint8_t flags;
} cell_t;

typedef struct {
    const char *p;
    unsigned index;
    uint16_t prev;
    uint8_t joined;
} cursor_t;

typedef struct {
    const char *end;
    int width16;
} span_t;

enum direction { AUTO, LTR, RTL };
typedef struct {
    const ui_font_face_t *face;
    cell_t *cache;
    const char *start;
    span_t content;
    const ui_glyph_t *ellipsis;
    enum direction base;
    int bidi;
} line_t;

static int digit(uint32_t cp) {
    return (cp >= '0' && cp <= '9') || (cp >= 0x660 && cp <= 0x669) ||
           (cp >= 0x6f0 && cp <= 0x6f9);
}

static enum direction strong_direction(uint32_t cp) {
    if (cp < 0x80)
        return ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) ? LTR : AUTO;
    if (cp >= 0x600 && cp <= 0x6ff) {
        if (digit(cp) || arabic_mark(cp) || cp == 0x60c || cp == 0x61b ||
            cp == 0x61f || (cp >= 0x66a && cp <= 0x66c)) return AUTO;
        return RTL;
    }
    if ((cp >= 0xfb50 && cp <= 0xfdff) || (cp >= 0xfe70 && cp <= 0xfefc) ||
        cp == 0x200f) return RTL;
    if (cp == 0x200e) return LTR;
    if (cp < 0xc0 || (cp >= 0x2000 && cp <= 0x206f) ||
        (cp >= 0x3000 && cp <= 0x303f)) return AUTO;
    return LTR;
}

/* Catalog metadata (especially filenames from a Mac) may be decomposed.
 * Reuse the composed glyph's bitmap, advance and line-breaking behavior. */
static uint32_t compose_latin(uint32_t base, uint32_t mark) {
    uint32_t key = (base << 8) | (mark - 0x300);
    int lo = 0, hi = sizeof(ui_font_latin) / sizeof(*ui_font_latin) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (key == ui_font_latin[mid].key) return ui_font_latin[mid].composed;
        if (key < ui_font_latin[mid].key) hi = mid - 1;
        else lo = mid + 1;
    }
    return 0;
}

static uint32_t compose_hangul(uint32_t cp, const char **p) {
    const char *q = *p;
    if (cp >= 0x1100 && cp <= 0x1112) {
        uint32_t v = utf8_next(&q);
        if (v < 0x1161 || v > 0x1175) return cp;
        cp = 0xac00 + ((cp - 0x1100) * 21 + v - 0x1161) * 28;
        *p = q;
    }
    uint32_t t = utf8_next(&q);
    if (t >= 0x11a8 && t <= 0x11c2 && (cp - 0xac00) % 28 == 0) {
        cp += t - 0x11a7;
        *p = q;
    }
    return cp;
}

static uint32_t compose_kana(uint32_t cp, const char **p) {
    const char *q = *p;
    uint32_t mark = utf8_next(&q);
    if (mark != 0x3099 && mark != 0x309a) return cp;
    uint32_t hira = cp >= 0x30a1 ? cp - 0x60 : cp;
    if (hira == 0x306f || hira == 0x3072 || hira == 0x3075 ||
        hira == 0x3078 || hira == 0x307b) {
        cp += mark - 0x3098;
    } else if (mark == 0x3099 && hira == 0x3046) {
        cp += 0x3094 - 0x3046;
    } else if (mark == 0x3099 && cp >= 0x30ef && cp <= 0x30f2) {
        cp += 8;
    } else if (mark == 0x3099 &&
               ((hira >= 0x304b && hira <= 0x3061 && (hira & 1)) ||
                hira == 0x3064 || hira == 0x3066 || hira == 0x3068 || hira == 0x309d)) {
        ++cp;
    } else {
        return cp;
    }
    *p = q;
    return cp;
}

/* JIS halfwidth voiced pairs occupy two half cells. Compose them so that
 * line breaks and ellipses cannot separate the voicing mark from its kana. */
static uint32_t compose_half_kana(uint32_t cp, const char **p) {
    const char *q = *p;
    uint32_t mark = utf8_next(&q);
    if (mark != 0xff9e && mark != 0xff9f) return cp;
    if (cp >= 0xff8a && cp <= 0xff8e) {
        cp = 0x30d0 + 3 * (cp - 0xff8a) + (mark - 0xff9e);
    } else if (mark == 0xff9e && cp >= 0xff76 && cp <= 0xff84) {
        cp = 0x30ac + 2 * (cp - 0xff76) + (cp >= 0xff82);
    } else if (mark == 0xff9e && (cp == 0xff66 || cp == 0xff73 || cp == 0xff9c)) {
        cp = cp == 0xff66 ? 0x30fa : cp == 0xff73 ? 0x30f4 : 0x30f7;
    } else {
        return cp;
    }
    *p = q;
    return cp;
}

static int japanese;

void ui_font_set_japanese(int enabled) {
    japanese = enabled;
}

static void decode_cell(const ui_font_face_t *face, const cursor_t *cur, cell_t *c) {
    const char *p = cur->p;
    uint32_t cp = (uint8_t)*p;
    c->flags = 0;
    if (cp >= 0x20 && cp <= 0x7e && ((uint8_t)p[1] & 0xfe) != 0xcc) {
        c->end = p + 1;
        c->cp = (uint16_t)cp;
        c->kern = (int8_t)lookup_kern_16(face, cur->prev, cp);
        c->glyph = ascii_glyph(face, cp);
        return;
    }
    cp = utf8_next(&p);
    if ((cp >= 0x620 && cp <= 0x6d3) || cp == 0x200d) {
        cp = shape_arabic(cp, &p, cur->joined, &c->flags);
    } else if ((cp >= 0x1100 && cp <= 0x1112) ||
               (cp >= 0xac00 && cp <= 0xd7a3 && (uint8_t)*p == 0xe1)) {
        cp = compose_hangul(cp, &p);
    } else if (cp >= 0x3041 && cp <= 0x30ff && (uint8_t)*p == 0xe3) {
        cp = compose_kana(cp, &p);
    } else if (cp >= 0xff66 && cp <= 0xff9c && (uint8_t)*p == 0xef) {
        cp = compose_half_kana(cp, &p);
    } else {
        while (((uint8_t)*p & 0xfe) == 0xcc) {
            const char *q = p;
            uint32_t mark = utf8_next(&q);
            if (mark < 0x300 || mark > 0x36f) break;
            uint32_t pair = cp < 128 && !c->flags ? compose_latin(cp, mark) : 0;
            if (pair) {
                cp = pair;
                c->flags |= LATIN_PAIR;
            } else {
                if (!find_glyph(face, mark)) break;
                c->flags |= HAS_MARKS;
            }
            p = q;
        }
    }
    c->end = p;
    c->cp = (uint16_t)(cp > 0xffff ? '?' : cp);
    c->kern = (int8_t)lookup_kern_16(face, cur->prev, cp);
    if ((cp >= 0x200b && cp <= 0x200f) || cp == 0x61c || cp == 0xfeff ||
        (cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0x202a && cp <= 0x202e) ||
        (cp >= 0x2066 && cp <= 0x2069) || (cp >= 0xe0100 && cp <= 0xe01ef)) {
        c->glyph = NULL;
    } else if ((cp >= 0x1100 || (cp >= 0x2c7 && cp <= 0x2d9)) &&
               cjk && (c->bits = cjk->lookup(cp, japanese)) != NULL) {
        c->flags |= CJK;
        /* A theme can supply individual ideographs. Keep CJK line breaks
         * but take the advance and bitmap from that proportional glyph. */
        if (custom[0].records) {
            const ui_glyph_t *extra = custom_extra(face, cp);
            if (extra) {
                c->glyph = extra;
                return;
            }
        }
        c->flags |= TILED;
        if (cp >= 0xff61 && cp <= 0xffdc) c->flags |= HALF_WIDTH;
        /* Supplementary Han has already been resolved. Keep its direction
         * and line-breaking properties without widening the per-cell cache. */
        if (cp > 0xffff) c->cp = 0x4e00;
    } else {
        c->glyph = lookup_glyph(face, cp);
    }
}

static void consume(cursor_t *cur, const cell_t *c) {
    cur->p = c->end;
    cur->index++;
    cur->prev = c->cp;
    cur->joined = (c->flags & JOINS_NEXT) != 0;
}

static int advance(const line_t *line, const cell_t *c) {
    if (c->flags & TILED) return line->face->px_size * ((c->flags & HALF_WIDTH) ? 8 : 16);
    return c->glyph ? glyph_advance(c->glyph) + c->kern : 0;
}

static const cell_t *cell_at(const line_t *line, const cursor_t *cur, cell_t *tmp) {
    if (cur->index < CACHE_SIZE) return &line->cache[cur->index];
    decode_cell(line->face, cur, tmp);
    if ((tmp->flags & JOINS_NEXT) && tmp->end == line->content.end && tmp->glyph)
        tmp->glyph = lookup_glyph(line->face, terminal_form(tmp->cp));
    return tmp;
}

enum fit { UNLIMITED, ELLIPSIZE, WRAP };

/* Widths, breaks and the drawing cache come from the same traversal. Keep
 * the best prefix with room for an ellipsis while checking whether it is
 * needed at all. Never measure the invisible suffix of a long title. */
static const char *layout(line_t *line, const char *text, int max_w, enum fit fit) {
    const ui_font_face_t *face = line->face;
    const ui_glyph_t *ell = fit == ELLIPSIZE ? lookup_glyph(face, 0x2026) : NULL;
    span_t prefix = {text, 0}, word = {text, 0};
    const char *next = NULL;
    cursor_t cur = {.p = text};
    int width = 0;
    int prev_cjk = 0;
    line->start = text;
    line->ellipsis = NULL;
    line->bidi = line->base == RTL;
    while (*cur.p) {
        cell_t tmp;
        cell_t *c = line->cache && cur.index < CACHE_SIZE ? &line->cache[cur.index] : &tmp;
        decode_cell(face, &cur, c);
        if (fit == WRAP && (c->cp == '\n' || c->cp == '\r')) {
            const char *next = c->end;
            if (c->cp == '\r' && *next == '\n') ++next;
            line->content = (span_t){cur.p, width};
            return *next ? next : NULL;
        }
        if (line->cache && (line->base == AUTO || c->cp >= 0x600)) {
            enum direction d = strong_direction(c->cp);
            if (line->base == AUTO) line->base = d;
            if (d == RTL) line->bidi = 1;
        }
        if (fit == WRAP && cur.p != text) {
            if (c->cp == ' ' || c->cp == 0x200b) {
                if (cur.prev != ' ') word = (span_t){cur.p, width};
            } else if ((prev_cjk || (c->flags & CJK)) && cur.prev != ' ' &&
                       c->cp != 0x3001 && c->cp != 0x3002 && c->cp != 0xff0c &&
                       c->cp != 0x300d && c->cp != 0x300f) {
                word = (span_t){cur.p, width};
            }
        }
        prev_cjk = c->flags & CJK;
        if (width > INT_MAX - 2 * 65536) break;
        int new_width = width + advance(line, c);
        if (fit != UNLIMITED) {
            int terminal = new_width;
            if ((c->flags & JOINS_NEXT) && c->glyph) {
                const ui_glyph_t *g = lookup_glyph(face, terminal_form(c->cp));
                terminal += glyph_advance(g) - glyph_advance(c->glyph);
            }
            if (div16_round(terminal + (ell ? glyph_advance(ell) : 0)) <= max_w)
                prefix = (span_t){c->end, terminal};
            if (div16_round(new_width) > max_w) {
                /* A title may begin with a track number longer than the field. */
                if (line->cache && line->base == AUTO) {
                    const char *q = c->end;
                    while (*q && line->base == AUTO) line->base = strong_direction(utf8_next(&q));
                    line->bidi = line->base == RTL;
                }
                if (fit == WRAP) {
                    if (word.end != text) prefix = word;
                    if (prefix.end == text) prefix = (span_t){c->end, terminal};
                    next = prefix.end;
                    while (*next == ' ') ++next;
                    if (!*next) next = NULL;
                } else if (div16_round(glyph_advance(ell)) <= max_w) {
                    line->ellipsis = ell;
                }
                line->content = prefix;
                if (line->cache) {
                    /* A cut may be several glyphs behind the current one. */
                    unsigned n = cur.index < CACHE_SIZE ? cur.index + 1 : CACHE_SIZE;
                    while (n && line->cache[n - 1].end > prefix.end) --n;
                    if (n && line->cache[n - 1].end == prefix.end) {
                        cell_t *last = &line->cache[n - 1];
                        if ((last->flags & JOINS_NEXT) && last->glyph)
                            last->glyph = lookup_glyph(face, terminal_form(last->cp));
                    }
                }
                return next;
            }
        }
        width = new_width;
        consume(&cur, c);
    }
    line->content = (span_t){cur.p, width};
    return NULL;
}

typedef struct {
    ui_fb_t *fb;
    int x, y, left, right;
    uint16_t color;
} canvas_t;

static void draw_glyph(const canvas_t *dst, const ui_font_face_t *face,
                       const ui_glyph_t *g, int x) {
    ui_fb_t *fb = dst->fb;
    int gx = x + g->x_off;
    int gy = dst->y + g->y_off;
    int x0 = gx < dst->left ? dst->left - gx : 0;
    int x1 = gx + g->w > dst->right ? dst->right - gx : g->w;
    int y0 = gy < 0 ? -gy : 0;
    int y1 = gy + g->h > fb->h ? fb->h - gy : g->h;
    if (x0 >= x1 || y0 >= y1) return;
    int stride = (g->w + 1) >> 1;
    const uint8_t *bitmap = face->bitmap;
    if (custom[0].records) {
        const custom_face_t *f = &custom[face - ui_font_faces];
        if ((uintptr_t)g - (uintptr_t)f->records < f->count * sizeof(*f->records))
            bitmap = f->bitmap;
    }
    const uint8_t *src = bitmap + glyph_offset(g);
    for (int row = y0; row < y1; ++row) {
        uint16_t *out = fb->pixels + (gy + row) * fb->w;
        const uint8_t *s = src + row * stride;
        for (int col = x0; col < x1; ++col) {
            uint8_t b = s[col >> 1];
            uint32_t a = (col & 1) ? (b & 15u) : (b >> 4);
            if (a == 0) continue;
            int px = gx + col;
            out[px] = a == 15 ? dst->color :
                ui_blend565_32(out[px], dst->color, (a << 1) + (a >> 2));
        }
    }
}

/* Box filter in integer coverage units: each output pixel covers 16 x 16
 * units and each source bit covers size x size. For our four sizes at most
 * two source samples overlap on either axis. No division or lost strokes. */
static unsigned row_bits(const uint16_t *const halves[2], int row) {
    const uint16_t *pair = halves[row >> 3] + ((row & 4) >> 1);
    return ((unsigned)cjk->left[pair[0]][row & 3] << 9) |
           ((unsigned)cjk->right[pair[1]][row & 3] << 1);
}

static int coverage(unsigned bits, int col, int w) {
    unsigned pair = bits >> (15 - col);
    return ((pair & 2) ? w : 0) + ((pair & 1) ? 16 - w : 0);
}

static void draw_cjk(const canvas_t *dst, const ui_font_face_t *face,
                     const cell_t *c, int x) {
    int size = face->px_size;
    int width = (c->flags & HALF_WIDTH) ? size / 2 : size;
    int y = dst->y + (face->line_height - size) / 2;
    int col0 = x < dst->left ? dst->left - x : 0;
    int col1 = x + width > dst->right ? dst->right - x : width;
    if (col0 >= col1) return;
    /* Read only the rows needed for painting. No expanded bitmap cache. */
    const uint16_t *bits[2];
    if (c->cp >= 0xac00 && c->cp <= 0xd7a3) {
        bits[0] = cjk->halves[c->bits[0]];
        bits[1] = cjk->halves[c->bits[1]];
    } else {
        bits[0] = c->bits;
        bits[1] = c->bits + 4;
    }
    int sy = 0, dy = size;
    for (int j = 0; j < size; ++j) {
        if (y + j >= dst->fb->h) break;
        if (y + j >= 0) {
            uint16_t *out = dst->fb->pixels + (y + j) * dst->fb->w;
            unsigned top = row_bits(bits, sy);
            if (size == 16) {
                for (int i = col0; i < col1; ++i)
                    if (top & (0x10000u >> i)) out[x + i] = dst->color;
            } else {
                int h = dy > 16 ? 16 : dy;
                unsigned bottom = h < 16 ? row_bits(bits, sy + 1) : 0;
                int sx = 0, dx = size;
                for (int i = 0; i < col1; ++i) {
                    if (i >= col0) {
                        int w = dx > 16 ? 16 : dx;
                        int a = coverage(top, sx, w) * h + coverage(bottom, sx, w) * (16 - h);
                        if (a) out[x+i] = ui_blend565_32(out[x+i], dst->color, (a + 4) >> 3);
                    }
                    dx -= 16;
                    while (dx <= 0) { ++sx; dx += size; }
                }
            }
        }
        dy -= 16;
        while (dy <= 0) { ++sy; dy += size; }
    }
}

static uint16_t mirrored(uint16_t cp) {
    switch (cp) {
        case '(': return ')'; case ')': return '(';
        case '[': return ']'; case ']': return '[';
        case '{': return '}'; case '}': return '{';
        case '<': return '>'; case '>': return '<';
        case 0xab: return 0xbb; case 0xbb: return 0xab;
        default: return cp;
    }
}

static void paint_cell(const canvas_t *dst, const line_t *line, const cell_t *c,
                       const char *start, int pen16, int rtl) {
    int x = dst->x + div16_round(pen16);
    if (c->flags & TILED) {
        draw_cjk(dst, line->face, c, x);
    } else if (c->glyph) {
        const ui_glyph_t *g = c->glyph;
        if (rtl && mirrored(c->cp) != c->cp)
            g = lookup_glyph(line->face, mirrored(c->cp));
        draw_glyph(dst, line->face, g, x);
        if (c->flags & HAS_MARKS) {
            int center = x + ((glyph_advance(g) + 16) >> 5);
            utf8_next(&start);
            if (c->flags & LATIN_PAIR) utf8_next(&start);
            while (start < c->end) {
                uint32_t cp = utf8_next(&start);
                if (arabic_mark(cp) || (cp >= 0x300 && cp <= 0x36f))
                    draw_glyph(dst, line->face, lookup_glyph(line->face, cp), center);
            }
        }
    }
}

/* Resolve neutral separators to the surrounding direction when both agree,
 * otherwise to the paragraph base. Numbers stay in the preceding strong run
 * but are painted left-to-right inside an Arabic run. */
static span_t direction_run(const line_t *line, cursor_t cur, enum direction dir) {
    span_t run = {cur.p, 0}, before_spaces = {NULL, 0};
    unsigned brackets = 0;
    while (cur.p < line->content.end) {
        cell_t tmp;
        const cell_t *c = cell_at(line, &cur, &tmp);
        enum direction strong = strong_direction(c->cp);
        if (c->cp == '(' || c->cp == '[' || c->cp == '{') {
            ++brackets;
        } else if (brackets && (c->cp == ')' || c->cp == ']' || c->cp == '}')) {
            --brackets;
            strong = dir;
        }
        if (strong == AUTO && !digit(c->cp)) {
            if (!before_spaces.end) before_spaces = run;
        } else {
            if (strong != AUTO && strong != dir) break;
            before_spaces.end = NULL;
        }
        run.end = c->end;
        run.width16 += advance(line, c);
        consume(&cur, c);
    }
    return dir != line->base && before_spaces.end ? before_spaces : run;
}

static span_t number_run(const line_t *line, cursor_t cur, const char *end) {
    span_t number = {cur.p, 0};
    int width = 0;
    while (cur.p < end) {
        cell_t tmp;
        const cell_t *c = cell_at(line, &cur, &tmp);
        uint16_t cp = c->cp;
        width += advance(line, c);
        if (digit(cp)) {
            number = (span_t){c->end, width};
        } else if (!digit(cur.prev) || (cp != ':' && cp != '.' && cp != ',' &&
                   cp != '-' && cp != '/' && cp != 0x66b && cp != 0x66c)) {
            break;
        }
        consume(&cur, c);
    }
    return number;
}

static void paint_line(const line_t *line, const canvas_t *dst) {
    int rtl = line->base == RTL;
    int ell16 = line->ellipsis ? glyph_advance(line->ellipsis) : 0;
    int width = line->content.width16;
    if (line->ellipsis)
        draw_glyph(dst, line->face, line->ellipsis, dst->x + (rtl ? 0 : div16_round(width)));
    int edge = rtl ? width + ell16 : 0;
    enum direction dir = rtl ? RTL : LTR;
    cursor_t cur = {.p = line->start};
    while (cur.p < line->content.end) {
        span_t run = line->bidi ? direction_run(line, cur, dir) : line->content;
        int left = rtl ? edge - run.width16 : edge;
        edge += rtl ? -run.width16 : run.width16;
        int pen = dir == RTL ? left + run.width16 : left;
        const char *number_end = cur.p;
        int number_pen = 0;
        while (cur.p < run.end) {
            if (!line->bidi && dst->x + div16_round(pen) > dst->right + 128) return;
            cell_t tmp;
            const cell_t *c = cell_at(line, &cur, &tmp);
            int adv = advance(line, c);
            if (dir == RTL && cur.p >= number_end && digit(c->cp)) {
                span_t num = number_run(line, cur, run.end);
                number_end = num.end;
                pen -= num.width16;
                number_pen = pen;
            }
            if (cur.p < number_end) {
                paint_cell(dst, line, c, cur.p, number_pen + c->kern, 0);
                number_pen += adv;
            } else if (dir == RTL) {
                pen -= adv;
                paint_cell(dst, line, c, cur.p, pen, 1);
            } else {
                paint_cell(dst, line, c, cur.p, pen + c->kern, 0);
                pen += adv;
            }
            consume(&cur, c);
        }
        dir = dir == LTR ? RTL : LTR;
    }
}

enum alignment { LEFT, CENTER, RIGHT };

static int render(const line_t *line, ui_fb_t *fb, int anchor, int y, int max_w,
                  enum alignment align, uint16_t color) {
    int width = div16_round(line->content.width16 +
                            (line->ellipsis ? glyph_advance(line->ellipsis) : 0));
    int offset = align == RIGHT ? width : align == CENTER ? width / 2 : 0;
    int margin = line->face->line_height;
    if (y < -2 * margin || y >= fb->h + margin || anchor < -width - margin ||
        anchor > fb->w + offset + margin) return width;
    int x = anchor - offset;
    canvas_t dst = {fb, x, y, 0, fb->w, color};
    if (max_w > 0) {
        int64_t left = (int64_t)anchor - (align == RIGHT ? max_w : align == CENTER ? max_w / 2 : 0);
        if (left > 0) dst.left = (int)left;
        if (left + max_w < fb->w) dst.right = (int)(left + max_w);
    }
    if (dst.left < dst.right) paint_line(line, &dst);
    return width;
}

static int draw(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w,
                enum alignment align, uint16_t color, const char *utf8) {
    if (!utf8 || !*utf8) return 0;
    cell_t cache[CACHE_SIZE];
    line_t line = {.face = get_face(id), .cache = cache};
    layout(&line, utf8, max_w, max_w > 0 ? ELLIPSIZE : UNLIMITED);
    return render(&line, fb, x, y, max_w, align, color);
}

int ui_font_line_height(ui_font_id_t id) {
    return get_face(id)->line_height;
}

int ui_font_measure(ui_font_id_t id, const char *utf8) {
    if (!utf8 || !*utf8) return 0;
    line_t line = {.face = get_face(id)};
    layout(&line, utf8, 0, UNLIMITED);
    return div16_round(line.content.width16);
}

int ui_font_draw(ui_fb_t *fb, ui_font_id_t id, int x, int y, uint16_t color, const char *utf8) {
    return draw(fb, id, x, y, 0, LEFT, color, utf8);
}

int ui_font_draw_ellipsis(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w,
                          uint16_t color, const char *utf8) {
    return max_w > 0 ? draw(fb, id, x, y, max_w, LEFT, color, utf8) : 0;
}

int ui_font_draw_right(ui_fb_t *fb, ui_font_id_t id, int rx, int y, int max_w,
                       uint16_t color, const char *utf8) {
    return draw(fb, id, rx, y, max_w, RIGHT, color, utf8);
}

int ui_font_draw_name(ui_fb_t *fb, ui_font_id_t id, int rx, int y, int max_w,
                      uint16_t color, const char *utf8) {
    if (!utf8 || !*utf8 || max_w <= 0) return 0;
    cell_t cache[CACHE_SIZE];
    line_t line = {.face = get_face(id), .cache = fb ? cache : NULL};
    layout(&line, utf8, max_w, ELLIPSIZE);
    if (*line.content.end) {
        if (fb && rx > 0) render(&line, fb, rx - max_w, y, max_w, LEFT, color);
        return max_w;
    }
    /* Keep the same ink overhang as unbounded text when the advance fits. */
    if (fb) return render(&line, fb, rx, y, 0, RIGHT, color);
    return div16_round(line.content.width16);
}

int ui_font_draw_center(ui_fb_t *fb, ui_font_id_t id, int cx, int y, int max_w,
                        uint16_t color, const char *utf8) {
    return draw(fb, id, cx, y, max_w, CENTER, color, utf8);
}

const char *ui_font_flow_line(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w,
                              uint16_t color, const char *text) {
    if (!text || !*text || max_w <= 0) return NULL;
    cell_t cache[CACHE_SIZE];
    line_t line = {.face = get_face(id), .cache = fb ? cache : NULL};
    const char *next = layout(&line, text, max_w, WRAP);
    if (fb) render(&line, fb, x, y, max_w, LEFT, color);
    return next;
}

enum { WRAP_LINES = 3 };

int ui_font_wrap_lines(ui_font_id_t id, int max_w, const char *utf8) {
    if (!utf8 || !*utf8 || max_w <= 0) return 0;
    line_t line = {.face = get_face(id)};
    int n = 1;
    while (n < WRAP_LINES && (utf8 = layout(&line, utf8, max_w, WRAP)))
        ++n;
    return n;
}

int ui_font_draw_wrapped(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w, int line_gap,
                         uint16_t color, const char *utf8) {
    if (!utf8 || !*utf8 || max_w <= 0) return 0;
    cell_t cache[CACHE_SIZE];
    line_t line = {.face = get_face(id), .cache = cache};
    int64_t top = y;
    int n = 0;
    do {
        ++n;
        utf8 = layout(&line, utf8, max_w, n == WRAP_LINES ? ELLIPSIZE : WRAP);
        if (top < fb->h + line.face->line_height && top >= -2 * line.face->line_height)
            render(&line, fb, x, (int)top, max_w, LEFT, color);
        top += (int64_t)line.face->line_height + line_gap;
    } while (utf8 && n < WRAP_LINES);
    return n;
}
