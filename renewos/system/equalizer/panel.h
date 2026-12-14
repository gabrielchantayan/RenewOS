/* SPDX-License-Identifier: GPL-3.0-only */
/* The canvas owns rendering. Use the same choices, live publisher and settings
 * record as the Classic editor; read back what the engine accepted. */
#include "rv_equalizer.h"
#include "rv_libc.h"
#include "shared.h"

static const char *panel_value(const uint8_t *choices, int band, int parameter)
{
    static const rv_text_id types[] = {RV_TEXT_STOCK(off), RV_TEXT(type, peaking),
                                       RV_TEXT(type, low_shelf), RV_TEXT(type, high_shelf)};
    static char text[24];
    unsigned int choice = choices[eq_slot(band, parameter)];
    switch (parameter) {
    case EQ_TYPE:
        return rv_text(self, types[choice]);
    case EQ_PRECUT:
        if (choice == EQ_PRECUT_AUTO) return rv_text(self, RV_TEXT_STOCK(auto));
        rv_format_tenths(text, sizeof text, eq_precut_tenths(choice), 0, " dB");
        break;
    case EQ_GAIN:
        rv_format_tenths(text, sizeof text, eq_gain_tenths(choice), 1, " dB");
        break;
    case EQ_FREQUENCY:
        rv_format_hz(text, sizeof text, eq_frequencies[choice]);
        break;
    case EQ_Q:
        rv_format_tenths(text, sizeof text, eq_q_tenths(choice), 0, "");
        break;
    }
    return text;
}

/* Profiles use the same setting as Classic. Only Select switches profiles;
 * backing out while browsing the names leaves playback unchanged. */
static int edit_panel(const struct eq_link *eq, struct rv_panel *p, int event, int arg)
{
    static const char *const bands[] = {"Band 1", "Band 2", "Band 3", "Band 4", "Band 5"};
    static const rv_text_id labels[] = {
        RV_TEXT(type, label), RV_TEXT(gain), RV_TEXT(frequency), RV_TEXT(q),
    };
    static const uint8_t parameters[] = {EQ_TYPE, EQ_GAIN, EQ_FREQUENCY, EQ_Q};
    enum { OVERVIEW = -1, PROFILES = -2, PROFILE_ROW = EQ_BANDS + 1 };
    static int band, original;
    if (event == RV_PANEL_OPEN) {
        band = OVERVIEW;
        p->selected = 0;
        p->flags = 0;
    } else if (band == PROFILES) {
        if (event == RV_PANEL_ROW) {
            p->label = rv_text(self, profile_labels[arg]);
            p->value = (unsigned)arg == profile ? rv_text(self, RV_TEXT(active)) : NULL;
        } else if (event == RV_PANEL_SELECT || event == RV_PANEL_BACK) {
            if (event == RV_PANEL_SELECT)
                rv_setting_set_int(self, KEY_PROFILE, p->selected);
            band = OVERVIEW;
            p->selected = PROFILE_ROW;
        }
    } else if (event == RV_PANEL_ROW) {
        if (band >= 0) {
            p->label = rv_text(self, labels[arg]);
            p->value = panel_value(eq->values, band, parameters[arg]);
        } else if (arg == PROFILE_ROW) {
            p->label = rv_text(self, RV_TEXT(profile));
            p->value = rv_text(self, profile_labels[profile]);
        } else if (arg == EQ_BANDS) {
            p->label = rv_text(self, RV_TEXT_STOCK(precut));
            p->value = panel_value(eq->values, 0, EQ_PRECUT);
        } else {
            p->label = bands[arg];
            if (eq->values[eq_slot(arg, EQ_TYPE)] == EQ_OFF) {
                p->value = rv_text(self, RV_TEXT_STOCK(off));
            } else {
                static char summary[28];
                unsigned int n = rv_format_hz(summary, sizeof summary,
                    eq_frequencies[eq->values[eq_slot(arg, EQ_FREQUENCY)]]);
                int gain = eq_gain_tenths(eq->values[eq_slot(arg, EQ_GAIN)]);
                summary[n++] = ' ';
                rv_format_tenths(summary + n, sizeof summary - n, gain, 1, " dB");
                p->value = summary;
            }
        }
        return RV_PANEL_OK;
    } else if (event == RV_PANEL_BACK && !(p->flags & RV_PANEL_ADJUST)) {
        if (band < 0) return RV_PANEL_CLOSE;
        p->selected = band;
        band = OVERVIEW;
    } else if (band == OVERVIEW && p->selected == PROFILE_ROW) {
        if (event == RV_PANEL_SELECT) {
            band = PROFILES;
            p->selected = profile;
        }
    } else if (band == OVERVIEW && p->selected < EQ_BANDS) {
        if (event == RV_PANEL_SELECT) {
            band = p->selected;
            p->selected = 0;
        } else if (event == RV_PANEL_HOLD) {
            unsigned int first = eq_slot(p->selected, EQ_TYPE);
            uint8_t trial[EQ_VALUES];
            if (memcmp(eq->values + first, eq->defaults + first, EQ_PARAMETERS - 1)) {
                memcpy(trial, eq->values, sizeof trial);
                memcpy(trial + first, eq->defaults + first, EQ_PARAMETERS - 1);
                eq->set(trial);
                eq->save();
            }
        }
    } else {
        int field = band < 0 ? EQ_PRECUT : parameters[p->selected];
        unsigned int slot = eq_slot(band < 0 ? 0 : band, field);
        int max = eq_choices[field] - 1;
        int value = eq->values[slot];
        if (event == RV_PANEL_HOLD) {
            if (value != eq->defaults[slot]) {
                eq->change(slot, eq->defaults[slot]);
                if (!(p->flags & RV_PANEL_ADJUST)) eq->save();
            }
        } else if (p->flags & RV_PANEL_ADJUST) {
            if (event == RV_PANEL_WHEEL) {
                int choice = rv_clamp(value + arg, 0, max);
                if (choice != value) eq->change(slot, choice);
            } else if (event == RV_PANEL_DISPOSE || event == RV_PANEL_SELECT ||
                       event == RV_PANEL_BACK) {
                if (value != original) {
                    if (event == RV_PANEL_DISPOSE) eq->change(slot, original);
                    else eq->save();
                }
                p->flags = 0;
            }
        } else if (event == RV_PANEL_SELECT) {
            original = value;
            p->flags = RV_PANEL_ADJUST;
        }
        if (p->flags & RV_PANEL_ADJUST) p->meter = eq->values[slot] * 100 / max;
    }
    if (!(p->flags & RV_PANEL_ADJUST)) p->meter = -1;
    p->count = band == OVERVIEW ? PROFILE_ROW + 1 :
        band == PROFILES ? (int)RV_COUNT(profile_labels) :
        eq->values[eq_slot(band, EQ_TYPE)] == EQ_OFF ? 1 : EQ_PARAMETERS - 1;
    return RV_PANEL_OK;
}
