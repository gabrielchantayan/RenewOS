/* SPDX-License-Identifier: GPL-3.0-only */

#ifndef CODEC_HALVE_H
#define CODEC_HALVE_H
#include <stdint.h>

enum {
    HALVE_PAIRS = 16,                  /* nonzero taps on each side of the centre */
    HALVE_REACH = 2 * HALVE_PAIRS - 1, /* inputs on each side of the centre */
    HALVE_SPAN = 2 * HALVE_REACH,      /* inputs one output needs besides its centre */
};

/* `count` outputs; output k is the filter centred on in[2k + HALVE_REACH], so
 * the inputs run to in[2 * count + HALVE_SPAN - 2]. Inputs of up to 30 bits. */
void halve_block(const int32_t *in, int32_t *out, uint32_t count, int prefilter);

#endif
