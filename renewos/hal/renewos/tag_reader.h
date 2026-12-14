/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* Read-only, on-demand lookups on the UI task. Offsets are absolute and
 * spans half-open. The reader owns the file and its small read-ahead cache. */
struct tag_reader {
    void *file;
    uint32_t size, start, end, reads;
    uint8_t buffer[1024];
};
struct tag_span { uint32_t at, end; };
struct tag_reader *tag_open(const char *path);
void tag_close(struct tag_reader *r);
int tag_read(struct tag_reader *r, uint32_t at, void *out, uint32_t n);
uint32_t tag_be(const uint8_t *p, unsigned bytes);
uint32_t tag_sync(const uint8_t *p); /* UINT32_MAX for invalid synchsafe */
int tag_box(struct tag_reader *r, struct tag_span parent, const char name[4], struct tag_span *body);
int tag_flac(struct tag_reader *r, unsigned type, struct tag_span *out);

enum { TAG_FIELD_MAX = 32767 };
/* Borrow one unescaped ID3 payload at a time. Nonzero from visit stops the
 * scan and returns success. Frame headers, grouping and DLI are removed. */
typedef int (*tag_visit)(const uint8_t *payload, unsigned n, unsigned version, void *ctx);
int tag_id3(struct tag_reader *r, const char name[4], tag_visit visit, void *ctx);

/* ID3 encodings 0..3, or explicit little-endian after an earlier BOM.
 * Returns nonempty, valid UTF-8, clipped only at code point boundaries. */
enum { TAG_LATIN1, TAG_UTF16, TAG_UTF16BE, TAG_UTF8, TAG_UTF16LE };
int tag_text(char *out, unsigned capacity, const uint8_t *p, unsigned n, unsigned encoding);
