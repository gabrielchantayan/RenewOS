/* SPDX-License-Identifier: GPL-3.0-only */

/* The handle every file of the module passes to the core. */

#ifndef LIBRARY_SORTING_SHARED_H
#define LIBRARY_SORTING_SHARED_H
#include "osos-2.0.5.h"
#include "rv_api.h"
#include <stdint.h>

extern rv_extension_handle self;

/* A hook argument as the pointer it carries. */
static inline void *ptr(uint32_t word)
{
    return (void *)(uintptr_t)word;
}

/* The browsers BrowserRegistry holds. */
#define REGISTRY_SLOTS 4

/* A browser's BrowserRegistry slot, REGISTRY_SLOTS for one outside it. */
static inline unsigned registry_slot(void *browser)
{
    unsigned slot = RV_FIELD(browser, MediaBrowser_registry_slot, uint8_t);
    return slot < REGISTRY_SLOTS ? slot : REGISTRY_SLOTS;
}

#endif
