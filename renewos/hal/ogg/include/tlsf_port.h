/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "rv_api.h"

/* TLSF's freestanding fatal path belongs to this decode, not the player. */
_Noreturn void ogg_fail(void);
#define write(fd, message, size) rv_log(message)
#define abort ogg_fail
