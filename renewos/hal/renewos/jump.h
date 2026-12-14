/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdint.h>

/* The native LONG_PRESS notification can replace RELEASE. A held direction
 * therefore lives until the physical button clears, not until LONG_PRESS. */
struct jump_hold {
    int dir;
    uint32_t bit, since_us, delay_us;
};

void jump_start(struct jump_hold *hold, int dir, uint32_t physical_bit, uint32_t now_us);
void jump_cancel(struct jump_hold *hold);
/* At most one jump per tick, even after a delayed frame; zero if not due. */
int jump_tick(struct jump_hold *hold, uint32_t physical_mask, uint32_t now_us);
