/* SPDX-License-Identifier: GPL-3.0-only */

#ifndef CODEC_STREAM_H
#define CODEC_STREAM_H
#include "codec.h"

/* Audio_PCMBuffer0 and 1 hold this many stereo frames: the most one commit
 * to the output carries, and the most frames per read the parser reports. */
enum { STREAM_OUTPUT_FRAMES_MAX = 4096 };

/* A parser on the file at `path`, before a codec has started it; NULL when
 * the file fails to open or memory runs out. */
struct codec_stream *stream_create(const char *path);
/* Runs the codec's open. On CODEC_OPEN_STARTED the stream is a live parser;
 * otherwise it stays as it was, for the next codec or stream_free. */
enum codec_open_result stream_start(struct codec_stream *stream, const struct codec *codec);
/* A live parser that plays 1 ms of silence as 16-bit PCM: the placeholder
 * that keeps the look-ahead going past a refused file. */
struct codec_stream *stream_create_silent(void);
/* Frees a stream before any codec has started it. */
void stream_free(struct codec_stream *stream);
/* Around MediaStream_Open: from the factory filter's handover until the
 * OpenStream call returns, the parser's open waits. `id` is the stream id
 * Apple gave the stream. */
void stream_opening(struct codec_stream *stream);
void stream_opened(struct codec_stream *stream, uint32_t id);
/* Closes and frees a started parser that Apple left with the library. */
void stream_discard(struct codec_stream *stream);
/* 1 when `parser` is a live placeholder of the library. */
int stream_is_placeholder(const void *parser);

/* What the decoder needs of the stream with Apple's id `id`: its codec,
 * format and the framer's state. 0 when no live parser has that id. With
 * `framer` given, the framer's state stays until stream_unhold. */
int stream_lookup(uint32_t id, const struct codec **codec, struct codec_format *format,
                  const void **framer);
void stream_unhold(uint32_t id);
/* The seek the parser of stream `id` last positioned to: the frame the
 * first chunk read next starts at, and the first frame the decoder
 * delivers. 1 once per seek, then 0 until the next. */
int stream_take_seek(uint32_t id, uint64_t *start, uint64_t *target);

/* For codec_unbind: stops playback while a stream of `codec` is open,
 * waits up to 2 s for Apple to close them and closes the framers left. */
void stream_release(const struct codec *codec);
/* For the library's unload: stops playback while any parser lives and
 * waits up to 2 s for Apple to delete them. */
void stream_release_all(void);

#endif
