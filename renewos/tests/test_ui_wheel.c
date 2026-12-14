/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "ui_wheel.h"

static void detents(void)
{
    static const int units[] = {4, 2, 6};
    ui_wheel_prefs_t prefs = UI_WHEEL_DEFAULTS;
    for (unsigned sensitivity = 0; sensitivity < 3; ++sensitivity) {
        int unit = units[sensitivity];
        for (unsigned curve = 0; curve < 3; ++curve) {
            for (int n = 1; n <= 8; n *= 2) {
                ui_wheel_state_t wheel = {0};
                assert(ui_wheel_steps(&wheel, &prefs, n * unit, 0) == n);
                assert(ui_wheel_steps(&wheel, &prefs, -n * unit, 50) == -n);
            }
            /* A partial final detent crosses a packet boundary, including
             * on a repeated (but slow) multi-detent packet. */
            ui_wheel_state_t wheel = {0};
            assert(ui_wheel_steps(&wheel, &prefs, 5 * unit - 1, 0) == 4);
            assert(ui_wheel_steps(&wheel, &prefs, 1, 25000) == 1);
            assert(ui_wheel_steps(&wheel, &prefs, 3 * unit - 1, 265000) == 2);
            assert(ui_wheel_steps(&wheel, &prefs, 1, 290000) == 1);
            ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
        }
        ui_wheel_cycle(&prefs, UI_WHEEL_SENSITIVITY);
    }
}

/* Traverse the same arc at constant speed as individual detents and as
 * irregular packets. The first detent establishes the time origin. */
static int burst(const ui_wheel_prefs_t *prefs, int unit, uint32_t period)
{
    ui_wheel_state_t single = {0}, batch = {0};
    uint32_t t = UINT32_MAX - 20000u;
    assert(ui_wheel_steps(&single, prefs, unit, t) == 1);
    assert(ui_wheel_steps(&batch, prefs, unit, t) == 1);
    int total = 0;
    for (int i = 0; i < 3; ++i) {
        int steps = 0;
        for (int j = 1; j <= 4; ++j)
            steps += ui_wheel_steps(&single, prefs, unit, t + j * unit * period);
        int grouped = ui_wheel_steps(&batch, prefs, 3 * unit + 1, t + (3 * unit + 1) * period);
        t += 4 * unit * period;
        grouped += ui_wheel_steps(&batch, prefs, unit - 1, t);
        assert(grouped == steps && grouped >= 4);
        total += grouped;
    }
    return total;
}

static void acceleration(void)
{
    ui_wheel_prefs_t prefs = UI_WHEEL_DEFAULTS;
    int fast = burst(&prefs, 4, 5000);
    int medium = burst(&prefs, 4, 9000);
    assert(fast > medium && medium > 12);
    ui_wheel_cycle(&prefs, UI_WHEEL_START);
    assert(burst(&prefs, 4, 9000) < medium);
    ui_wheel_cycle(&prefs, UI_WHEEL_START);
    assert(burst(&prefs, 4, 9000) > medium);
    ui_wheel_cycle(&prefs, UI_WHEEL_START);
    ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
    int gentle = burst(&prefs, 4, 5000);
    assert(gentle > 12 && gentle < fast);
    ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
    assert(burst(&prefs, 4, 5000) == 12);
    ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
    ui_wheel_cycle(&prefs, UI_WHEEL_SENSITIVITY);
    assert(burst(&prefs, 2, 5000) > 12);
    ui_wheel_cycle(&prefs, UI_WHEEL_SENSITIVITY);
    assert(burst(&prefs, 6, 5000) > 12);
}

static void corrections(void)
{
    ui_wheel_state_t wheel = {0};
    ui_wheel_prefs_t prefs = UI_WHEEL_DEFAULTS;
    assert(ui_wheel_steps(&wheel, &prefs, 4, 0) == 1);
    assert(ui_wheel_steps(&wheel, &prefs, 16, 0) == 4);
    assert(ui_wheel_steps(&wheel, &prefs, 19, 80000) > 4);
    /* Only one new position, not the three already timed above. */
    assert(ui_wheel_steps(&wheel, &prefs, 1, 95000) == 1);
    assert(ui_wheel_steps(&wheel, &prefs, 35, 195000) > 8);
    assert(ui_wheel_steps(&wheel, &prefs, -1, 195100) == 0);
    assert(ui_wheel_steps(&wheel, &prefs, -7, 195200) == -2);
    assert(ui_wheel_steps(&wheel, &prefs, -35, 295200) < -8);
    assert(ui_wheel_steps(&wheel, &prefs, -5, 545200) == -1);
    assert(ui_wheel_steps(&wheel, &prefs, 16, 545300) == 4);

    /* A large OSOS batch must not be clipped to the per-detent gain. */
    assert(ui_wheel_steps(&wheel, &prefs, INT16_MIN, 600000) == -8192);
    assert(ui_wheel_steps(&wheel, &prefs, INT16_MIN, 600100) < -8192);
}

int main(void)
{
    detents();
    acceleration();
    corrections();
    puts("Click wheel burst tests passed");
    return 0;
}
