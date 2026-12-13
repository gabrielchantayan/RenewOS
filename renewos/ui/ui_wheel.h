/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef RENEWOS_UI_WHEEL_H
#define RENEWOS_UI_WHEEL_H

#include <stdint.h>

/* Stored in this order. Defaults are the first choice of each row. */
enum ui_wheel_row {
    UI_WHEEL_SENSITIVITY, UI_WHEEL_ACCELERATION, UI_WHEEL_START,
    UI_WHEEL_WRAP, UI_WHEEL_PAGING, UI_WHEEL_RESET, UI_WHEEL_ROWS
};

typedef struct {
    uint8_t version;
    uint8_t value[UI_WHEEL_RESET];
} ui_wheel_prefs_t;

#define UI_WHEEL_DEFAULTS ((ui_wheel_prefs_t){.version = 1})

typedef struct {
    uint32_t last_step, last_sample;
    unsigned velocity;
    int pending, direction;
    int stepped, repeating;
} ui_wheel_state_t;

int ui_wheel_valid(const ui_wheel_prefs_t *prefs);
const char *ui_wheel_label(unsigned row);
const char *ui_wheel_value(const ui_wheel_prefs_t *prefs, unsigned row);
void ui_wheel_cycle(ui_wheel_prefs_t *prefs, unsigned row);
int ui_wheel_steps(ui_wheel_state_t *state, const ui_wheel_prefs_t *prefs,
                   int16_t motion, uint32_t now_us);

#endif
