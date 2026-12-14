/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

/* Tremor needs the fixed-point transforms but not the Rockbox player API. */
#define __CODECLIB_H__
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lib/mdct.h"

#define ICODE_ATTR
#define ICONST_ATTR
#define IBSS_ATTR
#define ROCKBOX_LITTLE_ENDIAN
#define letoh32(x) (x)
#define LIKELY(x) __builtin_expect((x), 1)
#define UNLIKELY(x) __builtin_expect((x), 0)
#define CODEC_SIZE (512 * 1024)

/* Both of Tremor's setup sorts are arrays of pointers. */
void ogg_sort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *));
#define qsort ogg_sort
