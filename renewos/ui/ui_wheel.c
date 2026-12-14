/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui_wheel.h"

static const struct {
    const char *label;
    const char *choices[4];
    unsigned count;
} rows[UI_WHEEL_ROWS] = {
    [UI_WHEEL_SENSITIVITY] = {"Sensitivity", {"Normal", "Sensitive", "Precise"}, 3},
    [UI_WHEEL_ACCELERATION] = {"Acceleration", {"Rockbox", "Gentle", "Off"}, 3},
    [UI_WHEEL_START] = {"Accel Start", {"270°/s", "360°/s", "180°/s"}, 3},
    [UI_WHEEL_WRAP] = {"List Wraparound", {"Off", "On"}, 2},
    [UI_WHEEL_PAGING] = {"Scroll by Page", {"Off", "On"}, 2},
    [UI_WHEEL_RESET] = {"Reset Click Wheel", {0}, 0}
};

int ui_wheel_valid(const ui_wheel_prefs_t *prefs) {
    if (prefs->version != UI_WHEEL_DEFAULTS.version) return 0;
    for (unsigned i = 0; i < UI_WHEEL_RESET; ++i)
        if (prefs->value[i] >= rows[i].count) return 0;
    return 1;
}

const char *ui_wheel_label(unsigned row) {
    return rows[row].label;
}

const char *ui_wheel_value(const ui_wheel_prefs_t *prefs, unsigned row) {
    return row == UI_WHEEL_RESET ? "" : rows[row].choices[prefs->value[row]];
}

void ui_wheel_cycle(ui_wheel_prefs_t *prefs, unsigned row) {
    if (row == UI_WHEEL_RESET) *prefs = UI_WHEEL_DEFAULTS;
    else if (++prefs->value[row] == rows[row].count) prefs->value[row] = 0;
}

/* Rockbox's iPod clickwheel driver filters degrees/second at each detent;
 * button.c applies a fixed-point power curve. OSOS already unwraps position
 * and batches samples, so never apply its accelerated step count here. */
int ui_wheel_steps(ui_wheel_state_t *state, const ui_wheel_prefs_t *prefs,
                   int16_t motion, uint32_t now_us) {
    static const uint8_t detent[] = {4, 2, 6};
    static const uint16_t scale[] = {65536 / 270, 65536 / 360, 65536 / 180};
    if (!motion) return 0;
    int direction = motion > 0 ? 1 : -1;
    if (direction != state->direction || now_us - state->last_sample >= 250000u) {
        *state = (ui_wheel_state_t){.direction = direction, .last_step = now_us};
    }
    state->last_sample = now_us;
    state->pending += motion * direction;
    unsigned unit = detent[prefs->value[UI_WHEEL_SENSITIVITY]];
    if ((unsigned)state->pending < unit) return 0;

    unsigned distance = state->pending;
    state->pending = 0;
    uint32_t dt = now_us - state->last_step;
    state->last_step = now_us;
    unsigned curve = prefs->value[UI_WHEEL_ACCELERATION];
    state->repeating = state->stepped && dt < 250000u;
    state->stepped = 1;
    if (curve == 2) {
        /* OSOS coalesces samples. Account for complete detents and carry
         * the remainder until the gesture ends or changes direction. */
        state->pending = distance % unit;
        state->velocity = 0;
        return direction * (int)(distance / unit);
    }
    if (!state->repeating) {
        state->velocity = 0;
        return direction;
    }
    if (dt) {
        /* At 96 positions per turn each sample spans at most 48 positions.
         * Cap bursts so coalesced events can't poison the filter. */
        unsigned speed = 3750000u * (distance > 48 ? 48 : distance) / dt;
        state->velocity = (15u * state->velocity + (speed > 4096 ? 4096 : speed)) / 16u;
    }
    unsigned v = (state->velocity * scale[prefs->value[UI_WHEEL_START]]) >> 12;
    if (v <= 16) return direction;
    if (v >= 96) return direction * 32;
    unsigned square = v * v;
    unsigned steps = curve == 0 ? (square * square + 32768u) >> 16 : (square + 128u) >> 8;
    return direction * (int)(steps > 32 ? 32 : steps);
}
