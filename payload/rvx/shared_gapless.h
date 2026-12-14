/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "shared_track.h"
#include "../../rvx-sdk/rv_libc.h"

/* Xing's count excludes its own header frame. Skip only the optional fields
 * that are present, not a fixed 120 bytes. A missing or unfamiliar extension
 * leaves native playback and the scanner's original duration alone. */
static inline void shared_mp3_gapless(const uint8_t *frame, unsigned bytes, unsigned side,
                                      unsigned samples, uint32_t frames, struct shared_track *t)
{
    if (side > bytes || bytes - side < 12 || !frames)
        return;
    const uint8_t *xing = frame + side;
    unsigned flags = xing[7];
    if ((memcmp(xing, "Xing", 4) && memcmp(xing, "Info", 4)) ||
        xing[4] || xing[5] || xing[6] || !(flags & 1) || flags > 15)
        return;
    unsigned header = 12 + ((flags & 2) ? 4 : 0) + ((flags & 4) ? 100 : 0) +
                      ((flags & 8) ? 4 : 0);
    if (bytes - side < header + 24)
        return;
    const uint8_t *lame = xing + header;
    if ((memcmp(lame, "LAME", 4) && memcmp(lame, "Lavc", 4) && memcmp(lame, "Lavf", 4)) ||
        (lame[9] >> 4) > 1)
        return;
    unsigned pre = (unsigned)lame[21] << 4 | lame[22] >> 4;
    unsigned post = (unsigned)(lame[22] & 15) << 8 | lame[23];
    uint64_t total = (uint64_t)frames * samples;
    /* OSOS 2.0.5: 22006954 accepts a nonzero sample count that fits in a
     * word with postgap added. 220067c8 moves the MP3 decoder's 529 samples
     * from postgap to pregap itself. Supply the full encoder padding. */
    if (pre == 4095 || post == 4095 || post < 529 || total <= pre + post || total > UINT32_MAX)
        return;
    t->pregap = pre;
    t->postgap = post;
    t->sample_count = total - pre - post;
}

/* Only for unedited AAC with a sample clock equal to mdhd's time scale.
 * Apple's parser already discards packets outside an edit (081bc0e8);
 * never apply an iTunSMPB trim a second time. The four leading fields are
 * reserved, encoder delay, end padding and the original 64-bit length. */
static inline void shared_aac_gapless(const uint8_t *smpb, unsigned n, uint64_t media_samples,
                                      struct shared_track *t)
{
    if (!media_samples || media_samples > UINT32_MAX || (media_samples % 1024))
        return;
    uint32_t fields[4] = {0};
    unsigned pos = 0;
    for (unsigned i = 0; i < 4; ++i) {
        while (pos < n && smpb[pos] == ' ')
            ++pos;
        unsigned digits = i == 3 ? 16 : 8;
        if (digits > n - pos)
            return;
        while (digits--) {
            unsigned c = shared_ascii_lower(smpb[pos++]);
            if (c >= '0' && c <= '9')
                c -= '0';
            else if (c >= 'a' && c <= 'f')
                c -= 'a' - 10;
            else
                return;
            if (fields[i] > UINT32_MAX / 16)
                return;
            fields[i] = fields[i] * 16 + c;
        }
        if (pos < n && smpb[pos] != ' ' && !(i == 3 && !smpb[pos]))
            return;
    }
    if (fields[0] || fields[1] > UINT16_MAX || fields[2] > UINT16_MAX || !fields[3] ||
        (uint64_t)fields[3] + fields[1] + fields[2] != media_samples)
        return;
    t->pregap = fields[1];
    t->postgap = fields[2];
    t->sample_count = fields[3];
}
