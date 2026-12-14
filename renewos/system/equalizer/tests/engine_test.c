/* SPDX-License-Identifier: GPL-3.0-only */

/* The engine on the host, against a double-precision cascade: Apple's loader,
 * reset and process are stubs, and the ThreeBandEQ is a byte array. Includes
 * engine.c for its state. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../engine.c"
#pragma weak reprise_legacy_preference
#include "../main.c"
#include "../presets.c"

/* Native EQ tables, settings and lifecycle boundary. A partial load must
 * never request either singleton, even with Custom saved. */
const uint8_t EQ_Presets[EQ_PresetCount * EQPreset_bytes] = {0};
const uint32_t EQ_PresetIds[EQ_PresetCount] = {0};
static uint8_t stored[KEY_OVER_EAR + 1][EQ_VALUES], sizes[KEY_OVER_EAR + 1];
static int player, model, player_calls, model_calls, preference_calls;
static unsigned native_choice = EQ_CUSTOM_SETTINGS_ID;

uint32_t reprise_legacy_preference(uint32_t key, void *out, uint32_t capacity)
{
    /* A saved Default profile always takes precedence over legacy data. */
    (void)key;
    (void)out;
    (void)capacity;
    abort();
}

void *MediaPlayer_GetInstance(void)
{
    player_calls++;
    return &player;
}

void *SettingsModel_GetInstance(void)
{
    model_calls++;
    return &model;
}

void *PreferencesService_Get(void)
{
    preference_calls++;
    return NULL;
}

void SettingsModel_SelectEQMenuIndex(void *p, uint32_t index)
{
    assert(p == &model && !index);
    native_choice = 0;
}

uint8_t MediaPlayer_GetEQSettingsId(void *p)
{
    assert(p == &player);
    return native_choice;
}

uint16_t MediaItem_GetEQSettingsId(struct MediaItem *item)
{
    (void)item;
    abort();
}

uint32_t rv_resource_string(rv_extension_handle ext, const char *name)
{
    assert(ext == self && !strcmp(name, "Custom"));
    return 42;
}

uint32_t rv_setting_read(rv_extension_handle ext, uint16_t key, void *out, uint32_t cap)
{
    assert(ext == self && key <= KEY_OVER_EAR && sizes[key] <= cap);
    memcpy(out, stored[key], sizes[key]);
    return sizes[key];
}

int rv_setting_write(rv_extension_handle ext, uint16_t key, uint8_t type,
                     const void *data, uint32_t bytes)
{
    assert(ext == self && key <= KEY_OVER_EAR);
    assert(bytes == (type == RV_SETTING_TYPE_BLOB ? EQ_VALUES : sizeof(int32_t)));
    memcpy(stored[key], data, bytes);
    sizes[key] = bytes;
    setting_changed(key);
    return RV_OK;
}

int32_t rv_setting_get_int(rv_extension_handle ext, uint16_t key)
{
    int32_t value = 0;
    rv_setting_read(ext, key, &value, sizeof value);
    return value;
}

int rv_setting_set_int(rv_extension_handle ext, uint16_t key, int32_t value)
{
    return rv_setting_write(ext, key, RV_SETTING_TYPE_INT, &value, sizeof value);
}

int rv_ui_push(rv_extension_handle ext, const char *screen, void *arg)
{
    (void)ext;
    (void)screen;
    (void)arg;
    abort();
}

uint32_t rv_hook_next(const void *next_hook, uint32_t a, uint32_t b, uint32_t c,
                      uint32_t d, uint32_t e, uint32_t f)
{
    (void)next_hook;
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    (void)e;
    (void)f;
    abort();
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum { BASS_PRESET = 8, FRAMES = 2048, D = DSP_LIMITER_FRAMES };

static uint8_t record[ThreeBandEQ_bytes + 16]; /* the last 16 bytes a guard */
static unsigned int loads, resets, passes, irq_depth;

uint32_t rv_irq_save(void)
{
    assert(!irq_depth++);
    return 0x13;
}

void rv_irq_restore(uint32_t state)
{
    assert(state == 0x13 && irq_depth-- == 1);
}

static uint8_t *stage(void *eq, unsigned int i)
{
    return (uint8_t *)eq + ThreeBandEQ_stages + i * EQStage_bytes;
}

/* Apple's loader: three identity stages, bypassed but for the Bass preset's
 * second, a +6 dB low shelf at 1 kHz; enabled for a preset at 44.1 or 48 kHz. */
void EQ_LoadPresetCoefficients(struct ThreeBandEQ *eq)
{
    uint32_t preset = RV_FIELD(eq, ThreeBandEQ_preset, uint32_t);
    uint32_t rate = RV_FIELD(eq, ThreeBandEQ_sample_rate, uint32_t);
    assert(preset != EQ_CUSTOM_PRESET);
    loads++;
    for (unsigned int i = 0; i < NATIVE_STAGES; i++) {
        int32_t shelf[5] = {UNITY, 0, 0, 0, 0};
        int bass = i == 1 && preset == BASS_PRESET && supported(rate);
        if (bass)
            assert(dsp_biquad(shelf, EQ_LOW_SHELF, 1000, 7, 60, 0, rate));
        RV_FIELD(stage(eq, i), EQStage_b0, int32_t) = shelf[0];
        RV_FIELD(stage(eq, i), EQStage_b1, int32_t) = shelf[1];
        RV_FIELD(stage(eq, i), EQStage_b2, int32_t) = shelf[2];
        RV_FIELD(stage(eq, i), EQStage_a1, int32_t) = shelf[3];
        RV_FIELD(stage(eq, i), EQStage_a2, int32_t) = shelf[4];
        RV_FIELD(stage(eq, i), EQStage_bypass, uint8_t) = !bass;
    }
    RV_FIELD(eq, ThreeBandEQ_enabled, uint8_t) = preset && supported(rate);
}

void EQ_ResetAllBiquadStates(struct ThreeBandEQ *eq)
{
    (void)eq;
    resets++;
}

void EQ_ProcessThreeBiquadsInPlace(struct ThreeBandEQ *eq, int16_t *input,
                                   uint32_t frames, int16_t **output,
                                   uint32_t *output_frames)
{
    (void)eq;
    passes++;
    *output = input;
    *output_frames = frames;
}

static void process(int16_t *samples, unsigned int frames)
{
    int16_t *output = NULL;
    uint32_t count = 0;
    eq_process((struct ThreeBandEQ *)record, samples, frames, &output, NULL, &count);
    assert(output == samples && count == frames);
}

static void load(uint32_t preset, uint32_t rate)
{
    RV_FIELD(record, ThreeBandEQ_preset, uint32_t) = preset;
    RV_FIELD(record, ThreeBandEQ_sample_rate, uint32_t) = rate;
    eq_load((struct ThreeBandEQ *)record, NULL);
}

static void noise(int16_t *samples, unsigned int frames)
{
    for (unsigned int i = 0; i < frames; i++) {
        samples[i * 2] = (int16_t)((int)(i * 71 % 2000) - 1000);
        samples[i * 2 + 1] = (int16_t)((int)(i * 173 % 4000) - 2000);
    }
}

static void sine(int16_t *samples, unsigned int frames, double hz, double amplitude)
{
    for (unsigned int i = 0; i < frames; i++)
        samples[i * 2] = samples[i * 2 + 1] =
            (int16_t)lrint(amplitude * sin(2 * M_PI * hz * i / 44100));
}

/* A double-precision cascade from rest; returns the largest magnitude before
 * saturation. */
static double reference(const int32_t (*k)[5], unsigned int stages, const int16_t *in,
                        int16_t *out, unsigned int frames)
{
    double peak = 0;
    for (unsigned int c = 0; c < 2; c++) {
        double h[EQ_BANDS][4] = {{0}};
        for (unsigned int i = 0; i < frames; i++) {
            double x = in[i * 2 + c];
            for (unsigned int s = 0; s < stages; s++) {
                double y = (k[s][0] * x + k[s][1] * h[s][0] + k[s][2] * h[s][1] -
                            k[s][3] * h[s][2] - k[s][4] * h[s][3]) /
                           16777216.0;
                h[s][1] = h[s][0];
                h[s][0] = x;
                h[s][3] = h[s][2];
                h[s][2] = y;
                x = y;
            }
            peak = fmax(peak, fabs(x));
            long rounded = lrint(x);
            out[i * 2 + c] = (int16_t)(rounded > 32767    ? 32767
                                       : rounded < -32768 ? -32768
                                                          : rounded);
        }
    }
    return peak;
}

/* The double cascade from rest on the left channel, unsaturated into both;
 * returns the largest magnitude. */
static double reference_wide(const int32_t (*k)[5], const int16_t *in, double *out,
                             unsigned int frames)
{
    double peak = 0, h[EQ_BANDS][4] = {{0}};
    for (unsigned int i = 0; i < frames; i++) {
        double x = in[i * 2];
        for (unsigned int s = 0; s < EQ_BANDS; s++) {
            double y = (k[s][0] * x + k[s][1] * h[s][0] + k[s][2] * h[s][1] -
                        k[s][3] * h[s][2] - k[s][4] * h[s][3]) /
                       16777216.0;
            h[s][1] = h[s][0];
            h[s][0] = x;
            h[s][3] = h[s][2];
            h[s][2] = y;
            x = y;
        }
        out[i * 2] = out[i * 2 + 1] = x;
        peak = fmax(peak, fabs(x));
    }
    return peak;
}

/* The output plays D frames late: frame i of `a` against frame i - D of `b`. */
static int max_difference(const int16_t *a, const int16_t *b, unsigned int frames)
{
    a += D * 2;
    frames -= D;
    int worst = 0;
    for (unsigned int i = 0; i < frames * 2; i++) {
        int d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
        worst = d > worst ? d : worst;
    }
    return worst;
}

/* The cascade alone, in place, saturated. */
static void cascade_in_place(struct dsp_stage *stages, int16_t *samples,
                             unsigned int frames)
{
    int32_t wide[DSP_LIMITER_CHUNK_FRAMES * 2];
    for (unsigned int done = 0; done < frames; done += DSP_LIMITER_CHUNK_FRAMES) {
        dsp_cascade_run(stages, EQ_BANDS, samples + done * 2, wide,
                        DSP_LIMITER_CHUNK_FRAMES);
        for (unsigned int i = 0; i < DSP_LIMITER_CHUNK_FRAMES * 2; i++)
            samples[done * 2 + i] = rv_saturate16(wide[i]);
    }
}

/* Choices: Auto or a precut in tenths below zero; the frequency as an index. */
static unsigned int precut_choice(int tenths)
{
    return (unsigned int)(1 - tenths);
}

static unsigned int frequency_choice(unsigned int hz)
{
    for (unsigned int i = 0;; i++)
        if (eq_frequencies[i] == hz)
            return i;
}

static unsigned int gain_choice(int tenths)
{
    return (unsigned int)(tenths + 120) / 5;
}

static unsigned int q_choice(int tenths)
{
    return (unsigned int)(tenths - 3);
}

static void band(uint8_t *values, unsigned int i, unsigned int type, unsigned int hz,
                 int q_tenths, int gain_tenths)
{
    values[eq_slot(i, EQ_TYPE)] = (uint8_t)type;
    values[eq_slot(i, EQ_FREQUENCY)] = (uint8_t)frequency_choice(hz);
    values[eq_slot(i, EQ_Q)] = (uint8_t)q_choice(q_tenths);
    values[eq_slot(i, EQ_GAIN)] = (uint8_t)gain_choice(gain_tenths);
}

static void flat(uint8_t *values, unsigned int precut)
{
    memset(values, 0, EQ_VALUES);
    values[EQ_PRECUT] = (uint8_t)precut;
    for (unsigned int i = 0; i < EQ_BANDS; i++)
        band(values, i, EQ_OFF, 1000, 7, 0);
}

static void histories_at_rest(void)
{
    struct dsp_stage rest;
    dsp_cascade_rest(&rest, 1);
    for (unsigned int i = 0; i < EQ_BANDS; i++)
        for (unsigned int c = 0; c < 2; c++) {
            for (unsigned int n = 0; n < 4; n++)
                assert(!playing[i].history[c][n]);
            assert(playing[i].error[c] == rest.error[0]);
        }
}

static uint8_t panel_choices[EQ_VALUES];

/* Exercise the real cascade and auto precut without a device settings store. */
static void preview_choice(unsigned int slot, unsigned int choice)
{
    panel_choices[slot] = (uint8_t)choice;
    assert(eq_publish(panel_choices));
}

static void test_panel(void)
{
    flat(panel_choices, EQ_PRECUT_AUTO);
    band(panel_choices, 4, EQ_PEAKING, 4000, 7, 60);
    const struct eq_link model = {.values = panel_choices, .change = preview_choice};
    struct rv_panel p = {0};
    edit_panel(&model, &p, RV_PANEL_OPEN, 0);
    edit_panel(&model, &p, RV_PANEL_ROW, p.count - 1);
    assert(!strcmp(p.label, "EQ Profile") && !strcmp(p.value, "Default"));
    edit_panel(&model, &p, RV_PANEL_ROW, 4);
    assert(!strcmp(p.label, "Band 5") && !strcmp(p.value, "4k Hz +6.0 dB"));
    edit_panel(&model, &p, RV_PANEL_SELECT, 0);
    assert(p.count == 1);
    edit_panel(&model, &p, RV_PANEL_ROW, 0);
    assert(!strcmp(p.label, "Type") && !strcmp(p.value, "Off"));
    edit_panel(&model, &p, RV_PANEL_BACK, 0);
    p.selected = 4;
    edit_panel(&model, &p, RV_PANEL_SELECT, 4);
    assert(p.count == 4);
    p.selected = 1;
    edit_panel(&model, &p, RV_PANEL_SELECT, 1);
    assert((p.flags & RV_PANEL_ADJUST) && p.meter == 75);
    edit_panel(&model, &p, RV_PANEL_BACK, 1);
    assert(!p.flags && p.meter == -1);
    edit_panel(&model, &p, RV_PANEL_BACK, 1);
    assert(p.selected == 4);
    edit_panel(&model, &p, RV_PANEL_ROW, 5);
    assert(!strcmp(p.value, "Auto"));
    assert(edit_panel(&model, &p, RV_PANEL_BACK, 4) == RV_PANEL_CLOSE);

    edit_panel(&model, &p, RV_PANEL_OPEN, 0);
    p.selected = 4;
    edit_panel(&model, &p, RV_PANEL_SELECT, 4);
    p.selected = 1;
    edit_panel(&model, &p, RV_PANEL_SELECT, 1);
    edit_panel(&model, &p, RV_PANEL_WHEEL, 100);
    assert(p.meter == 100 && custom_precut[0] == PRECUT_LIMIT);
    edit_panel(&model, &p, RV_PANEL_WHEEL, -100);
    assert(!p.meter && custom_precut[0] < 2);
    edit_panel(&model, &p, RV_PANEL_DISPOSE, 0);
    assert(panel_choices[eq_slot(4, EQ_GAIN)] == gain_choice(60));
    assert(custom_precut[0] >= 59 && custom_precut[0] <= 61);
}

static void test_lifecycle(void)
{
    const struct rv_descriptor *d = rv_module_entry(NULL);
    flat(stored[KEY_VALUES], EQ_PRECUT_AUTO);
    band(stored[KEY_VALUES], 0, EQ_PEAKING, 250, 9, 40);
    sizes[KEY_VALUES] = EQ_VALUES;
    rv_setting_set_int(self, KEY_CUSTOM_SHOWN, 1);

    /* First hook rejected. Last hook rejected after the load hook ran. */
    d->unload();
    assert(!player_calls && !model_calls && !preference_calls);
    load(EQ_CUSTOM_PRESET, 44100);
    d->unload();
    assert(!player_calls && !model_calls && !preference_calls);
    assert(!RV_FIELD(record, ThreeBandEQ_enabled, uint8_t) &&
           !RV_FIELD(record, ThreeBandEQ_preset, uint32_t));

    d->setting_changed(RV_SETTING_KEY_ALL);
    assert(!player_calls && !model_calls && !preference_calls);
    assert(!memcmp(values, stored[KEY_VALUES], EQ_VALUES));
    struct rv_panel p = {0};
    service.panel(&p, RV_PANEL_OPEN, 0);
    p.selected = p.count - 1;
    service.panel(&p, RV_PANEL_SELECT, p.selected);
    p.selected = 2;
    service.panel(&p, RV_PANEL_BACK, p.selected);
    assert(!profile && !memcmp(values, stored[KEY_VALUES], EQ_VALUES));
    service.panel(&p, RV_PANEL_SELECT, p.selected);
    service.panel(&p, RV_PANEL_ROW, 2);
    assert(!strcmp(p.label, "In-Ear"));
    p.selected = 2;
    service.panel(&p, RV_PANEL_SELECT, p.selected);
    assert(rv_setting_get_int(self, KEY_PROFILE) == 2 && !memcmp(values, defaults, EQ_VALUES));

    for (unsigned rate = 44100; rate <= 48000; rate += 3900) {
        load(EQ_CUSTOM_PRESET, rate);
        unsigned generation = handoff.generation;
        unsigned q = rate == 44100 ? 11 : 13;
        change(eq_slot(0, EQ_Q), q_choice(q));
        change(eq_slot(3, EQ_GAIN), gain_choice(50));
        save();
        assert(handoff.generation == generation);
        rv_setting_set_int(self, KEY_PROFILE, 0);
        assert(values[eq_slot(0, EQ_GAIN)] == gain_choice(40));
        rv_setting_set_int(self, KEY_PROFILE, 2);
        assert(values[eq_slot(0, EQ_Q)] == q_choice(q));
        assert(values[eq_slot(3, EQ_GAIN)] == gain_choice(50));
        generation = handoff.generation;
        change(eq_slot(0, EQ_GAIN), gain_choice(-30));
        int32_t expected[5];
        assert(dsp_biquad(expected, EQ_LOW_SHELF, 60, q, -30, 0, rate));
        dsp_attenuate(expected, custom_precut[rate == 48000]);
        assert(handoff.generation != generation &&
               !memcmp(custom[rate == 48000][0], expected, sizeof expected));
        change(eq_slot(0, EQ_GAIN), gain_choice(0));
    }
    d->unload();
    assert(!native_choice && model_calls == 1 && player_calls == 1);
}

int main(void)
{
    test_panel();
    static int16_t samples[FRAMES * 2], expected[FRAMES * 2], previous[FRAMES * 2];
    static struct dsp_stage old_stages[EQ_BANDS], new_stages[EQ_BANDS];
    uint8_t values[EQ_VALUES], untouched[sizeof record];
    memset(record + ThreeBandEQ_bytes, 0xdb, 16);

    /* Before the first load, Apple's process runs. */
    noise(samples, 64);
    process(samples, 64);
    assert(passes == 1 && !owner);

    for (unsigned int rate = 44100; rate <= 48000; rate += 3900) {
        unsigned int bank = rate == 48000;
        /* A manual 6.5 dB precut and three bells match the double cascade. */
        flat(values, precut_choice(-65));
        band(values, 0, EQ_PEAKING, 60, 7, 50);
        band(values, 1, EQ_PEAKING, 160, 7, 50);
        band(values, 2, EQ_PEAKING, 1000, 7, 50);
        assert(eq_publish(values) && custom_precut[bank] == 65);
        load(EQ_CUSTOM_PRESET, rate);
        assert(RV_FIELD(record, ThreeBandEQ_enabled, uint8_t) &&
               owner == (void *)record);
        memcpy(untouched, record, sizeof record);
        if (rate == 44100) {
            /* The first set fades in from dry: the input plays alone while
             * the limiter fills, then blends into the EQ. */
            noise(samples, 256);
            memcpy(previous, samples, 512 * sizeof *samples);
            process(samples, 256);
            assert(!memcmp(samples, previous, D * 2 * sizeof *samples));
            assert(memcmp(samples, previous, 256 * 2 * sizeof *samples));
            eq_reset((struct ThreeBandEQ *)record, NULL);
        }
        noise(samples, 256);
        reference(custom[bank], EQ_BANDS, samples, expected, 256);
        process(samples, 256);
        assert(max_difference(samples, expected, 256) <= 1);
        assert(!memcmp(record, untouched, sizeof record) && passes == 1);
        assert(playing[3].bypass && playing[4].bypass);

        /* A live edit fades from the old five stages to the new over 128 frames. */
        memcpy(old_stages, playing, sizeof old_stages);
        band(values, 3, EQ_PEAKING, 4000, 7, 50);
        band(values, 4, EQ_PEAKING, 8000, 7, 50);
        assert(eq_publish(values) && next.fade);
        for (unsigned int i = 0; i < EQ_BANDS; i++) {
            new_stages[i].b0 = custom[bank][i][0];
            new_stages[i].b1 = custom[bank][i][1];
            new_stages[i].b2 = custom[bank][i][2];
            new_stages[i].a1 = -custom[bank][i][3];
            new_stages[i].a2 = -custom[bank][i][4];
            new_stages[i].bypass = 0;
        }
        dsp_cascade_rest(new_stages, EQ_BANDS);
        noise(samples, 256);
        memcpy(expected, samples, 512 * sizeof *samples);
        memcpy(previous, samples, 512 * sizeof *samples);
        cascade_in_place(old_stages, previous, 128);
        cascade_in_place(new_stages, expected, 256);
        for (unsigned int i = 0; i < 128; i++)
            for (unsigned int c = 0; c < 2; c++) {
                unsigned int n = i * 2 + c;
                expected[n] = (int16_t)(((int32_t)previous[n] * (127 - (int)i) +
                                         (int32_t)expected[n] * ((int)i + 1)) >>
                                        7);
            }
        process(samples, 17);
        assert(fade.remaining == 111);
        process(samples + 34, 239);
        assert(!fade.remaining &&
               !memcmp(samples + D * 2, expected, (256 - D) * 2 * sizeof *samples));
        assert(!memcmp(record, untouched, sizeof record));

        /* A reset puts the histories at rest and ends a fade. */
        values[eq_slot(4, EQ_GAIN)] = (uint8_t)gain_choice(-50);
        assert(eq_publish(values));
        process(samples, 1);
        assert(fade.remaining == 127);
        eq_reset((struct ThreeBandEQ *)record, NULL);
        assert(rest_pending);
        process(samples, 1);
        assert(!fade.remaining);
        eq_reset((struct ThreeBandEQ *)record, NULL);
        process(samples, 0);
        histories_at_rest();
    }

    /* A +12 dB bell and its inverse are transparent at a 30000 peak; between
     * them the signal passes 60000, which a 16-bit stage would saturate. */
    flat(values, precut_choice(0));
    band(values, 0, EQ_PEAKING, 1000, 7, 120);
    band(values, 1, EQ_PEAKING, 1000, 7, -120);
    assert(eq_publish(values) && custom_precut[0] == 0);
    load(EQ_CUSTOM_PRESET, 44100);
    sine(samples, FRAMES, 1000, 30000);
    assert(reference(custom[0], 1, samples, expected, FRAMES) > 60000);
    memcpy(previous, samples, sizeof samples);
    process(samples, FRAMES);
    assert(max_difference(samples, previous, FRAMES) <= 2);

    /* Auto precut takes a +6 dB low shelf's boost back out; 0 dB would clip. */
    flat(values, precut_choice(0));
    band(values, 0, EQ_LOW_SHELF, 1000, 7, 60);
    assert(eq_publish(values));
    sine(samples, FRAMES, 100, 32767);
    assert(reference(custom[0], EQ_BANDS, samples, expected, FRAMES) > 60000);
    values[EQ_PRECUT] = EQ_PRECUT_AUTO;
    assert(eq_publish(values));
    assert(custom_precut[0] >= 60 && custom_precut[0] <= 61 &&
           dsp_peak(custom[0], 5, 44100) <= 0);
    load(EQ_CUSTOM_PRESET, 44100);
    assert(reference(custom[0], EQ_BANDS, samples, expected, FRAMES) <= 32767.5);
    process(samples, FRAMES);
    assert(max_difference(samples, expected, FRAMES) <= 1);

    /* Error feedback keeps low poles from amplifying the rounding: a 20 Hz bell
     * and a 60 Hz shelf, both +12 dB, track the double cascade. */
    flat(values, precut_choice(0));
    band(values, 0, EQ_PEAKING, 20, 19, 120);
    band(values, 1, EQ_LOW_SHELF, 60, 7, 120);
    assert(eq_publish(values));
    load(EQ_CUSTOM_PRESET, 44100);
    sine(samples, FRAMES, 1000, 1000);
    reference(custom[0], EQ_BANDS, samples, expected, FRAMES);
    process(samples, FRAMES);
    double error = 0;
    for (unsigned int i = D * 2; i < FRAMES * 2; i++)
        error += (double)(samples[i] - expected[i - D * 2]) *
                 (samples[i] - expected[i - D * 2]);
    assert(sqrt(error / ((FRAMES - D) * 2)) < 0.2);

    /* Auto precut bounds the response, not the samples: full-scale input with
     * the signs of the time-reversed impulse response lines every tap's
     * phase up and goes over. The limiter brings the peak to full scale and
     * scales its neighbours alike instead of clipping. */
    flat(values, EQ_PRECUT_AUTO);
    band(values, 0, EQ_LOW_SHELF, 60, 7, 60);
    band(values, 1, EQ_HIGH_SHELF, 8000, 7, 60);
    assert(eq_publish(values));
    load(EQ_CUSTOM_PRESET, 44100);

    enum { TAPS = 512 };

    static int16_t impulse[TAPS * 2], response[TAPS * 2];
    static double wide_reference[FRAMES * 2];
    impulse[0] = impulse[1] = 32767;
    reference(custom[0], EQ_BANDS, impulse, response, TAPS);
    for (unsigned int i = 0; i < FRAMES; i++) {
        int16_t tap = response[(TAPS - 1 - i % TAPS) * 2];
        samples[i * 2] = samples[i * 2 + 1] = (int16_t)(tap < 0 ? -32767 : 32767);
    }
    double over = reference_wide(custom[0], samples, wide_reference, FRAMES);
    assert(over > 32767 * 1.2);
    unsigned int at = 0;
    for (unsigned int i = TAPS; i < FRAMES - D; i++)
        if (fabs(wide_reference[i * 2]) > fabs(wide_reference[at * 2]))
            at = i;
    memcpy(previous, samples, sizeof samples);
    process(samples, FRAMES);
    for (unsigned int i = 0; i < FRAMES - D; i++)
        assert(fabs((double)samples[(i + D) * 2]) <= fabs(wide_reference[i * 2]) + 1);
    assert(fabs((double)samples[(at + D) * 2]) >= 32760);
    double ratio = wide_reference[(at - 1) * 2] / wide_reference[at * 2];
    assert(fabs((double)samples[(at - 1 + D) * 2] / samples[(at + D) * 2] - ratio) <
           0.02);
    dsp_limiter_rest(&limiter); /* rather than wait out the release */

    /* An Apple preset: its stages are copied, the first cut by the peak, and
     * its record is left as Apple's loader wrote it. */
    unsigned int before = loads;
    load(BASS_PRESET, 44100);
    assert(loads == before + 1 && RV_FIELD(record, ThreeBandEQ_enabled, uint8_t));
    assert(!plays_custom && next.count == 1);
    int32_t shelf[5], attenuated[5];
    assert(dsp_biquad(shelf, EQ_LOW_SHELF, 1000, 7, 60, 0, 44100));
    assert(RV_FIELD(stage(record, 1), EQStage_b0, int32_t) == shelf[0]);
    int peak = dsp_peak((const int32_t (*)[5])shelf, 1, 44100);
    assert(peak >= 60 && peak <= 61 && (native_precut & 0xff) == (uint32_t)peak);
    memcpy(attenuated, shelf, sizeof shelf);
    dsp_attenuate(attenuated, (unsigned int)peak);
    assert(!memcmp(next.coefficients[0], attenuated, sizeof attenuated));
    uint32_t cached = native_precut;
    load(BASS_PRESET, 44100);
    assert(loads == before + 2 && native_precut == cached);
    eq_reset((struct ThreeBandEQ *)record, NULL);
    sine(samples, FRAMES, 100, 32767);
    assert(reference((const int32_t (*)[5])attenuated, 1, samples, expected, FRAMES) <=
           32767.5);
    process(samples, FRAMES);
    assert(max_difference(samples, expected, FRAMES) <= 1);

    /* An unsupported rate: nothing plays, for Apple's presets or Custom. */
    load(BASS_PRESET, 32000);
    assert(!RV_FIELD(record, ThreeBandEQ_enabled, uint8_t) && !next.count);
    load(EQ_CUSTOM_PRESET, 32000);
    assert(!RV_FIELD(record, ThreeBandEQ_enabled, uint8_t) && !next.count &&
           !plays_custom);
    noise(samples, 256);
    memcpy(expected, samples, 512 * sizeof *samples);
    process(samples, 256);
    assert(!memcmp(samples, expected, 512 * sizeof *samples)); /* no delay either */

    /* Off: Apple's loader disables the EQ; the engine has nothing to play. */
    load(0, 44100);
    assert(!RV_FIELD(record, ThreeBandEQ_enabled, uint8_t) && !next.count);

    /* A preset after Off fades in from dry: Apple ran nothing meanwhile, so
     * neither the old stages nor what the limiter held play. */
    load(BASS_PRESET, 44100);
    eq_reset((struct ThreeBandEQ *)record, NULL);
    noise(samples, 512);
    memcpy(previous, samples, 1024 * sizeof *samples);
    process(samples, 512);
    assert(!memcmp(samples, previous, D * 2 * sizeof *samples));
    assert(!fade.remaining && running(playing));

    /* A flat set passes the audio through undelayed, and nothing runs per
     * sample; the reset after its load keeps the fade from the delayed
     * output, which ends exactly on the input. */
    flat(values, precut_choice(0));
    assert(eq_publish(values));
    load(EQ_CUSTOM_PRESET, 44100);
    eq_reset((struct ThreeBandEQ *)record, NULL);
    noise(samples, 512);
    memcpy(previous, samples, 1024 * sizeof *samples);
    process(samples, 512);
    assert(!running(playing) && !fade.remaining);
    assert(memcmp(samples, previous, RV_FADE_FRAMES * 2 * sizeof *samples));
    assert(!memcmp(samples + RV_FADE_FRAMES * 2, previous + RV_FADE_FRAMES * 2,
                   (512 - RV_FADE_FRAMES) * 2 * sizeof *samples));

    /* Stopping while Custom plays turns the EQ off in Apple's record. */
    load(EQ_CUSTOM_PRESET, 44100);
    assert(RV_FIELD(record, ThreeBandEQ_enabled, uint8_t));
    eq_engine_stop();
    assert(!RV_FIELD(record, ThreeBandEQ_enabled, uint8_t) &&
           !RV_FIELD(record, ThreeBandEQ_preset, uint32_t));
    for (unsigned int i = 0; i < 16; i++)
        assert(record[ThreeBandEQ_bytes + i] == 0xdb);
    assert(passes == 1 && resets == 8);
    test_lifecycle();
    puts("engine: cascade headroom, precut, crossfade, reset and stop passed");
    return 0;
}
