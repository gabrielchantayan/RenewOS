/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "rv_api.h"

/* UI task: zero entries stops monitoring; poll returns whether to rearm. */
void events_start(rv_extension_handle self, uint16_t entries);
int events_poll(rv_extension_handle self);

/* USB task: {count, dropped since the last drain}, then the events. The
 * caller supplies at least eight bytes. Even an empty drain renews the lease. */
uint32_t events_drain(uint32_t *reply, uint32_t capacity);
