/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "player.h"
#include "rv_libc.h"
#include "tag_reader.h"
#include "ui_font.h"
#include "ui_locale.h"

/* Only the open panel owns lyrics. Multiple timestamps may point at the
 * same verse; keep offsets into the decoded text, not copies of the verse. */
enum { MAX_CUES = 1024, MAX_ROWS = 2048 };
struct cue { uint32_t ms; uint16_t start, row; };
struct line { uint16_t start, end; };
struct lyrics {
    struct cue cues[MAX_CUES];
    struct line rows[MAX_ROWS];
    int count, timed, offset;
    char text[];
};

static struct lyrics *page;
static int track, manual;
static ui_font_id_t font = UI_FONT_16;
static char *cut, saved;

static int number(const char **p, unsigned limit)
{
    const char *start = *p;
    unsigned n = 0;
    while (**p >= '0' && **p <= '9') {
        n = n * 10 + (*(*p)++ - '0');
        if (n > limit) return -1;
    }
    return *p == start ? -1 : (int)n;
}

static const char *timestamp(const char *s, uint32_t *ms)
{
    if (*s++ != '[') return NULL;
    int minutes = number(&s, 71581);
    if (minutes < 0 || *s++ != ':') return NULL;
    int seconds = number(&s, 59);
    if (seconds < 0) return NULL;
    unsigned fraction = 0;
    if (*s == '.' || *s == ':') {
        const char *digits = ++s;
        int n = number(&s, 999);
        if (n < 0 || s - digits > 3) return NULL;
        fraction = n * (s - digits == 1 ? 100 : s - digits == 2 ? 10 : 1);
    }
    if (*s != ']') return NULL;
    *ms = minutes * 60000u + seconds * 1000u + fraction;
    return s + 1;
}

/* An offset applies to the entire file, even if it follows the last verse.
 * Positive values advance the lyrics relative to the audio. */
static void read_offset(struct lyrics *l, const char *s)
{
    for (const char *key = "[offset:"; *key; key++, s++) {
        int c = *s;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != *key) return;
    }
    int negative = *s == '-';
    if (negative || *s == '+') s++;
    int n = number(&s, 3600000);
    if (n >= 0 && *s == ']') l->offset = negative ? -n : n;
}

static int index_text(struct lyrics *l, int sidecar)
{
    l->count = l->timed = l->offset = 0;
    char *s = l->text;
    int content = 0;
    while (*s) {
        const char *line = s;
        while (*s && *s != '\r' && *s != '\n') {
            if (*s == '\t') *s = ' ';
            s++;
        }
        if (*s) {
            char sep = *s;
            *s++ = 0;
            if (sep == '\r' && *s == '\n') *s++ = 0;
        }
        while (*line == ' ') line++;
        uint32_t ms;
        const char *text = timestamp(line, &ms);
        if (!text) {
            if (*line == '[') read_offset(l, line);
            if (!l->timed && *line && l->count < MAX_CUES)
                l->cues[l->count++] = (struct cue){0, line - l->text, 0};
            continue;
        }
        /* Metadata and untimed preambles are not scrolling cues. */
        if (!l->timed) {
            l->count = 0;
            l->timed = 1;
        }
        const char *next;
        while ((next = timestamp(text, &ms))) text = next;
        while (*text == ' ') text++;
        if (*text) content = 1;
        /* LRC commonly repeats the chorus with [t1][t2] on one line.
         * Insert in playback order, keeping simultaneous translations stable. */
        while (l->count < MAX_CUES && (next = timestamp(line, &ms))) {
            int i = l->count++;
            while (i && l->cues[i - 1].ms > ms) {
                l->cues[i] = l->cues[i - 1];
                i--;
            }
            l->cues[i] = (struct cue){ms, text - l->text, 0};
            line = next;
        }
    }
    return l->timed ? content : !sidecar && l->count;
}

/* A UTF-8 file can be validated in place. Other encodings need at most
 * two output bytes per input byte, keeping all offsets within uint16_t. */
static struct lyrics *decode(const uint8_t *bytes, unsigned n, unsigned encoding, int sidecar)
{
    unsigned cap = (encoding == TAG_UTF8 ? n : 2 * n) + 1;
    struct lyrics *l = rv_alloc(renew_shell->owner, sizeof *l + cap);
    if (!l) return NULL;
    if (tag_text(l->text, cap, bytes, n, encoding) && index_text(l, sidecar)) return l;
    rv_free(renew_shell->owner, l);
    return NULL;
}

static struct lyrics *field(struct tag_reader *r, uint32_t at, uint32_t n, unsigned enc, int sidecar)
{
    if (!n || n > TAG_FIELD_MAX) return NULL;
    if (sidecar && n >= 2) {
        uint8_t bom[2];
        if (!tag_read(r, at, bom, 2)) return NULL;
        if (tag_be(bom, 2) == 0xfeff || tag_be(bom, 2) == 0xfffe) enc = TAG_UTF16;
    }
    if (enc == TAG_UTF8) {
        struct lyrics *l = rv_alloc(renew_shell->owner, sizeof *l + n + 1);
        if (!l) return NULL;
        if (tag_read(r, at, l->text, n) &&
            tag_text(l->text, n + 1, (uint8_t *)l->text, n, enc) && index_text(l, sidecar))
            return l;
        rv_free(renew_shell->owner, l);
        return NULL;
    }
    uint8_t *data = rv_alloc(renew_shell->owner, n);
    if (!data) return NULL;
    struct lyrics *l = tag_read(r, at, data, n) ? decode(data, n, enc, sidecar) : NULL;
    rv_free(renew_shell->owner, data);
    return l;
}

static int uslt(const uint8_t *p, unsigned n, unsigned version, void *ctx)
{
    (void)version;
    if (n < 6 || *p > TAG_UTF8) return 0;
    unsigned enc = *p;
    p += 4; /* encoding and language */
    n -= 4;
    unsigned width = enc == TAG_UTF16 || enc == TAG_UTF16BE ? 2 : 1;
    /* Some writers mark only the description with the byte order. */
    if (enc == TAG_UTF16) {
        if (tag_be(p, 2) == 0xfeff) enc = TAG_UTF16BE;
        if (tag_be(p, 2) == 0xfffe) enc = TAG_UTF16LE;
    }
    while (n >= width) {
        unsigned c = tag_be(p, width);
        p += width;
        n -= width;
        if (!c) {
            struct lyrics **out = ctx;
            *out = decode(p, n, enc, 0);
            return *out != NULL;
        }
    }
    return 0;
}

static int little(struct tag_reader *r, struct tag_span *s, uint32_t *v)
{
    uint8_t p[4];
    if (s->end - s->at < 4 || !tag_read(r, s->at, p, 4)) return 0;
    s->at += 4;
    *v = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return 1;
}

static struct lyrics *vorbis(struct tag_reader *r)
{
    struct tag_span s;
    uint32_t vendor, count;
    if (!tag_flac(r, 4, &s) || !little(r, &s, &vendor) || vendor > s.end - s.at) return NULL;
    s.at += vendor;
    if (!little(r, &s, &count) || count > 4096) return NULL;
    while (count--) {
        uint32_t n;
        if (!little(r, &s, &n) || n > s.end - s.at) return NULL;
        uint8_t key[18];
        unsigned len = n < sizeof key ? n : sizeof key;
        if (!tag_read(r, s.at, key, len)) return NULL;
        unsigned k = 0;
        while (k < len && key[k] != '=') {
            if (key[k] >= 'a' && key[k] <= 'z') key[k] -= 32;
            k++;
        }
        if (k < len && ((k == 6 && !memcmp(key, "LYRICS", 6)) ||
                        (k == 14 && !memcmp(key, "UNSYNCEDLYRICS", 14)) ||
                        (k == 12 && !memcmp(key, "SYNCEDLYRICS", 12)))) {
            struct lyrics *l = field(r, s.at + k + 1, n - k - 1, TAG_UTF8, 0);
            if (l) return l;
        }
        s.at += n;
    }
    return NULL;
}

static struct lyrics *mp4(struct tag_reader *r)
{
    struct tag_span moov;
    if (!tag_box(r, (struct tag_span){0, r->size}, "moov", &moov)) return NULL;
    /* Apple FullBox meta under udta and the older QuickTime variant. */
    for (int direct = 0; direct < 2; direct++) {
        struct tag_span s = moov, meta;
        uint8_t data[8];
        if ((!direct && !tag_box(r, s, "udta", &s)) || !tag_box(r, s, "meta", &meta) ||
            meta.end - meta.at < 8) continue;
        s = meta;
        s.at += 4;
        if ((!tag_box(r, s, "ilst", &s) && !tag_box(r, meta, "ilst", &s)) ||
            !tag_box(r, s, "\xa9lyr", &s) || !tag_box(r, s, "data", &s) ||
            s.end - s.at < 8 || !tag_read(r, s.at, data, sizeof data)) continue;
        unsigned type = tag_be(data, 4);
        if (type <= 2) return field(r, s.at + 8, s.end - s.at - 8, type == 2 ? TAG_UTF16BE : TAG_UTF8, 0);
    }
    return NULL;
}

static struct lyrics *load(const char *path)
{
    if (!path || *path != '/') return NULL;
    char name[258];
    unsigned n = strlen(path), stem = n;
    if (n >= sizeof name) return NULL;
    while (stem && path[stem - 1] != '/' && path[stem - 1] != '.') stem--;
    stem = stem && path[stem - 1] == '.' ? stem - 1 : n;
    if (stem + sizeof ".lrc" <= sizeof name) {
        memcpy(name, path, stem);
        memcpy(name + stem, ".lrc", sizeof ".lrc");
        struct tag_reader *r = tag_open(name);
        if (r) {
            struct lyrics *l = field(r, 0, r->size, TAG_UTF8, 1);
            tag_close(r);
            if (l) return l;
        }
    }
    struct tag_reader *r = tag_open(path);
    if (!r) return NULL;
    struct lyrics *l = NULL;
    uint8_t sig[4];
    if (tag_read(r, 0, sig, 4)) {
        if (!memcmp(sig, "ID3", 3)) tag_id3(r, "USLT", uslt, &l);
        if (!l) l = !memcmp(sig, "ID3", 3) || !memcmp(sig, "fLaC", 4) ? vorbis(r) : mp4(r);
    }
    tag_close(r);
    return l;
}

/* Reflow only on entry and a font change. Cues select their first visual
 * line; the wheel may move through every continuation, including CJK. */
static void layout(struct rv_panel *p)
{
    int count = 0;
    for (int i = 0; i < page->count; i++) {
        struct cue *c = &page->cues[i];
        c->row = count;
        const char *start = page->text + c->start;
        while (start && count < MAX_ROWS) {
            const char *next = ui_font_flow_line(NULL, font, 0, 0,
                UI_TEXT_ROW_VAL_RX - UI_TEXT_ROW_TEXT_X, 0, start);
            const char *end = next ? next : start + strlen(start);
            while (end > start && end[-1] == ' ') end--;
            page->rows[count++] = (struct line){start - page->text, end - page->text};
            start = next;
        }
    }
    p->count = count;
    p->flags = RV_PANEL_ADJUST | (font == UI_FONT_14 ? UI_PANEL_SMALL :
                                  font == UI_FONT_20 ? UI_PANEL_LARGE : 0);
}

static int follow(struct rv_panel *p)
{
    if (!page || !page->timed || manual) return 0;
    int64_t now = (int64_t)player_elapsed_ms() + page->offset;
    int lo = 0, hi = page->count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (page->cues[mid].ms <= now) lo = mid + 1;
        else hi = mid;
    }
    int i = lo ? lo - 1 : 0;
    while (i && page->cues[i - 1].ms == page->cues[i].ms) i--;
    int selected = rv_clamp(page->cues[i].row, 0, p->count - 1);
    if (p->selected == selected) return 0;
    p->selected = selected;
    return 1;
}

static void release(void)
{
    if (page) rv_free(renew_shell->owner, page);
    page = NULL;
    cut = NULL;
}

static void open_track(struct rv_panel *p, int id)
{
    release();
    manual = 0;
    track = id;
    if (id >= 0) page = load(music_path(id));
    *p = (struct rv_panel){.count = 1, .flags = RV_PANEL_READONLY, .meter = -1};
    if (page) {
        layout(p);
        follow(p);
    }
}

int words_tick(struct rv_panel *p)
{
    int id = music_shell()->playback.track_index;
    if (track != id) {
        open_track(p, id);
        return 1;
    }
    return follow(p);
}

int panel_words(struct rv_panel *p, int event, int arg)
{
    /* Labels are borrowed until the next callback. Undo the temporary line
     * terminator before using the same verse or changing the font. */
    if (cut) {
        *cut = saved;
        cut = NULL;
    }
    if (event == RV_PANEL_OPEN) {
        open_track(p, arg);
    } else if (event == RV_PANEL_BACK || event == RV_PANEL_DISPOSE) {
        release();
        return event == RV_PANEL_BACK ? RV_PANEL_CLOSE : RV_PANEL_OK;
    } else if (event == RV_PANEL_ROW) {
        if (!page) p->label = ui_tr("No Lyrics");
        else {
            struct line row = page->rows[arg];
            p->label = page->text + row.start;
            cut = page->text + row.end;
            saved = *cut;
            *cut = 0;
        }
    } else if (page && event == RV_PANEL_WHEEL) {
        manual = 1;
        p->selected += rv_clamp(arg, -p->selected, p->count - 1 - p->selected);
    } else if (page && event == RV_PANEL_SELECT && page->timed) {
        manual = 0;
        follow(p);
    } else if (page && (event == RV_PANEL_HOLD || event == RV_PANEL_SELECT)) {
        int cue = 0;
        while (cue + 1 < page->count && page->cues[cue + 1].row <= p->selected) cue++;
        unsigned at = page->rows[p->selected].start;
        font = font == UI_FONT_20 ? UI_FONT_14 : font + 1;
        layout(p);
        int end = cue + 1 < page->count ? page->cues[cue + 1].row : p->count;
        p->selected = rv_clamp(page->cues[cue].row, 0, p->count - 1);
        while (p->selected + 1 < end && page->rows[p->selected + 1].start <= at)
            p->selected++;
    }
    return RV_PANEL_OK;
}
