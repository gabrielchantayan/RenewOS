/* SPDX-License-Identifier: GPL-3.0-only */

/* The freestanding toolchain has no string.h. rv_libc supplies these in the
 * extension, the C library on the host. */
#ifndef FLAC_STRING_H
#define FLAC_STRING_H
#include <stddef.h>
void *memcpy(void *to, const void *from, size_t bytes);
void *memmove(void *to, const void *from, size_t bytes);
void *memset(void *to, int value, size_t bytes);
int memcmp(const void *a, const void *b, size_t bytes);
#endif
