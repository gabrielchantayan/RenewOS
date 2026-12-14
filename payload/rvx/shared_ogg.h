/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* Wire format shared by the volume-0 tag reader and the Ogg framer. */
enum {
    SHARED_OGG_COMMENT_MAX = 16 * 1024 * 1024,
    SHARED_OGG_SETUP_MAX = 65536,
    SHARED_OGG_HEADER_PAGES = 1024,
};

struct shared_ogg_page {
    uint64_t granule;
    uint32_t serial, sequence, bytes;
    uint8_t flags, segments;
};

struct shared_ogg_info {
    uint32_t rate;
    uint16_t preskip;
    uint8_t opus, channels;
};

static inline uint32_t shared_ogg_le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* 0 needs more header bytes; -1 malformed; 1 includes the whole segment
 * table. The payload need not be resident. bytes includes the header. */
static inline int shared_ogg_page(const uint8_t *data, uint32_t len, struct shared_ogg_page *out)
{
    if (len < 27)
        return 0;
    if (shared_ogg_le32(data) != 0x5367674fu || data[4] || (data[5] & ~7u))
        return -1;
    uint32_t bytes = 27u + data[26];
    if (len < bytes)
        return 0;
    for (unsigned i = 0; i < data[26]; i++)
        bytes += data[27 + i];
    out->granule = shared_ogg_le32(data + 6) | (uint64_t)shared_ogg_le32(data + 10) << 32;
    out->serial = shared_ogg_le32(data + 14);
    out->sequence = shared_ogg_le32(data + 18);
    out->bytes = bytes;
    out->flags = data[5];
    out->segments = data[26];
    return 1;
}

/* The first packet must fit on its own BOS page for both mappings. */
static inline int shared_ogg_identify(const uint8_t *packet, uint32_t len, struct shared_ogg_info *out)
{
    if (len == 19 && shared_ogg_le32(packet) == 0x7375704fu && /* OpusHead */
        shared_ogg_le32(packet + 4) == 0x64616548u && packet[8] == 1 && !packet[18]) {
        out->opus = 1;
        out->channels = packet[9];
        out->rate = 48000;
        out->preskip = packet[10] | packet[11] << 8;
    } else if (len == 30 && shared_ogg_le32(packet) == 0x726f7601u && /* \1vorbis */
               shared_ogg_le32(packet + 3) == 0x73696272u && !shared_ogg_le32(packet + 7) &&
               (packet[28] & 15) >= 6 && (packet[28] & 15) <= (packet[28] >> 4) &&
               (packet[28] >> 4) <= 12 && (packet[29] & 1)) {
        out->opus = 0;
        out->channels = packet[11];
        out->rate = shared_ogg_le32(packet + 12);
        out->preskip = 0;
    } else {
        return 0;
    }
    return out->channels >= 1 && out->channels <= 2 && out->rate >= 8000 && out->rate <= 48000;
}
