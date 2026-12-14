/* SPDX-License-Identifier: GPL-3.0-only */

/* The library's AudioDecoder: Apple's decode task calls it through the
 * AudioDecoder vtable like PCMDecoder and MeCCADecoder. Each decode fetches
 * one chunk from the stream cache, runs the codec's decoder on it, halves
 * the rate when needed, dithers to 16 bits and commits up to one PCM buffer
 * to the output. While this decoder is installed the decode task runs below
 * the UI task, and at Apple's priority while the output queue, which holds
 * 743 ms, runs low.
 *
 * Based on morgenman/repriseos-with-more-codecs payload/codecs/pump.c (fca3a74)
 * by morgenman. */

#include "decode.h"
#include "osos-2.0.5.h"
#include "rate.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "stream.h"

enum {
    /* The decode task's priority while the library's decoder is installed
     * and the output ring is well filled: below the UI task (0x34), above
     * StreamCacheReadTask (0x3c). Apple's decoders run it at 7. */
    CODEC_DECODE_TASK_PRIORITY = 0x38,
    APPLE_DECODE_TASK_PRIORITY = 7,
    /* The output ring's fill, in eighths of the highest fill seen, at which
     * the decode task moves to Apple's priority and back. */
    RAISE_BELOW_EIGHTHS = 4,
    LOWER_ABOVE_EIGHTHS = 6,
};

struct decoder {
    const void *const *vtable; /* the AudioDecoder vtable: Apple calls through it */
    const struct codec *codec;
    void *state;
    struct codec_format format;
    struct rate rate;
    uint32_t stream_id;
    uint32_t per_read;     /* the most frames one commit holds */
    uint32_t noise;
    uint8_t shift, dither;
    uint8_t ended, paused;
    uint8_t end_sent;      /* the empty End block went out after the last PCM */
    uint8_t end_posted;    /* the end of stream went to EndOfStreamTask after it */
    uint8_t first;         /* the next commit is the first after configure */
    uint64_t position;     /* output frames delivered, from the stream's start */
    uint32_t last_ms;      /* the last PCM block's start ms, which the End block repeats */
    uint64_t target;       /* the source frame a seek asked for: output before it is dropped */
    /* The planes the codec decoded into, and the frames the stages gave
     * from them, as far as taken. */
    int32_t *decoded[CODEC_PLANES];
    int32_t *planes[CODEC_PLANES];
    codec_pcm16_decoder decode_pcm16;
    const int16_t *pcm16;
    uint32_t pending, used;
    uint8_t more;          /* the codec has more output from the last chunk */
    /* The decode task and whether its priority is the library's. */
    uint32_t task;
    uint8_t lowered;
    uint8_t raised;        /* lowered, and at Apple's priority while the output ring is low */
    uint32_t ring, top;    /* the output ring's size, and the highest fill seen in it */
};

extern rv_extension_handle codec_self;
static struct decoder live;
static const void *const vtable[AudioDecoder_unhalt_method / sizeof(void *) + 1];

/* ---- Apple's stream cache and output ---- */

/* The next chunk of the stream: 1 with its bytes and StreamFrameFlags, 0 at
 * the stream's end. */
static int fetch(struct decoder *d, const uint8_t **chunk, uint32_t *bytes, uint32_t *flags)
{
    void *controller = StreamController_Get();
    uint32_t got = 0, ms = 0;
    void *data = 0;
    *flags = 0;
    if (StreamController_FetchFrame(controller, d->stream_id, 0, 0, &got, &data, &ms, flags) ||
        !got)
        return 0;
    *chunk = data;
    *bytes = got;
    return 1;
}

static void release(struct decoder *d)
{
    StreamController_ReleaseFrame(StreamController_Get(), d->stream_id, 0);
}

/* Apple's PCM write buffer: one of Audio_PCMBuffer0 and 1, in turn. */
static int16_t *acquire_output(void)
{
    int16_t *pcm = 0;
    if (Audio_AcquirePCMWriteBuffer(Audio_GetPCMBufferManager(), 0, &pcm, 0))
        return 0;
    return pcm;
}

static void commit_output(struct decoder *d, int16_t *pcm, uint32_t frames, uint32_t start_ms,
                          uint32_t flags)
{
    Audio_CommitPCMWriteBuffer(Audio_GetPCMBufferManager(), 0, 0, pcm, frames, 0, start_ms, flags,
                               d->stream_id);
}

/* ---- the decode task's priority ---- */

/* The decode task's own priority while the library's decoder is installed.
 * A close on another task clears `lowered` and then sets Apple's priority.
 * A close can land before or during this call. The task then finds
 * `lowered` clear and goes back to Apple's priority. */
static void set_own_priority(struct decoder *d, uint32_t priority)
{
    Kernel_SetPriority(0, priority);
    if (!d->lowered)
        Kernel_SetPriority(0, APPLE_DECODE_TASK_PRIORITY);
}

/* The flag changes before the call. */
static void lower_priority(struct decoder *d)
{
    if (d->lowered)
        return;
    d->task = Kernel_GetCurrentTask();
    d->raised = 0;
    d->lowered = 1;
    set_own_priority(d, CODEC_DECODE_TASK_PRIORITY);
}

static void restore_priority(struct decoder *d)
{
    if (!d->lowered)
        return;
    d->lowered = 0;
    d->raised = 0;
    Kernel_SetPriority(d->task, APPLE_DECODE_TASK_PRIORITY);
}

/* The bytes queued in Apple's output ring, up to the committed write that
 * AudioOutputQueue_Read reads to. AudioOutputQueue_Read is the one writer of
 * `read` between rebuilds. AudioOutputQueue_Write is the one writer of
 * `committed_write`. It runs on the decode task, after each decode. A
 * snapshot across a rebuild can give one wrong reading. The next stream's
 * configure clears what that reading left in `top`. */
static uint32_t output_queued(uint32_t *ring)
{
    uint32_t read = RV_FIELD(AudioOutputQueue, AudioOutputQueue_read, volatile uint32_t);
    uint32_t written =
        RV_FIELD(AudioOutputQueue, AudioOutputQueue_committed_write, volatile uint32_t);
    *ring = RV_FIELD(AudioOutputQueue, AudioOutputQueue_ring_bytes, volatile uint32_t);
    return written >= read ? written - read : written + *ring - read;
}

/* The decode task runs below the UI while the output ring is well filled.
 * Below half of its highest fill the task runs at Apple's priority, ahead of
 * the UI, until the ring holds three quarters again. A UI burst such as
 * Cover Flow loading covers then waits for the decoder. The highest fill
 * stops short of the ring's size by the output block Apple keeps free. Runs
 * on the decode task. */
static void pace_priority(struct decoder *d)
{
    if (!d->lowered)
        return;
    uint32_t ring, queued = output_queued(&ring);
    if (ring != d->ring) {
        d->ring = ring;
        d->top = 0;
    }
    if (queued > ring)
        return;
    if (queued > d->top)
        d->top = queued;
    uint32_t eighth = d->top / 8;
    if (!d->raised && queued < eighth * RAISE_BELOW_EIGHTHS) {
        d->raised = 1;
        set_own_priority(d, APPLE_DECODE_TASK_PRIORITY);
    } else if (d->raised && queued > eighth * LOWER_ABOVE_EIGHTHS) {
        d->raised = 0;
        set_own_priority(d, CODEC_DECODE_TASK_PRIORITY);
    }
}

/* ---- the AudioDecoder methods ---- */

static void stop_codec(struct decoder *d)
{
    d->more = 0;
    if (d->codec && d->state)
        d->codec->decoder.stop(d->state);
    d->state = 0;
    rate_free(&d->rate);
    d->pending = d->used = 0;
    d->codec = 0;
}

/* AudioDecoder_configure_method, from Audio_StartStream: the stream's codec
 * and format from its parser, found by the id Audio_StartStream set. -1 when
 * the stream is none of the library's. Commits stay within the frames per
 * read the parser reported: the output waits for that much ring space. */
static int decoder_configure(struct decoder *d, const uint8_t *format)
{
    stop_codec(d);
    const struct codec *codec;
    struct codec_format f;
    const void *framer;
    d->stream_id = Audio_CurrentStreamId;
    d->per_read = *(const uint32_t *)(const void *)(format + AudioDecodeFormat_frames_per_read);
    if (!d->per_read || d->per_read > STREAM_OUTPUT_FRAMES_MAX)
        d->per_read = STREAM_OUTPUT_FRAMES_MAX;
    d->ring = d->top = 0; /* the highest fill depends on the stream's block */
    if (!stream_lookup(d->stream_id, &codec, &f, &framer)) {
        rv_log("codec: configure: no parser for the stream id");
        return -1;
    }
    int stages = rate_stages(f.rate);
    if (stages < 0 || rate_init(&d->rate, f.channels, (uint8_t)stages)) {
        rv_log("codec: configure: rate stage");
        stream_unhold(d->stream_id);
        rate_free(&d->rate);
        return -1;
    }
    d->decode_pcm16 = !stages && f.depth == 16 && f.bits <= 16 ? decoder_pcm16_for(codec) : 0;
    /* A packed-only decoder can have been unbound while the parser is
     * held. Do not schedule a decode through a missing planar entry. */
    if (!d->decode_pcm16 && !codec->decoder.decode) {
        stream_unhold(d->stream_id);
        rate_free(&d->rate);
        return -1;
    }
    int started = codec->decoder.start(&d->state, &f, framer);
    stream_unhold(d->stream_id);
    if (started) {
        rv_log("codec: configure: the codec's start failed");
        rate_free(&d->rate);
        return -1;
    }
    d->codec = codec;
    d->format = f;
    d->shift = (uint8_t)(f.depth - 16);
    d->dither = f.bits > 16;
    d->noise = (uint32_t)(uintptr_t)d ^ (uint32_t)f.frames;
    d->position = 0;
    d->last_ms = 0;
    d->target = 0;
    d->ended = 0;
    d->end_sent = 0;
    d->end_posted = 0;
    d->paused = 0;
    d->first = 1;
    PCMDecoder_ScheduleNext(d); /* the first decode, as Apple's configure methods queue it */
    return 0;
}

/* The first chunk after a seek: the codec and the stages start afresh, and
 * the output before the target is dropped. Audio_StartStream's seek to the
 * start before the first chunk resets the codec too. */
static void apply_seek(struct decoder *d)
{
    uint64_t start, target;
    if (!stream_take_seek(d->stream_id, &start, &target))
        return;
    d->codec->decoder.reset(d->state, start);
    rate_reset(&d->rate, start);
    d->pending = d->used = 0;
    d->position = rate_frames(d->rate.stages, start);
    d->target = target;
}

/* Decodes the next chunk, or the next part of the last one, into the rate
 * stage. The chunk goes back to the cache as soon as the codec has read it:
 * the planes are the codec's own. 0 at the stream's end. */
static int feed_next(struct decoder *d)
{
    for (;;) {
        const uint8_t *chunk = 0;
        uint32_t bytes = 0, flags;
        int more = 0, fetched = !d->more;
        pace_priority(d);
        if (fetched) {
            if (!fetch(d, &chunk, &bytes, &flags))
                return 0;
            if (flags & StreamFrameFlags_AfterSeek)
                apply_seek(d);
        }
        int frames;
        if (d->decode_pcm16)
            frames = d->decode_pcm16(d->state, chunk, bytes, &d->pcm16, &more);
        else
            frames = d->codec->decoder.decode(d->state, chunk, bytes, d->decoded, &more);
        if (fetched)
            release(d);
        d->more = (uint8_t)(more && frames > 0);
        if (frames <= 0)
            continue; /* a chunk without output, or a damaged one */
        if (d->decode_pcm16)
            d->pending = (uint32_t)frames;
        else
            rate_feed(&d->rate, d->decoded, (uint32_t)frames);
        return 1;
    }
}

/* AudioDecoder_decode_method, on the decode task: one output buffer of up
 * to per_read frames, from the frames the stages hold and as many chunks as
 * that takes. */
static int decoder_decode(struct decoder *d)
{
    if (d->paused)
        return -1;
    if (!d->codec)
        return -1;
    lower_priority(d);
    pace_priority(d);
    if (d->end_sent) {
        /* The decode after the End block, as Apple's decoders end: the end of
         * stream goes to EndOfStreamTask_Run, which marks the audio track ended
         * and starts the next track while the queue plays this one out. The
         * End page then only reports the track played out. The codec's state
         * goes first: the next track's configure may run before this returns. */
        if (!d->end_posted) {
            d->end_posted = 1;
            stop_codec(d);
            Semaphore_Post(MeCCA_EndOfStreamSemaphore);
        }
        return -1;
    }
    int16_t *out = acquire_output();
    if (!out)
        return -1;
    if (d->ended) {
        /* The empty End block after the last PCM, as PCMDecoder commits it:
         * the player advances once the output has played everything. */
        d->end_sent = 1;
        commit_output(d, out, 0, d->last_ms, AudioPCMFlags_End);
        return 0;
    }
    uint32_t frames = 0, limit = d->per_read;
    uint64_t end = rate_frames(d->rate.stages, d->format.frames);
    while (frames < limit) {
        if (d->used == d->pending) {
            d->pending = rate_take(&d->rate, d->planes);
            d->used = 0;
            if (!d->pending) {
                if (!d->rate.ended && feed_next(d))
                    continue;
                rate_end(&d->rate);
                d->pending = rate_take(&d->rate, d->planes);
                if (!d->pending) {
                    d->ended = 1;
                    break;
                }
            }
        }
        uint32_t take = d->pending - d->used;
        if (take > limit - frames)
            take = limit - frames;
        /* Drop the pre-roll before a seek target and the frames past the end. */
        uint64_t target = rate_frames(d->rate.stages, d->target), at = d->position + frames;
        if (at < target) {
            d->used += target - at < take ? (uint32_t)(target - at) : take;
            d->position += target - at < take ? (uint32_t)(target - at) : take;
            continue;
        }
        if (at >= end) {
            d->used = d->pending;
            d->ended = 1;
            break;
        }
        if (take > end - at)
            take = (uint32_t)(end - at);
        uint32_t channels = d->format.channels;
        int16_t *dest = out + channels * frames;
        if (d->decode_pcm16)
            memcpy(dest, d->pcm16 + channels * d->used, channels * take * sizeof *dest);
        else
            decoder_convert(dest, d->planes, d->used, take, channels, d->shift,
                            d->dither ? &d->noise : 0);
        d->used += take;
        frames += take;
        /* The advertised last sample can fall exactly on a PCM buffer
         * boundary. Do not fetch another chunk or tag End one buffer late. */
        if (at + take == end) {
            d->ended = 1;
            break;
        }
    }
    uint32_t start_ms = (uint32_t)(d->position * 1000 / (d->format.rate >> d->rate.stages));
    uint32_t flags = d->first ? AudioPCMFlags_First : 0;
    d->position += frames;
    d->first = 0;
    if (frames)
        d->last_ms = start_ms; /* an empty write replaces its page's tag with its own */
    if (!frames && d->ended) {
        d->end_sent = 1;
        start_ms = d->last_ms;
        flags |= AudioPCMFlags_End;
    }
    commit_output(d, out, frames, start_ms, flags);
    return 0;
}

static void decoder_pause(struct decoder *d)
{
    d->paused = 1;
}

/* AudioDecoder_halt_method, before a seek: what the stages and the last
 * chunk left is dropped; the first chunk after the seek sets the position. */
static void decoder_halt(struct decoder *d)
{
    d->paused = 1;
    d->pending = d->used = 0;
    /* The parts of a chunk not delivered are dropped: a codec starts afresh
     * on the next chunk, and the first chunk after the seek resets it. */
    d->more = 0;
    d->ended = d->end_sent = 0;
    rate_reset(&d->rate, 0);
}

static void decoder_resume(struct decoder *d)
{
    d->paused = 0;
    PCMDecoder_ScheduleNext(d);
}

/* AudioDecoder_close_method, from the next decoder selection. */
static void decoder_close(struct decoder *d)
{
    stop_codec(d);
    restore_priority(d);
}

/* AudioDecoder_unhalt_method, after a seek: the next decode runs. */
static int decoder_unhalt(struct decoder *d)
{
    d->paused = 0;
    PCMDecoder_ScheduleNext(d);
    return 0;
}

static void decoder_nothing(struct decoder *d)
{
    (void)d;
}

#define METHOD(offset) [(offset) / sizeof(void *)]

static const void *const vtable[AudioDecoder_unhalt_method / sizeof(void *) + 1] = {
    METHOD(AudioDecoder_pause_method) = (const void *)decoder_pause,
    METHOD(AudioDecoder_resume_method) = (const void *)decoder_resume,
    METHOD(AudioDecoder_configure_method) = (const void *)decoder_configure,
    METHOD(AudioDecoder_close_method) = (const void *)decoder_close,
    METHOD(AudioDecoder_defer_wake_method) = (const void *)decoder_nothing,
    /* The wait and the schedule are PCMDecoder's own: they read nothing of
     * the decoder, so the decode task sleeps in Apple's code and the library
     * unloads while it waits there. */
    METHOD(AudioDecoder_wait_method) = (const void *)PCMDecoder_WaitForWork,
    METHOD(AudioDecoder_decode_method) = (const void *)decoder_decode,
    METHOD(AudioDecoder_slot_2c_method) = (const void *)decoder_nothing,
    METHOD(AudioDecoder_halt_method) = (const void *)decoder_halt,
    METHOD(AudioDecoder_slot_34_method) = (const void *)decoder_nothing,
    METHOD(AudioDecoder_schedule_method) = (const void *)PCMDecoder_ScheduleNext,
    METHOD(AudioDecoder_unhalt_method) = (const void *)decoder_unhalt,
};

/* ---- installing and releasing ---- */

/* 1 when the stream Audio_StartStream is starting has one of the library's
 * parsers. */
static int ours(void)
{
    const struct codec *codec;
    struct codec_format format;
    return stream_lookup(Audio_CurrentStreamId, &codec, &format, 0);
}

/* (slot, format): as AudioDecoder_SelectForCodec, for a stream of the
 * library: the decoder in the slot closes, the library's goes in, selected
 * is set and configure runs. Apple's routine is skipped for it. Any other
 * stream goes on to Apple. */
uint32_t decoder_on_select(uint32_t slot, uint32_t format, const void *hook)
{
    uint8_t *s = (uint8_t *)slot;
    if (!ours())
        return rv_hook_next(hook, slot, format, 0, 0, 0, 0);
    live.vtable = vtable;
    void **decoder = (void **)(void *)(s + AudioDecoderSlot_decoder);
    if (s[AudioDecoderSlot_selected] && *decoder && *decoder != &live) {
        void (*close)(void *) =
            (void (*)(void *))(*(void *const **)*decoder)[AudioDecoder_close_method /
                                                           sizeof(void *)];
        close(*decoder);
    }
    *decoder = &live;
    s[AudioDecoderSlot_selected] = 1;
    return (uint32_t)decoder_configure(&live, (const uint8_t *)format);
}

/* Apple's slot gets PCMDecoder back without a selection, so the next start
 * closes nothing of the library. The decode task waits in PCMDecoder's wait,
 * so no library code runs on it. A decoder of another codec stays. */
void decoder_release(const struct codec *codec)
{
    struct decoder *d = &live;
    if (codec && d->codec && d->codec != codec)
        return;
    stop_codec(d);
    restore_priority(d);
    uint8_t *slot = MeCCA_DecoderSlotRef;
    if (slot && *(void **)(void *)(slot + AudioDecoderSlot_decoder) == d) {
        *(void **)(void *)(slot + AudioDecoderSlot_decoder) = PCMDecoder_Get();
        slot[AudioDecoderSlot_selected] = 0;
    }
}
