/* SPDX-License-Identifier: GPL-3.0-only */

/* What the Rockbox FLAC decoder takes from Rockbox's codec headers, for a
 * build outside Rockbox. Its platform.h, codecs.h and config.h include this
 * file. No IRAM: the decoder runs from the extension's image. */

#ifndef FLAC_CODECLIB_H
#define FLAC_CODECLIB_H

#if defined(__arm__)
#define CPU_ARM 1
#define CPU_ARM_CLASSIC 1
#define ARCH_ARM 1
#define ARM_ARCH 5
#endif

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

#define ICODE_ATTR
#define ICONST_ATTR
#define IBSS_ATTR
#define NO_INLINE __attribute__((noinline))
#define UNUSED_ATTR __attribute__((unused))

static inline uint16_t swap16(uint16_t value)
{
    return (uint16_t)(value << 8 | value >> 8);
}

static inline uint32_t swap32(uint32_t value)
{
    return __builtin_bswap32(value);
}

/* floor(log2(v)), and 0 for 0. */
static inline int av_log2(unsigned int v)
{
    return v ? 31 - __builtin_clz(v) : 0;
}
#endif

#endif
