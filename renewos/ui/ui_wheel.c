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

/* Rockbox's fourth-power curve or the gentler square, in Q4. The limit
 * applies to each physical detent, not to a batch of OSOS samples. */
static unsigned gain(unsigned velocity, unsigned scale, unsigned curve) {
    unsigned v = (velocity * scale) >> 12;
    if (v <= 16) return 1;
    unsigned square = v * v;
    unsigned steps = curve == 0 ? (square * square + 32768u) >> 16 : (square + 128u) >> 8;
    return steps > 32 ? 32 : steps;
}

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
    unsigned distance = motion * direction;
    state->pending += distance;
    state->travel += distance;
    unsigned unit = detent[prefs->value[UI_WHEEL_SENSITIVITY]];
    if (state->pending < unit) return 0;

    unsigned count = state->pending / unit;
    state->pending -= count * unit;
    /* Remainders count toward the next detent, but their travel was
     * already timed in this interval. Don't charge it to the next one. */
    unsigned travel = state->travel;
    state->travel = 0;
    uint32_t dt = now_us - state->last_step;
    state->last_step = now_us;
    unsigned curve = prefs->value[UI_WHEEL_ACCELERATION];
    state->repeating = state->stepped && dt < 250000u;
    state->stepped = 1;
    if (!state->repeating || curve == 2) {
        state->velocity = 0;
        return direction * (int)count;
    }

    /* 96 positions per turn. Limit the velocity estimate to two turns
     * per second, never the travel. At dt < 250 ms even half a turn
     * saturates the filter; bounding the product keeps it in 32 bits. */
    unsigned speed = state->velocity;
    if (dt) {
        speed = 3750000u * (travel > 48 ? 48 : travel) / dt;
        if (speed > 720) speed = 720;
    }

    /* Filter per detent, not per callback: a burst at constant speed
     * follows the same ramp as individual events. Drop back immediately
     * for a precise correction. Once stable, apply the rest in one go. */
    unsigned start = scale[prefs->value[UI_WHEEL_START]];
    unsigned steps = 0;
    if (state->velocity > speed) state->velocity = speed;
    while (count && state->velocity < speed) {
        state->velocity += (speed - state->velocity + 3) / 4;
        steps += gain(state->velocity, start, curve);
        --count;
    }
    if (count) steps += count * gain(state->velocity, start, curve);
    return direction * (int)steps;
}
