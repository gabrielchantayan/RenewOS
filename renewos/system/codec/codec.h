/* SPDX-License-Identifier: GPL-3.0-only */

/* The codec library plays the files of the format extensions the way Apple's
 * player plays its own compressed formats. A format extension hands the
 * library a struct codec with codec_bind when it loads. When Apple opens a
 * stream on a path the codec claims, the library opens the file and runs the
 * codec's open, which reads the header with codec_read. From then on two
 * halves of the codec work on two tasks:
 *
 * - the framer, on Apple's stream cache task: it cuts the file bytes the
 *   library reads into the pool blocks into chunks, one frame or packet
 *   each, and the library writes one chunk descriptor per chunk;
 * - the decoder, on Apple's decode task: it decodes one chunk at a time into
 *   planar samples, which the library halves in rate when needed, dithers to
 *   16 bits and hands to the output queue. It starts from what the framer's
 *   open read of the header.
 *
 * No RV_MODULE_CALL here: a call into a library is a long call. */

#ifndef CODEC_H
#define CODEC_H
#include "osos-2.0.5.h"
#include <stdint.h>

enum {
    CODEC_PLANES = 2,
    CODEC_RATE_MIN = 8000, /* the lowest rate Apple's WAV and AIFF parsers take */
    CODEC_RATE_MAX = 48000, /* what Apple's output path accepts; halve higher rates until they fit */
    CODEC_BOUND_MAX = 8,
    /* The most bytes one chunk may take: a pool block less its trailer and
     * the descriptors of the chunks before it. A framer drops a larger one. */
    CODEC_CHUNK_MAX = MediaStream_BlockBytes - 4096,
};

/* What a stream is: `rate` and `frames` of the source, in 1 or 2 `channels`.
 * The decoder delivers planar int32 samples of `depth` significant bits
 * each, 16 to 30 (a full-scale sample is +-(1 << (depth - 1))); `bits` is
 * the source's own bit depth, and above 16 the output is dithered.
 * `preroll` is how many frames before a seek target the decoder has to see
 * before its output is right (Opus: 100 ms; Vorbis: one packet; FLAC: 0).
 * `chunk_frames_max` is the most frames one chunk decodes to. */
struct codec_format {
    uint32_t rate;
    uint64_t frames;
    uint8_t channels;
    uint8_t depth;
    uint8_t bits;
    uint32_t preroll;
    uint32_t chunk_frames_max;
};

/* One chunk the framer found in the bytes it was given: `start` is where the
 * chunk begins in them, `bytes` its length, `consumed` how many of the given
 * bytes the framer used up, page or frame headers included. `frame` is the
 * stream frame the chunk starts at, or a frame at or before it that rises or
 * stays from chunk to chunk (Ogg: the previous page's granule for every
 * packet of a page). `frames` is the chunk's length in frames, 0 when
 * unknown. A framer may move chunk bytes down over headers inside the given
 * bytes to make a chunk contiguous. */
struct codec_chunk {
    uint32_t start, bytes, consumed;
    uint32_t frames;
    uint64_t frame;
};

struct codec_stream;

/* A codec's open answers CODEC_OPEN_APPLE when it runs out of memory, so
 * that the file stays playable. */
enum codec_open_result {
    CODEC_OPEN_APPLE,   /* the next codec takes the file, then Apple's parser */
    CODEC_OPEN_REFUSED, /* the codec's file, unplayable: the player passes over it */
    CODEC_OPEN_STARTED, /* *format and *state set */
};

/* The read side. open runs where Apple opens the stream; next and seek run
 * on the task that fills the stream's blocks, one call at a time; close runs
 * on whichever task drops the stream, after every other call has returned.
 * open: reads the header with codec_read and decides. On CODEC_OPEN_STARTED
 * the library owns `*state` and frees it through close.
 * next: the first chunk in data[0..bytes), which hold the file from `offset`
 * on. 1 with *out set; 0 with out->consumed bytes to drop, or 0 bytes when a
 * whole chunk needs more data (the library reads on, or ends the stream at
 * the end of the file); negative when the stream is beyond repair. Header
 * bytes are dropped: the decoder reads the headers itself at start.
 * seek: the file offset to read from so that the first chunk there starts
 * at or before `frame`, and *start_frame, the frame it starts at. */
struct codec_framer {
    enum codec_open_result (*open)(struct codec_stream *stream, struct codec_format *format,
                                   void **state);
    int (*next)(void *state, uint8_t *data, uint32_t bytes, uint64_t offset,
                struct codec_chunk *out);
    int (*seek)(void *state, uint64_t frame, uint64_t *offset, uint64_t *start_frame);
    void (*close)(void *state);
};

/* The decode side, for one stream at a time.
 * start: the decoder's state for a stream of `format`, from Audio_StartStream
 * while the stream is open. `framer` is the framer's state for the same
 * stream, which holds what its open read of the header, so that the start
 * reads nothing from the disk: the disk may be asleep while the stream's
 * data sits in the cache. 0 on success.
 * decode: one chunk, or the next part of one, into planes[0..channels-1],
 * which stay valid until the next call; decode task. It returns the frames
 * it decoded. 0 means a chunk without output. A negative value means an
 * error in this chunk; the decoder goes on with the next one. A decoder
 * whose chunks hold more frames than its planes keeps what it still needs
 * of the chunk and sets *more, which the library clears before the call:
 * the chunk goes back to the cache at once, and the next call comes with no
 * chunk (NULL, 0 bytes) for the next part, until *more stays clear. A chunk
 * stays fetched only inside one call: Apple's stream close waits for it.
 * reset: runs before the first chunk after a seek. `start` is the stream
 * frame the first chunk's output stands for, the value the framer's seek
 * reported in *start_frame, 0 when the stream is at its beginning. The
 * decoder flushes what it holds, the parts of a chunk not delivered
 * included, and treats the next chunks as the pre-roll.
 * stop: frees the state. */
struct codec_decoder {
    int (*start)(void **state, const struct codec_format *format, const void *framer);
    int (*decode)(void *state, const uint8_t *chunk, uint32_t bytes, int32_t **planes,
                  int *more);
    void (*reset)(void *state, uint64_t start);
    void (*stop)(void *state);
};

/* A format. `name` is its key in SysInfoExtended's AudioCodecs dict, NULL
 * for none; the entry advertises `rate_max` and `bits_max` (left out when
 * 0, for a lossy codec). claims: 1 for a path of the format, by its
 * extension; any task. */
struct codec {
    const char *name;
    uint32_t rate_max;
    uint8_t bits_max;
    int (*claims)(const char *path);
    struct codec_framer framer;
    struct codec_decoder decoder;
};

/* Optional service of the codec library, obtained through rv_extension_service.
 * pcm16 borrows interleaved output until the next decode, with the same chunk,
 * frame count and more contract as codec_decoder.decode. Used only for native
 * 16-bit streams at output rates. Other streams use the planar decoder. */
typedef int (*codec_pcm16_decoder)(void *state, const uint8_t *chunk, uint32_t bytes,
                                   const int16_t **pcm, int *more);

struct codec_service {
    void (*bind_pcm16)(const struct codec *codec, codec_pcm16_decoder pcm16);
};

/* Puts a codec in play, from the extension's entry. The library reads the
 * codec until codec_unbind. */
void (codec_bind)(const struct codec *codec);
/* For an extension providing several formats: nonzero on success, so its
 * entry can unwind partial registration before the library scanner runs. */
int (codec_bind_checked)(const struct codec *codec, codec_pcm16_decoder pcm16);
/* For the extension's unload: takes the codec out of play, stops playback
 * while a stream of it is open and waits up to 2 s until Apple has closed
 * every one. A stream open after that loses its framer, and its reads
 * fail. UI task. */
void (codec_unbind)(const struct codec *codec);

/* Up to `bytes` of the file at `offset`, and the file's size, for a codec's
 * open and seek. codec_read returns the bytes read. */
uint32_t (codec_read)(struct codec_stream *stream, uint64_t offset, void *buffer, uint32_t bytes);
uint64_t (codec_file_size)(struct codec_stream *stream);

#endif
