/* SPDX-License-Identifier: GPL-3.0-only */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#include "rvx-sdk/rv_libc.h"
#undef _Static_assert
#include <assert.h>
#include <string.h>

static uint8_t audio[131072 + 8192];
static unsigned audio_size = 8192;
static unsigned offset, seeks, reads, handles;
static int missing, fail_read;

static int file_open(const struct osos_path *path, uint32_t mode, void **out)
{
    assert(!path->volume && mode == 1 && !handles);
    if (missing)
        return -43;
    handles++;
    offset = 0;
    *out = audio;
    return 0;
}
static int file_seek(void *file, uint64_t at, int origin)
{
    assert(file == audio && !origin && at <= audio_size);
    seeks++;
    offset = at;
    return 0;
}
static int file_read(void *file, void *out, uint32_t n, uint32_t *got)
{
    assert(file == audio && offset + n <= audio_size);
    reads++;
    if (fail_read && !--fail_read)
        return -1;
    memcpy(out, audio + offset, n);
    offset += n;
    *got = n;
    return 0;
}
static int file_size(void *file, uint32_t *n)
{
    assert(file == audio);
    *n = audio_size;
    return 0;
}
static void file_close(void *file)
{
    assert(file == audio && handles == 1);
    handles--;
}
#define osos_file_open file_open
#define osos_file_read file_read
#define osos_file_size file_size
#define osos_file_close file_close
#define osos_file_seek file_seek
#include "payload/rvx/shared_track.c"

static void put_be(uint8_t *p, uint32_t value, unsigned bytes)
{
    while (bytes) {
        p[--bytes] = value;
        value >>= 8;
    }
}

static void put_le(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = value >> (8 * i);
}

static void mp3_tags(void)
{
    struct shared_track t;
    struct osos_path path;
    osos_path_init(&path, "/song.mp3");
    static const uint8_t tags[] = {
        'I','D','3',4,0,0,0,0,0,30,
        'T','P','E','2',0,0,0,5,0,0,3,'B','a','n','d',
        'T','C','M','P',0,0,0,5,0,0,1,0xff,0xfe,'1',0,
    };
    memset(audio, 0, audio_size);
    memcpy(audio, tags, sizeof tags);
    uint8_t *frame = audio + sizeof tags;
    memcpy(frame, "\xff\xfb\x90\0", 4);
    memcpy(frame + 417, frame, 4);
    memcpy(frame + 36, "Info", 4);
    frame[43] = 1;
    frame[47] = 100;
    memcpy(frame + 48, "LAME3.100", 9);
    memcpy(frame + 69, "\x24\x03\x60", 3);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(t.compilation == 1 && !strcmp(t.album_artist, "Band"));
    assert(t.pregap == 576 && t.postgap == 864 && t.sample_count == 113760 && t.duration_ms == 2579);
    audio[sizeof tags - 2] = '0';
    /* A LAME signature beyond this 104-byte frame belongs to another frame. */
    frame[2] = 0x10;
    memcpy(frame + 104, frame, 4);
    frame[43] = 15;
    memcpy(frame + 156, frame + 48, 24);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(!t.compilation && !t.pregap && !t.postgap && !t.sample_count && t.duration_ms == 2612);
    audio[25] = 'X';
    audio[sizeof tags - 2] = '1';
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && !t.compilation);
    /* UTF-8 TXXX descriptor as emitted by FFmpeg. */
    memmove(frame + 3, frame, 421);
    audio[9] += 3;
    memcpy(audio + 25, "TXXX\0\0\0\10\0\0\3TCMP\0" "1\0", 18);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && t.compilation);
    audio[36] = 'A';
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && !t.compilation);
}

static void mp3_dates(void)
{
    struct shared_track t;
    struct osos_path path;
    osos_path_init(&path, "/show.mp3");
    static const uint8_t tags[] = {
        'I','D','3',4,0,0,0,0,0,42,
        'T','D','R','L',0,0,0,11,0,0,3,'2','0','2','4','-','0','2','-','2','9',
        'T','D','R','C',0,0,0,11,0,0,3,'2','0','2','3','-','0','5','-','0','1',
    };
    memset(audio, 0, audio_size);
    memcpy(audio, tags, sizeof tags);
    memcpy(audio + sizeof tags, "\xff\xfb\x90\0", 4);
    memcpy(audio + sizeof tags + 417, audio + sizeof tags, 4);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(t.year == 2024 && t.month == 2 && t.day == 29);
    audio[24] = '3'; /* Invalid leap date falls back to recording date. */
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(t.year == 2023 && t.month == 5 && t.day == 1);
    audio[3] = 3;
    memcpy(audio + 10, "TDAT\0\0\0\5\0\0\0" "3112TYER\0\0\0\5\0\0\0" "2022", 30);
    memset(audio + 40, 0, 12);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(t.year == 2022 && t.month == 12 && t.day == 31);
    assert(shared_published(1970, 1, 1) == 2082844800u);
    assert(!shared_published(2021, 2, 29) && !shared_published(2024, 4, 31));
    assert(!shared_published(2040, 2, 7) && !shared_published(1903, 12, 31));
}

static unsigned start_atom(const char *type)
{
    unsigned start = offset;
    memcpy(audio + start + 4, type, 4);
    offset += 8;
    return start;
}

static void end_atom(unsigned start)
{
    put_be(audio + start, offset - start, 4);
}

static void m4a_tags(void)
{
    struct shared_track t;
    struct osos_path path;
    osos_path_init(&path, "/song.m4a");
    memset(audio, 0, audio_size);
    offset = 0;
    unsigned moov = start_atom("moov");
    unsigned trak = start_atom("trak");
    unsigned edits = start_atom("free");
    end_atom(edits);
    unsigned mdia = start_atom("mdia");
    unsigned hdlr = start_atom("hdlr");
    offset += 8;
    memcpy(audio + offset, "soun", 4);
    offset += 4;
    end_atom(hdlr);
    unsigned mdhd = start_atom("mdhd");
    offset += 12;
    put_be(audio + offset, 44100, 4);
    unsigned timescale = offset;
    put_be(audio + offset + 4, 102400, 4);
    offset += 8;
    end_atom(mdhd);
    unsigned minf = start_atom("minf");
    unsigned stbl = start_atom("stbl");
    unsigned stsd = start_atom("stsd");
    put_be(audio + offset + 4, 1, 4);
    offset += 8;
    unsigned codec = start_atom("alac");
    offset += 24;
    put_be(audio + offset, 44100, 2);
    offset += 4;
    unsigned protection = start_atom("free");
    end_atom(protection);
    end_atom(codec);
    end_atom(stsd);
    end_atom(stbl);
    end_atom(minf);
    end_atom(mdia);
    end_atom(trak);
    unsigned chapter = start_atom("trak");
    unsigned chapter_mdia = start_atom("mdia");
    unsigned chapter_handler = start_atom("hdlr");
    offset += 8;
    unsigned handler = offset;
    memcpy(audio + offset, "text", 4);
    offset += 4;
    end_atom(chapter_handler);
    end_atom(chapter_mdia);
    end_atom(chapter);
    unsigned udta = start_atom("udta");
    unsigned meta = start_atom("meta");
    offset += 4;
    unsigned ilst = start_atom("ilst");
    unsigned album_artist = start_atom("aART");
    unsigned data = start_atom("data");
    offset += 8;
    memcpy(audio + offset, "Band", 4);
    offset += 4;
    end_atom(data);
    end_atom(album_artist);
    unsigned date = start_atom("\xa9" "day");
    data = start_atom("data");
    offset += 8;
    memcpy(audio + offset, "2023-11-01T21:00:00Z", 20);
    offset += 20;
    end_atom(data);
    end_atom(date);
    unsigned cpil = start_atom("cpil");
    data = start_atom("data");
    audio[offset + 3] = 21;
    offset += 8;
    unsigned value = offset;
    audio[offset++] = 1;
    end_atom(data);
    end_atom(cpil);
    unsigned freeform = start_atom("----");
    unsigned mean = start_atom("mean");
    offset += 4;
    memcpy(audio + offset, "com.apple.iTunes", 16);
    offset += 16;
    end_atom(mean);
    unsigned name = start_atom("name");
    offset += 4;
    memcpy(audio + offset, "iTunSMPB", 8);
    offset += 8;
    end_atom(name);
    data = start_atom("data");
    audio[offset + 3] = 1;
    offset += 8;
    static const char smpb[] = " 00000000 00000840 000001C0 0000000000018600 00000000";
    memcpy(audio + offset, smpb, sizeof smpb - 1);
    offset += sizeof smpb - 1;
    end_atom(data);
    end_atom(freeform);
    end_atom(ilst);
    end_atom(meta);
    end_atom(udta);
    end_atom(moov);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && t.format == SHARED_ALAC);
    assert(t.compilation && !strcmp(t.album_artist, "Band") && t.duration_ms == 2321 && !t.sample_count);
    assert(t.year == 2023 && t.month == 11 && t.day == 1);
    osos_path_init(&path, "/song.M4B");
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && t.format == SHARED_ALAC);
    osos_path_init(&path, "/song.mP4");
    memcpy(audio + handler, "vide", 4);
    assert(!rvx_shared_track_read(&path, 6, 0, &t));
    memcpy(audio + handler, "text", 4);
    memcpy(audio + codec + 4, "enca", 4);
    assert(!rvx_shared_track_read(&path, 6, 0, &t));
    memcpy(audio + codec + 4, "drms", 4);
    assert(!rvx_shared_track_read(&path, 6, 0, &t));
    memcpy(audio + codec + 4, "Opus", 4);
    assert(!rvx_shared_track_read(&path, 6, 0, &t));
    memcpy(audio + codec + 4, "mp4a", 4);
    memcpy(audio + protection + 4, "sinf", 4);
    assert(!rvx_shared_track_read(&path, 6, 0, &t));
    memcpy(audio + protection + 4, "free", 4);
    audio[value] = 0;
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && !t.compilation && t.format == SHARED_AAC);
    assert(t.pregap == 2112 && t.postgap == 448 && t.sample_count == 99840 && t.duration_ms == 2263);
    memcpy(audio + edits + 4, "edts", 4);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && !t.sample_count && t.duration_ms == 2321);
    memcpy(audio + edits + 4, "free", 4);
    put_be(audio + timescale, 48000, 4);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && !t.sample_count);
    put_be(audio + timescale, 44100, 4);
    put_be(audio + timescale + 4, 104448, 4);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1 && !t.sample_count);
}

static unsigned comment(uint8_t *p, const char *text)
{
    unsigned n = strlen(text);
    put_le(p, n);
    memcpy(p + 4, text, n);
    return n + 4;
}

static void streaminfo(unsigned rate, unsigned channels, unsigned bits, unsigned min, unsigned max,
                       unsigned frame)
{
    put_be(audio + 8, min, 2);
    put_be(audio + 10, max, 2);
    put_be(audio + 15, frame, 3);
    put_be(audio + 18, rate << 12 | (channels - 1) << 9 | (bits - 1) << 4, 4);
    put_be(audio + 22, rate, 4);
}

static void flac_tags(void)
{
    struct osos_path path;
    struct shared_track t;
    osos_path_init(&path, "/song.flac");
    audio_size = sizeof audio;
    memset(audio, 0, audio_size);
    memcpy(audio, "fLaC", 4);
    audio[7] = 34;
    audio[42] = 0x84;
    audio[50] = 5;
    unsigned at = 54;
    at += comment(audio + at, "ALBUM ARTIST=Band");
    at += comment(audio + at, "TRACKNUMBER=2/12");
    at += comment(audio + at, "DATE=2018");
    at += comment(audio + at, "ReleaseDate=20190930");
    at += comment(audio + at, "Compilation=1");
    put_be(audio + 43, at - 46, 3);
    streaminfo(96000, 2, 32, 16, 16384, 131072);
    reads = 0;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 1);
    assert(reads == 1 && t.format == SHARED_FLAC && t.duration_ms == 1000);
    assert(t.compilation && !strcmp(t.album_artist, "Band") && t.track == 2 && t.tracks == 12);
    assert(t.year == 2019 && t.month == 9 && t.day == 30);
    audio[at - 1] = '0';
    streaminfo(192000, 2, 24, 4608, 4608, 20485);
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 1);
    assert(t.sample_rate == 192000 && t.duration_ms == 1000);
    streaminfo(8000, 1, 4, 16, 16, 0);
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 1 && !t.compilation);
    static const unsigned bad[][6] = {
        {7999, 1, 16, 16, 4096, 0}, {192001, 2, 24, 4096, 4096, 0},
        {44100, 3, 16, 4096, 4096, 0}, {44100, 2, 3, 4096, 4096, 0},
        {44100, 2, 16, 15, 4096, 0}, {44100, 2, 16, 4096, 4095, 0},
        {44100, 2, 16, 4096, 16385, 0}, {44100, 2, 16, 4096, 4096, 131073},
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        const unsigned *b = bad[i];
        streaminfo(b[0], b[1], b[2], b[3], b[4], b[5]);
        assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 0 && !handles);
    }

    streaminfo(44100, 2, 16, 4096, 4096, 0);
    put_be(audio + 22, 0, 4);
    /* Fixed block #1 starts just before the last read window. A later
     * header with a valid CRC but a mismatched rate must not shadow it. */
    uint8_t *fixed = audio + audio_size - 4098;
    memcpy(fixed, "\xff\xf8\xc9\x18\x01\xc5", 6);
    memcpy(fixed + 100, "\xff\xf8\xca\x18\x01\x78", 6);
    reads = 0;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 1 && t.duration_ms == 185);
    assert(reads == 3);
    /* Variable block, sample 8192, explicit 1024 samples at 44100 Hz. */
    memcpy(fixed + 200, "\xff\xf9\x7d\x18\xe2\x80\x80\x03\xff\xac\x44\x7d", 12);
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 1 && t.duration_ms == 208);
    fail_read = 2;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) < 0 && !handles);
    fixed[5] ^= 1;
    fixed[211] ^= 1;
    memcpy(audio + at, "\xff\xf8\xc9\x18\x00\xc2", 6);
    reads = 0;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 0 && !handles);
    assert(reads <= 34);

    /* A broken metadata header after STREAMINFO. Frame zero straddles
     * a search window; both constant stereo frames have valid CRCs. */
    memset(audio + 42, 0, sizeof audio - 42);
    streaminfo(44100, 2, 16, 4096, 4096, 14);
    put_be(audio + 22, 8192, 4);
    audio[45] = 34;
    unsigned first = 42 + 10 * (4096 - 15) - 2;
    uint8_t *pair = audio + first;
    memcpy(pair, "\xff\xf8\xc9\x18\x00\xc2\0\0\0\0\0\0\xb8\xee"
                 "\xff\xf8\xc9\x18\x01\xc5\0\0\0\0\0\0\x2f\x9b", 28);
    audio_size = first + 28;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 1 && t.duration_ms == 185);
    fail_read = 2;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) < 0 && !handles);
    pair[12] ^= 1;
    assert(!rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t));
    pair[12] ^= 1;
    audio_size = first + 20;
    assert(!rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t));
    audio_size = sizeof audio;
    put_be(audio + 22, 12288, 4);
    memcpy(pair + 14, "\xff\xf8\xc9\x18\x02\xcc\0\0\0\0\0\0\x16\x01", 14);
    assert(!rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t));
}

static uint8_t *page(unsigned flags, unsigned sequence, unsigned granule, const uint8_t *lace, unsigned n)
{
    uint8_t *p = audio + audio_size;
    memcpy(p, "OggS", 4);
    p[5] = flags;
    put_le(p + 6, granule);
    p[14] = 19;
    p[18] = sequence;
    p[26] = n;
    memcpy(p + 27, lace, n);
    audio_size += 27 + n;
    for (unsigned i = 0; i < n; i++)
        audio_size += lace[i];
    return p + 27 + n;
}

static void ogg_tags(void)
{
    struct osos_path path;
    struct shared_track t;
    osos_path_init(&path, "/song.OgG");
    memset(audio, 0, sizeof audio);
    audio_size = 0;
    uint8_t *head = page(2, 0, 0, (uint8_t[]){19}, 1);
    memcpy(head, "OpusHead\1\2", 10);
    head[10] = 120;
    /* Split the little-endian comment count across two physical pages. */
    uint8_t *tags = page(0, 1, 0, (uint8_t[]){255}, 1);
    memcpy(tags, "OpusTags", 8);
    put_le(tags + 8, 241);
    tags[253] = 1;
    uint8_t *rest = page(1, 2, 0, (uint8_t[]){19}, 1);
    comment(rest + 2, "COMPILATION=1");
    uint8_t *eos = audio + audio_size;
    page(4, 3, 48120, (uint8_t[]){3}, 1);
    missing = 1;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) == 0 && !handles);
    missing = 0;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_OGG, &t) == 1);
    assert(t.format == SHARED_OPUS && t.compilation && t.duration_ms == 1000 && t.sample_rate == 48000);
    head[18] = 1;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_OGG, &t) == 0);
    head[18] = 0;
    eos[14]++;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_OGG, &t) == 0);
    eos[14]--;
    eos[5] = 0;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_OGG, &t) == 0);

    osos_path_init(&path, "/song.oga");
    memset(audio, 0, sizeof audio);
    audio_size = 0;
    head = page(2, 0, 0, (uint8_t[]){30}, 1);
    memcpy(head, "\1vorbis", 7);
    head[11] = 1;
    put_le(head + 12, 44100);
    head[28] = 0xb8;
    head[29] = 1;
    tags = page(0, 1, 0, (uint8_t[]){30, 8}, 2);
    memcpy(tags, "\3vorbis", 7);
    tags[11] = 1;
    comment(tags + 15, "TITLE=Song");
    tags[29] = 1;
    memcpy(tags + 30, "\5vorbis", 7);
    uint8_t laces[16];
    memset(laces, 255, sizeof laces);
    laces[15] = 245;
    page(4, 2, 88200, laces, sizeof laces);
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_OGG, &t) == 1 && !handles);
    assert(t.format == SHARED_VORBIS && !t.compilation && !strcmp(t.title, "Song") && t.duration_ms == 2000);
    head[28] = 0xd8;
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_OGG, &t) == 0 && !handles);
}

int main(void)
{
    struct osos_path path;
    struct shared_track t;
    osos_path_init(&path, "/song.Mp3");
    const uint8_t header[] = {0xff, 0xfb, 0x90, 0x00};
    memcpy(audio, header, sizeof header);
    memcpy(audio + 417, header, sizeof header);
    memcpy(audio + 36, "Xing", 4);
    audio[43] = 1;
    audio[47] = 10;
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(t.duration_ms == 261 && t.sample_rate == 44100 && reads == 1 && !seeks && !handles);
    audio[43] = 0;
    memcpy(audio + audio_size - 128, "TAG", 3);
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 1);
    assert(t.duration_ms == 504 && seeks == 1 && !handles);
    audio[0] = 0;
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 0 && !handles);
    fail_read = 1;
    assert(rvx_shared_track_read(&path, 6, 0, &t) < 0 && !handles);
    missing = 1;
    assert(rvx_shared_track_read(&path, 6, 0, &t) < 0 && !handles);
    osos_path_init(&path, "/song.FLAC");
    assert(rvx_shared_track_read(&path, 6, 0, &t) == 0 && !handles);
    assert(rvx_shared_track_read(&path, 6, SHARED_ALLOW_FLAC, &t) < 0 && !handles);
    missing = 0;
    mp3_tags();
    mp3_dates();
    m4a_tags();
    flac_tags();
    ogg_tags();
    return 0;
}
