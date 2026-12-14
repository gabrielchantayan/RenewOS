/* SPDX-License-Identifier: GPL-3.0-only */

/* The codec library binds the player's sites for every format extension. The
 * extensions hand it their codecs with codec_bind and bind no player sites
 * of their own. */

#include "codec.h"
#include "decode.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "rv_sites.h"
#include "rv_ui.h"
#include "stream.h"

extern rv_extension_handle codec_self;

enum {
    /* Apple's own entries write each value at the codec dict's indent plus one. */
    CODEC_INDENT = 2,
    VALUE_INDENT = 3,
    WAIT_STEP_MS = 20,
};

static const struct codec *volatile bound[CODEC_BOUND_MAX];
static codec_pcm16_decoder packed_decoders[CODEC_BOUND_MAX];
/* Hook calls running codec code, which codec_unbind waits out. */
static volatile uint32_t users;
/* The parser the OpenStream filter opened for `path`, until the factory
 * filter of that stream takes it. Under the interrupt lock. */
static struct {
    const char *path;
    struct codec_stream *parser;
} handoff;

static void use(void)
{
    uint32_t state = rv_irq_save();
    users++;
    rv_irq_restore(state);
}

static void done(void)
{
    uint32_t state = rv_irq_save();
    users--;
    rv_irq_restore(state);
}

int codec_bind_checked(const struct codec *codec, codec_pcm16_decoder pcm16)
{
    int placed = 0;
    uint32_t state = rv_irq_save();
    for (int i = 0; i < CODEC_BOUND_MAX && !placed; i++) {
        if (!bound[i]) {
            packed_decoders[i] = pcm16;
            bound[i] = codec;
            placed = 1;
        }
    }
    rv_irq_restore(state);
    if (!placed)
        rv_log("codec: no room to bind a codec");
    return placed;
}

static void bind_pcm16(const struct codec *codec, codec_pcm16_decoder pcm16)
{
    codec_bind_checked(codec, pcm16);
}

void codec_bind(const struct codec *codec)
{
    bind_pcm16(codec, 0);
}

codec_pcm16_decoder decoder_pcm16_for(const struct codec *codec)
{
    codec_pcm16_decoder decode = 0;
    uint32_t state = rv_irq_save();
    for (int i = 0; i < CODEC_BOUND_MAX; i++) {
        if (bound[i] == codec) {
            decode = packed_decoders[i];
            break;
        }
    }
    rv_irq_restore(state);
    return decode;
}

void codec_unbind(const struct codec *codec)
{
    uint32_t state = rv_irq_save();
    for (int i = 0; i < CODEC_BOUND_MAX; i++)
        if (bound[i] == codec) {
            bound[i] = 0;
            packed_decoders[i] = 0;
        }
    rv_irq_restore(state);
    while (users)
        Scheduler_YieldOrDelay(WAIT_STEP_MS);
    stream_release(codec);
    decoder_release(codec);
}

static int claimed(const char *path)
{
    int found = 0;
    use();
    for (int i = 0; i < CODEC_BOUND_MAX && !found; i++) {
        const struct codec *codec = bound[i];
        found = codec && codec->claims(path);
    }
    done();
    return found;
}

/* The record of the track TrackLoader_OpenUpcoming is opening. */
static uint8_t *upcoming_record(void)
{
    uint8_t *loader = *(uint8_t **)(MeCCAPlayer_state + MeCCAPlayerState_track_loader);
    uint8_t *source = loader ? *(uint8_t **)(loader + TrackLoader_source) : 0;
    return source ? *(uint8_t **)(source + MediaPlaybackSource_item + MediaItem_record) : 0;
}

/* Runs the open of each codec that claims `path` until one answers for it.
 * CODEC_OPEN_APPLE also when memory runs out. */
static enum codec_open_result open_codec(const char *path, struct codec_stream **parser)
{
    struct codec_stream *stream = 0;
    enum codec_open_result result = CODEC_OPEN_APPLE;
    for (int i = 0; i < CODEC_BOUND_MAX && result == CODEC_OPEN_APPLE; i++) {
        const struct codec *codec = bound[i];
        if (!codec || !codec->claims(path))
            continue;
        if (!stream && !(stream = stream_create(path)))
            break;
        result = stream_start(stream, codec);
    }
    if (result == CODEC_OPEN_STARTED)
        *parser = stream;
    else if (stream)
        stream_free(stream);
    return result;
}

/* (factory, path, out_parser): hands over the parser the OpenStream filter
 * opened for this path. The stream's slot is already visible to the read
 * pass with no parser, so nothing here may wait. */
static uint32_t on_create(uint32_t factory, uint32_t path, uint32_t out_parser, const void *hook)
{
    /* The paths compare with interrupts on; the claim checks that the
     * handoff still holds the same parser. */
    uint32_t state = rv_irq_save();
    struct codec_stream *parser = handoff.parser;
    const char *want = handoff.path;
    rv_irq_restore(state);
    if (parser && !strcmp(want, (const char *)path)) {
        state = rv_irq_save();
        if (handoff.parser == parser) {
            handoff.parser = 0;
            stream_opening(parser);
        } else {
            parser = 0;
        }
        rv_irq_restore(state);
    } else {
        parser = 0;
    }
    if (!parser)
        return rv_hook_next(hook, factory, path, out_parser, 0, 0, 0);
    *(void **)out_parser = parser;
    return 0;
}

/* (engine, path, out_id, params): the track loader opens an upcoming track,
 * the playing one included. The codec opens here, before Apple registers the
 * stream, and the factory filter takes the parser. A refused file gets
 * Apple's unplayable flag, in RAM only, so the player's next and previous
 * pass over it. The look-ahead queues list positions in order and stops at
 * the first one that fails to open, so a refused file opens as 1 ms of
 * silence. Apple selects no flagged entry, and the tracks after it stay
 * queued for Next. The placeholder reserves one block (on_count). The
 * look-ahead passes a run of refused files and queues the playable track
 * after it. The run it passes ends at the block budget or the stream
 * slots. */
static uint32_t on_upcoming(uint32_t engine, uint32_t path, uint32_t out_id, uint32_t params,
                            const void *hook)
{
    if (!claimed((const char *)path))
        return rv_hook_next(hook, engine, path, out_id, params, 0, 0);
    uint8_t *record = upcoming_record();
    struct codec_stream *parser = 0;
    int unplayable = record && record[MediaRecord_flags_8f] & MediaRecordFlags8F_Unplayable;
    use();
    if (!unplayable && open_codec((const char *)path, &parser) == CODEC_OPEN_REFUSED) {
        if (record)
            record[MediaRecord_flags_8f] |= MediaRecordFlags8F_Unplayable;
        unplayable = 1;
    }
    if (unplayable && !(parser = record ? stream_create_silent() : 0)) {
        done();
        return MediaStreamOpen_Failed;
    }
    uint32_t state = rv_irq_save();
    handoff.path = (const char *)path;
    handoff.parser = parser;
    rv_irq_restore(state);
    uint32_t result = rv_hook_next(hook, engine, path, out_id, params, 0, 0);
    state = rv_irq_save();
    struct codec_stream *left = handoff.parser;
    handoff.parser = 0;
    handoff.path = 0;
    rv_irq_restore(state);
    /* Apple made no stream for it (no slot, or no memory), or made one and
     * dropped it with the parser (fewer than 4 free blocks). */
    if (left)
        stream_discard(left);
    else if (result != MediaStreamOpen_Failed)
        stream_opened(parser, *(const uint32_t *)out_id);
    done();
    return result;
}

/* (stream, out_blocks): Apple sizes a stream's block reservation from its
 * file. A placeholder holds 1 ms of silence and takes one block, so the
 * look-ahead's budget stays with the real files. */
static uint32_t on_count(uint32_t stream, uint32_t out_blocks, const void *hook)
{
    const void *parser = *(const void *const *)(stream + MediaStream_parser);
    if (!stream_is_placeholder(parser))
        return rv_hook_next(hook, stream, out_blocks, 0, 0, 0, 0);
    *(uint32_t *)out_blocks = 1;
    return 0;
}

/* (writer, indent): one entry per named codec, shaped like Apple's WAV
 * entry, before the AudioCodecs dict closes. */
static uint32_t on_codecs(uint32_t writer, uint32_t indent, const void *hook)
{
    void *w = (void *)writer;
    use();
    for (int i = 0; i < CODEC_BOUND_MAX; i++) {
        const struct codec *codec = bound[i];
        if (!codec || !codec->name)
            continue;
        PlistWriter_OpenDict(w, codec->name, CODEC_INDENT);
        PlistWriter_WriteBool(w, "Mono", 1, VALUE_INDENT);
        PlistWriter_WriteBool(w, "Stereo", 1, VALUE_INDENT);
        PlistWriter_WriteBool(w, "Multichannel", 0, VALUE_INDENT);
        PlistWriter_WriteInteger(w, "MaximumSampleRate", (int32_t)codec->rate_max, VALUE_INDENT);
        if (codec->bits_max)
            PlistWriter_WriteInteger(w, "MaximumBitDepth", codec->bits_max, VALUE_INDENT);
        PlistWriter_CloseDict(w, CODEC_INDENT);
    }
    done();
    return rv_hook_next(hook, writer, indent, 0, 0, 0, 0);
}

/* Apple's live parsers call the library's vtable and its decoder sits in
 * Apple's decoder slot, so the library leaves once Apple has let go of
 * both. */
static void unload(void)
{
    stream_release_all();
    decoder_release(0);
}

static const struct rv_hook hooks[] = {
    RV_HOOK_FILTER(RV_SITE_MediaStream_Open_CreateParser_call, on_create),
    RV_HOOK_FILTER(RV_SITE_TrackLoader_OpenUpcoming_OpenStream_call, on_upcoming),
    RV_HOOK_FILTER(RV_SITE_MediaStream_ReserveBlocks_CountFileBlocks_call, on_count),
    RV_HOOK_FILTER(RV_SITE_SysInfo_AudioCodecs_CloseDict_call, on_codecs),
    RV_HOOK_FILTER(RV_SITE_AudioDecoder_SelectForCodec_entry, decoder_on_select),
};

static const struct codec_service service = {.bind_pcm16 = bind_pcm16};

static const struct rv_descriptor library = {
    .size = sizeof library,
    .service = &service,
    RV_HOOKS(hooks),
    .unload = unload,
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle self)
{
    codec_self = self;
    return &library;
}
