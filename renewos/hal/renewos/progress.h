/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdint.h>

/* UI task, global album-order track IDs. A higher serial is more recent;
 * zero means no progress. Completed items replay from the beginning. */
struct spoken_progress {
    unsigned serial, seconds;
    int played;
};
struct spoken_progress progress_get(unsigned id);

/* After an accepted start, request automatic resume (UINT32_MAX) or an
 * explicit position, including the beginning of chapter one (0). */
void progress_start(unsigned id, uint32_t ms);
