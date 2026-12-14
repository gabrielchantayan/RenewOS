/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stddef.h>

#define OPUS_BUILD
#define FIXED_POINT
#define DISABLE_FLOAT_API
#define HAVE_LRINTF 0
#define NORM_ALIASING_HACK
#define ICONST_ATTR
#define IBSS_ATTR
#define MEM_ALIGN_ATTR __attribute__((aligned(8)))

/* One live decoder. Keep the CELT/SILK work arrays off Apple's task stack. */
#define NONTHREADSAFE_PSEUDOSTACK
#define OVERRIDE_OPUS_ALLOC
#define OVERRIDE_OPUS_FREE
void *opus_alloc(size_t bytes);
void opus_free(void *ptr);
