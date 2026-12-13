/* SPDX-License-Identifier: GPL-3.0-only */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#include "rvx-sdk/rv_libc.h"
#undef _Static_assert
#include <assert.h>
#include <string.h>

static uint8_t audio[8192];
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
    assert(file == audio && !origin && at <= sizeof audio);
    seeks++;
    offset = at;
    return 0;
}
static int file_read(void *file, void *out, uint32_t n, uint32_t *got)
{
    assert(file == audio && offset + n <= sizeof audio);
    reads++;
    if (fail_read)
        return -1;
    memcpy(out, audio + offset, n);
    offset += n;
    *got = n;
    return 0;
}
static int file_size(void *file, uint32_t *n)
{
    assert(file == audio);
    *n = sizeof audio;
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
    memcpy(audio + sizeof audio - 128, "TAG", 3);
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
    assert(rvx_shared_track_read(&path, 6, 1, &t) < 0 && !handles);
    return 0;
}
