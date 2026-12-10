/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* Reload the saved choice without changing an active connection. */
void cfw_usb_mode_load(void);
void cfw_usb_mode_set(uint8_t mode);
/* USB Debug owns its policy while enabled; its existing DiskClient_Yield hook
 * still decides whether to yield. Called only when Charge Only would win. */
void cfw_usb_mode_set_debug_override(int (*enabled)(void));
