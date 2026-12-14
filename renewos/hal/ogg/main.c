/* SPDX-License-Identifier: GPL-3.0-only */
#include "ogg_audio.h"
#include "rv_libc.h"
#include "shared_track.h"

rv_extension_handle ogg_self;

/* Container suffixes are interchangeable. The BOS packet chooses the decoder. */
static int claims(const char *path)
{
    uint32_t n = strlen(path), dot = n;
    while (dot && path[dot - 1] != '.')
        dot--;
    if (!dot)
        return 0;
    int type = shared_audio_type(path + dot, n - dot, SHARED_ALLOW_OGG);
    return type == SHARED_OPUS || type == SHARED_VORBIS;
}

static struct codec opus = {.name = "Opus", .rate_max = 48000, .claims = claims};
static struct codec vorbis = {.name = "Vorbis", .rate_max = 48000, .claims = claims};

static void unload(void)
{
    codec_unbind(&vorbis);
    codec_unbind(&opus);
}

static const struct rv_descriptor extension = {.size = sizeof extension, .unload = unload};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    ogg_self = handle;
    opus.framer = opus_framer;
    opus.decoder = opus_decoder;
    vorbis.framer = vorbis_framer;
    vorbis.decoder = vorbis_decoder;
    if (!codec_bind_checked(&opus, opus_pcm16))
        return NULL;
    if (!codec_bind_checked(&vorbis, NULL)) {
        codec_unbind(&opus);
        return NULL;
    }
    return &extension;
}
