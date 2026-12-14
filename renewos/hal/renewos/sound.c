/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "player.h"
#include "rate.h"
#include "prefs.h"
#include "tag_reader.h"
#include "catalog.h"
#include "rv_audio.h"
#include "ui_locale.h"
#include "../../../payload/rvx/shared_ogg.h"
#include "../../../payload/rvx/shared_path.h"
#include "../../../payload/usb_mode.h"

/* Never change Apple's level, Sound Check, exposure settings or volume caps.
 * Processing is local to this shell and to the original shared-library files. */
enum { OFF, TRACK, ALBUM, UNITY = 1 << 14, BOTH_UNITY = UNITY | UNITY << 16 };
struct gain {
    int centidb, peak; /* linear millionths; absent peak forbids a boost */
    unsigned source;
};
struct tags { struct gain track, album; };

static int space(char c) { return c == ' ' || c == '\t'; }

/* Signed decimal, not a float expression. Bound even a very long digit run
 * before multiplication. R128 uses signed integer Q7.8 with no suffix. */
static int number(const char *s, unsigned scale, int *out)
{
    while (space(*s)) ++s;
    int negative = *s == '-';
    if (negative || *s == '+') ++s;
    unsigned value = 0, digits = 0;
    while (*s >= '0' && *s <= '9') {
        value = value * 10 + *s++ - '0';
        if (value > (scale == 1 ? 32768u : 999u)) return 0;
        ++digits;
    }
    value *= scale;
    if (scale > 1 && *s == '.') {
        ++s;
        unsigned place = scale;
        while (*s >= '0' && *s <= '9') {
            place /= 10;
            value += (*s++ - '0') * place;
            ++digits;
        }
    }
    while (space(*s)) ++s;
    if (scale == 100 && shared_ascii_lower(*s) == 'd' && shared_ascii_lower(s[1]) == 'b') {
        s += 2;
        while (space(*s)) ++s;
    }
    if (!digits || *s) return 0;
    *out = negative ? -(int)value : (int)value;
    return 1;
}

static void field(struct tags *t, char *key, const char *text)
{
    for (char *p = key; *p; ++p) *p = shared_ascii_lower((uint8_t)*p);
    struct gain *g;
    int v;
    if (!strcmp(key, "replaygain_track_peak") || !strcmp(key, "replaygain_album_peak")) {
        g = key[11] == 't' ? &t->track : &t->album;
        if (number(text, 1000000, &v) && v > g->peak) g->peak = v;
    } else if (!strcmp(key, "replaygain_track_gain") || !strcmp(key, "replaygain_album_gain")) {
        g = key[11] == 't' ? &t->track : &t->album;
        if (number(text, 100, &v)) {
            g->centidb = v;
            g->source = 2;
        }
    } else if (!strcmp(key, "r128_track_gain") || !strcmp(key, "r128_album_gain")) {
        g = key[5] == 't' ? &t->track : &t->album;
        if (!g->source && number(text, 1, &v) && v <= INT16_MAX) {
            g->centidb = 500 + v * 100 / 256; /* -23 LUFS to ReplayGain's -18 */
            g->source = 1;
        }
    }
}

static unsigned multiplier(const struct gain *g, int peak)
{
    /* Round(2^14 * 10^(dB/20)), -24 through +6 dB. Linear interpolation
     * stays within 0.02 dB; a full-scale sample times any entry fits int32. */
    static const uint16_t db[] = {
        1034, 1160, 1301, 1460, 1638, 1838, 2063, 2314, 2597, 2914,
        3269, 3668, 4115, 4618, 5181, 5813, 6523, 7318, 8211, 9213,
        10338, 11599, 13014, 14602, 16384, 18383, 20626, 23143, 25967, 29135, 32690
    };
    if (!g->source) return UNITY;
    unsigned step = rv_clamp(g->centidb, -2400, 600) + 2400;
    unsigned i = step / 100, q = db[i];
    if (step % 100) q += ((db[i + 1] - q) * (step % 100) + 50) / 100;
    if (!peak) peak = 1000000;
    if ((uint64_t)q * peak > (uint64_t)UNITY * 1000000)
        q = (uint64_t)UNITY * 1000000 / peak;
    return q;
}

static int txxx(const uint8_t *p, unsigned n, unsigned version, void *ctx)
{
    (void)version;
    if (n < 3 || n > 160 || p[0] > TAG_UTF8) return 0;
    unsigned enc = *p++, width = enc == TAG_UTF16 || enc == TAG_UTF16BE ? 2 : 1;
    --n;
    unsigned at = 0;
    while (at + width <= n && tag_be(p + at, width)) at += width;
    char key[32], value[48];
    if (at + width >= n || !tag_text(key, sizeof key, p, at, enc)) return 0;
    if (enc == TAG_UTF16) enc = *p == 0xff ? TAG_UTF16LE : TAG_UTF16BE;
    at += width;
    if (n - at < width * sizeof value && tag_text(value, sizeof value, p + at, n - at, enc))
        field(ctx, key, value);
    return 0;
}

/* MP3Gain also writes APEv2, immediately before a possible ID3v1 tail.
 * Only seek there if ID3 did not already supply ReplayGain. */
static int ape(struct tag_reader *r, struct tags *t)
{
    uint8_t h[32];
    uint32_t end = r->size;
    if (end >= 160 && tag_read(r, end - 128, h, 3) && !memcmp(h, "TAG", 3))
        end -= 128;
    if (end < 32 || !tag_read(r, end - 32, h, 32) || memcmp(h, "APETAGEX", 8) ||
        shared_ogg_le32(h + 8) != 2000) return 0;
    uint32_t bytes = shared_ogg_le32(h + 12), count = shared_ogg_le32(h + 16);
    if (bytes < 32 || bytes > end || count > 512) return 0;
    uint32_t at = end - bytes;
    end -= 32;
    while (count--) {
        if (end - at < 9 || !tag_read(r, at, h, 8)) return 0;
        unsigned n = shared_ogg_le32(h), flags = shared_ogg_le32(h + 4);
        at += 8;
        if (n >= end - at) return 0;
        char key[256], value[48];
        unsigned k = end - at - n;
        if (k > sizeof key) k = sizeof key;
        if (!tag_read(r, at, key, k)) return 0;
        unsigned i = 0;
        while (i < k && key[i]) ++i;
        if (!i || i == k) return 0;
        at += i + 1;
        if (!(flags & 6) && n < sizeof value) {
            if (!tag_read(r, at, value, n)) return 0;
            value[n] = 0;
            field(t, key, value);
        }
        at += n;
    }
    return at == end;
}

static int mp4(struct tag_reader *r, struct tags *t)
{
    struct tag_span list = {0, r->size}, item, mean, name, data;
    if (!tag_box(r, list, "moov", &list) || !tag_box(r, list, "udta", &list) ||
        !tag_box(r, list, "meta", &list) || list.end - list.at < 4) return 0;
    list.at += 4;
    if (!tag_box(r, list, "ilst", &list)) return 0;
    for (unsigned i = 0; i < 128 && tag_box(r, list, "----", &item); ++i) {
        char key[32], value[48], domain[16];
        list.at = item.end;
        if (!tag_box(r, item, "mean", &mean) || mean.end - mean.at != 20 ||
            !tag_read(r, mean.at + 4, domain, sizeof domain) ||
            memcmp(domain, "com.apple.iTunes", sizeof domain) ||
            !tag_box(r, item, "name", &name) || name.end - name.at <= 4 ||
            !tag_box(r, item, "data", &data) || data.end - data.at <= 8) continue;
        unsigned k = name.end - name.at - 4, v = data.end - data.at - 8;
        if (k >= sizeof key || v >= sizeof value) continue;
        if (!tag_read(r, name.at + 4, key, k) || !tag_read(r, data.at + 8, value, v)) return 0;
        key[k] = value[v] = 0;
        field(t, key, value);
    }
    return 1;
}

/* FLAC's comment block and the second Ogg packet have the same lengths
 * and fields. A packet can cross pages even in the middle of a length. */
struct comments {
    struct tag_reader *file;
    struct tag_span span;
    uint32_t serial, sequence;
    int more;
};

static int next_page(struct comments *c)
{
    uint8_t h[27 + 255];
    struct shared_ogg_page page;
    uint32_t at = c->span.end;
    if (!c->more || !tag_read(c->file, at, h, 27) || !h[26] ||
        !tag_read(c->file, at + 27, h + 27, h[26]) ||
        shared_ogg_page(h, 27 + h[26], &page) != 1 || page.bytes > c->file->size - at ||
        page.serial != c->serial || page.sequence != c->sequence ||
        (page.flags & ~4u) != (c->sequence == 1 ? 0u : 1u)) return 0;
    c->sequence++;
    c->span.at = c->span.end = at + 27 + h[26];
    for (unsigned i = 0; i < page.segments; ++i) {
        c->span.end += h[27 + i];
        if (h[27 + i] < 255) {
            c->more = 0;
            break;
        }
    }
    return 1;
}

static int consume(struct comments *c, uint8_t *out, uint32_t n)
{
    while (n) {
        if (c->span.at == c->span.end && !next_page(c)) return 0;
        uint32_t count = c->span.end - c->span.at;
        if (count > n) count = n;
        if (out) {
            if (!tag_read(c->file, c->span.at, out, count)) return 0;
            out += count;
        }
        c->span.at += count;
        n -= count;
    }
    return 1;
}

static int vorbis(struct comments *c, struct tags *t)
{
    uint8_t raw[96];
    if (!consume(c, raw, 4) || !consume(c, NULL, shared_ogg_le32(raw)) ||
        !consume(c, raw, 4)) return 0;
    uint32_t count = shared_ogg_le32(raw);
    if (count > 4096) return 0;
    while (count--) {
        if (!consume(c, raw, 4)) return 0;
        uint32_t n = shared_ogg_le32(raw);
        if (n >= sizeof raw) {
            if (!consume(c, NULL, n)) return 0;
            continue;
        }
        if (!consume(c, raw, n)) return 0;
        raw[n] = 0;
        for (unsigned i = 0; i < n && raw[i]; ++i) {
            if (raw[i] != '=') continue;
            raw[i] = 0;
            field(t, (char *)raw, (char *)raw + i + 1);
            break;
        }
    }
    return 1;
}

static int ogg(struct comments *c, struct tags *t)
{
    uint8_t h[58];
    struct shared_ogg_page page;
    struct shared_ogg_info info;
    if (!tag_read(c->file, 0, h, sizeof h) || shared_ogg_page(h, sizeof h, &page) != 1 ||
        page.segments != 1 || page.flags != 2 || page.sequence || page.bytes > sizeof h ||
        !shared_ogg_identify(h + 28, page.bytes - 28, &info)) return 0;
    c->span.at = c->span.end = page.bytes;
    c->serial = page.serial;
    c->sequence = c->more = 1;
    unsigned n = info.opus ? 8 : 7;
    return consume(c, h, n) && !memcmp(h, info.opus ? "OpusTags" : "\3vorbis", n) && vorbis(c, t);
}

static uint32_t read_gains(const char *path)
{
    struct tag_reader *r = tag_open(path);
    if (!r) return BOTH_UNITY;
    struct tags t = {0};
    struct comments c = {.file = r};
    uint8_t h[8];
    int ok = 0;
    if (tag_read(r, 0, h, sizeof h)) {
        if (!memcmp(h, "OggS", 4)) ok = ogg(&c, &t);
        else if (!memcmp(h + 4, "ftyp", 4)) ok = mp4(r, &t);
        else if (tag_flac(r, 4, &c.span)) ok = vorbis(&c, &t);
        else if (!memcmp(h, "ID3", 3) || (h[0] == 255 && (h[1] & 0xe0) == 0xe0)) {
            ok = tag_id3(r, "TXXX", txxx, &t);
            if (!ok || (!t.track.source && !t.album.source)) {
                t = (struct tags){0};
                ok = ape(r, &t);
            }
        }
    }
    tag_close(r);
    if (!ok) return BOTH_UNITY;
    unsigned track = multiplier(&t.track, t.track.peak);
    int peak = t.album.peak > t.track.peak ? t.album.peak : t.track.peak;
    unsigned album = t.album.source ? multiplier(&t.album, peak) : track;
    return track | album << 16;
}

/* OSOS 2.0.5: 081cf848/081cf8b4 release/allocate one of 32 stream IDs.
 * The first open can precede a shell snapshot and the decoder can change
 * before the next UI tick. Bind gain to the actual stream, never the UI row.
 * Only a compact path value survives OpenUpcoming, not a native pointer. */
enum { STREAM_SLOTS = 32 };
struct stream {
    volatile uint32_t ticket;
    volatile uint32_t gains; /* Q14 track | album << 16; zero until read */
    volatile uint8_t spoken;
    uint8_t key[MediaRecord_path_mode - MediaRecord_path + 2]; /* through present flag */
};
static struct stream streams[STREAM_SLOTS];
static volatile uint32_t opened;
static volatile uint8_t mode;
static uint32_t seen, active;

static void stream_opened(unsigned id, const uint8_t *key, unsigned kind)
{
    if (id >= STREAM_SLOTS) return;
    struct stream *s = streams + id;
    uint32_t irq = rv_irq_save();
    s->ticket = ++opened;
    s->spoken = spoken_kind(kind);
    if (key) memcpy(s->key, key, sizeof s->key);
    s->gains = key ? 0 : BOTH_UNITY;
    rv_irq_restore(irq);
}

int audio_spoken_stream(unsigned id)
{
    /* During a mid-track launch there is no OpenUpcoming ticket. In that
     * case use only the current stream of the locked, verified spoken track. */
    if (id >= STREAM_SLOTS) return 0;
    return streams[id].ticket ? streams[id].spoken : id == Audio_CurrentStreamId;
}

static const uint8_t *media_record(const void *source)
{
    /* TrackLoader accepts other playback sources too. Only MediaPlaybackSource
     * (2.0.5 constructor 082281e0, vtable literal 08228228) has a MediaItem
     * filled by 08227f30. This is a type check, not a vtable modification. */
    if (!source || RV_FIELD(source, 0, uint32_t) != 0x089a9298) return NULL;
    return RV_FIELD(source, MediaPlaybackSource_item + MediaItem_record, const uint8_t *);
}

static const uint8_t *shared_key(const uint8_t *record)
{
    unsigned kind = record ? record[MediaRecord_path_mode] : 0;
    return kind == RenewSharedPathMode || kind == RenewSharedLosslessPathMode
         ? record + MediaRecord_path : NULL;
}

uint32_t audio_upcoming(uint32_t engine, uint32_t path, uint32_t out_id, uint32_t params,
                        const void *next)
{
    /* Snapshot before calling the other filters. Always forward, even for
     * formats we do not process; the independent codec library runs here. */
    void *loader = RV_FIELD(MeCCAPlayer_state, MeCCAPlayerState_track_loader, void *);
    void *source = loader ? RV_FIELD(loader, TrackLoader_source, void *) : NULL;
    const uint8_t *record = media_record(source);
    unsigned kind = record ? RV_FIELD(record, MediaRecord_media_kind, uint32_t) : 0;
    const uint8_t *key = shared_key(record);
    uint8_t copy[sizeof streams[0].key];
    int shared = key != NULL;
    if (shared) memcpy(copy, key, sizeof copy);
    uint32_t result = rv_hook_next(next, engine, path, out_id, params, 0, 0);
    if (result != MediaStreamOpen_Failed)
        stream_opened(*(const uint32_t *)(uintptr_t)out_id, shared ? copy : NULL, kind);
    return result;
}

static void prepare(struct stream *s)
{
    uint8_t key[sizeof s->key];
    uint32_t irq = rv_irq_save(), ticket = s->ticket;
    if (s->gains) {
        rv_irq_restore(irq);
        return;
    }
    if (ticket) memcpy(key, s->key, sizeof key);
    rv_irq_restore(irq);

    const char *path;
    struct legacy_path file;
    if (ticket) {
        path = !LegacyMediaPath_Expand(key, &file) && !file.volume ? file.text : NULL;
    } else {
        /* The extension may have loaded in the middle of playback. */
        int id = music_shell()->playback.track_index;
        if (id < 0 || !player_track_shared(id)) return;
        path = music_path(id);
    }
    uint32_t gains = path ? read_gains(path) : BOTH_UNITY;
    irq = rv_irq_save();
    if (s->ticket == ticket) s->gains = gains;
    rv_irq_restore(irq);
}

void audio_update(void)
{
    if (!mode || !cfw_disk_idle() || music_shell()->playback.track_index < 0) return;
    uint32_t id = Audio_CurrentStreamId;
    if (id >= STREAM_SLOTS) return;
    struct stream *s = streams + id;
    if (!s->gains) {
        prepare(s);
        return;
    }
    if (seen == opened && active == id) return;
    seen = opened;
    active = id;
    /* Read at most one original per UI turn. The next native open is the
     * next queued track, even in Shuffle. Never walk the entire queue. */
    uint32_t upcoming = s->ticket + 1;
    for (unsigned i = 0; i < STREAM_SLOTS; ++i) {
        if (streams[i].ticket == upcoming && !streams[i].gains) {
            prepare(streams + i);
            break;
        }
    }
}

void audio_open(void)
{
    uint8_t value = OFF;
    rv_setting_read(renew_shell->owner, KEY_AUDIO, &value, sizeof value);
    mode = value <= ALBUM ? value : OFF;
    active = UINT32_MAX;
    rate_open();
}

void audio_close(void)
{
    mode = OFF;
    rate_close();
}

int panel_audio(struct rv_panel *p, int event, int arg)
{
    static const char *const labels[] = {"Off", "ReplayGain: Track", "ReplayGain: Album"};
    if (event == RV_PANEL_OPEN) {
        p->count = sizeof labels / sizeof labels[0];
        p->selected = mode;
    } else if (event == RV_PANEL_ROW) {
        p->label = ui_tr(labels[arg]);
        if (mode == arg) p->value = "\xe2\x9c\x93";
    } else if (event == RV_PANEL_SELECT) {
        if (arg != mode) {
            uint8_t value = arg;
            if (!cfw_disk_idle() || rv_setting_write(renew_shell->owner, KEY_AUDIO, RV_SETTING_TYPE_BLOB,
                                                      &value, sizeof value) != RV_OK)
                return RV_PANEL_UNAVAILABLE;
            mode = value;
            rv_setting_flush();
        }
        return RV_PANEL_CLOSE;
    } else if (event == RV_PANEL_BACK) {
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}

/* Pump only. Smooth changes of a scalar over the SDK fade interval without
 * allocating a second PCM buffer. A new stream never inherits the old gain.
 * This stage gets one in-place buffer, not concurrent track streams. */
static RV_ARM void process(int16_t *pcm, uint32_t frames, unsigned id, unsigned choice)
{
    static unsigned playing_id, ticket, left;
    static int current = UNITY, target = UNITY, start, ceiling = INT16_MAX;
    const struct stream *s = streams + id;
    uint32_t pair = s->gains;
    int q = !pair ? UNITY : choice == TRACK ? pair & 65535 : pair >> 16;
    if (id != playing_id || ticket != s->ticket) {
        playing_id = id;
        ticket = s->ticket;
        current = target = q;
        ceiling = INT16_MAX;
        left = 0;
    }
    /* A file peak can be stale or precede EQ. Lower a boost before a
     * real over, both channels together; hold the cap for this stream. */
    if (ceiling > UNITY && (q > UNITY || current > UNITY)) {
        int peak = 0;
        for (uint32_t i = 0; i < frames * 2; ++i) {
            int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
            if (a > peak) peak = a;
        }
        if (peak * ceiling > INT16_MAX * UNITY)
            ceiling = peak >= INT16_MAX ? UNITY : INT16_MAX * UNITY / peak;
    }
    if (q > ceiling) q = ceiling;
    if (current > ceiling) {
        current = target = ceiling;
        left = 0;
    }
    if (target != q) {
        start = current;
        target = q;
        left = RV_FADE_FRAMES;
    }
    while (left && frames) {
        --left;
        --frames;
        current = target + (((start - target) * (int)left) >> RV_FADE_SHIFT);
        pcm[0] = rv_saturate16((pcm[0] * current + UNITY / 2) >> 14);
        pcm[1] = rv_saturate16((pcm[1] * current + UNITY / 2) >> 14);
        pcm += 2;
    }
    if (current != UNITY)
        for (uint32_t i = 0; i < frames * 2; ++i)
            pcm[i] = rv_saturate16((pcm[i] * current + UNITY / 2) >> 14);
}

static void output_pcm(int16_t *samples, uint32_t frames, const void *context)
{
    unsigned choice = mode;
    if (!choice) return;
    uint32_t rate, id = Audio_CurrentStreamId;
    if (id < STREAM_SLOTS && rv_audio_stereo16(context, frames, 8000, 48000, &rate))
        process(samples, frames, id, choice);
}

uint32_t audio_output(uint32_t samples, uint32_t frames, uint32_t context, const void *next)
{
    output_pcm((int16_t *)(uintptr_t)samples, frames, (const void *)(uintptr_t)context);
    return rv_hook_next(next, samples, frames, context, 0, 0, 0);
}
