/* SPDX-License-Identifier: GPL-3.0-only */

/* Biquad coefficients, and the response and peak search behind a precut, in
 * double precision without a math library.
 *
 * Coefficients adapted from RepriseOS payload/eq_coefficients.c (93f6a45) by
 * lgreitis. */

#include "dsp.h"

#define SCALE 16777216

/* b / a[0] and a[1..2] / a[0] with 24 fractional bits; fails when one does not fit. */
static int quantize(int32_t out[5], const double b[3], const double a[3])
{
    for (unsigned int i = 0; i < 5; i++) {
        double scaled = (i < 3 ? b[i] : a[i - 2]) / a[0] * SCALE;
        if (!(scaled > -2147483647.0 && scaled < 2147483647.0))
            return 0;
        out[i] = (int32_t)(scaled + (scaled < 0.0 ? -0.5 : 0.5));
    }
    return 1;
}

/* Quantizes, and checks that the denominator is still stable (Jury criterion). */
static int stable(int32_t out[5], const double b[3], const double a[3])
{
    if (!quantize(out, b, a))
        return 0;
    return out[4] > -SCALE && out[4] < SCALE && (int64_t)SCALE + out[3] + out[4] > 0 &&
           (int64_t)SCALE - out[3] + out[4] > 0;
}

int dsp_biquad(int32_t out[5], unsigned int type, unsigned int hz,
               unsigned int q_tenths, int gain_tenths_db, unsigned int precut_tenths_db,
               unsigned int rate)
{
    if (type > DSP_HIGH_SHELF || hz < 20 || hz > 20000 || q_tenths < 3 ||
        q_tenths > 50 || gain_tenths_db < -120 || gain_tenths_db > 120 ||
        precut_tenths_db > 100 || (rate != 44100 && rate != 48000))
        return 0;

    double b[3] = {1.0, 0.0, 0.0}, d[3] = {1.0, 0.0, 0.0};
    double attenuation = dsp_decibels(-(int)precut_tenths_db, 200);
    if (type != DSP_FLAT && gain_tenths_db != 0) {
        double s, c;
        dsp_sin_cos(6.283185307179586477 * hz / rate, &s, &c);
        double a = dsp_decibels(gain_tenths_db, 400);
        double alpha = s * 5.0 / q_tenths;

        /* RBJ Audio EQ Cookbook, using Q for both bells and shelves.
         * https://www.w3.org/TR/audio-eq-cookbook/ */
        if (type == DSP_PEAKING) {
            b[0] = 1.0 + alpha * a;
            b[1] = -2.0 * c;
            b[2] = 1.0 - alpha * a;
            d[0] = 1.0 + alpha / a;
            d[1] = -2.0 * c;
            d[2] = 1.0 - alpha / a;
        } else {
            /* The high shelf is the low shelf at z -> -z: cos(w) and the odd
             * terms change sign, which floating point represents exactly. */
            double sign = type == DSP_LOW_SHELF ? 1.0 : -1.0, m = sign * c;
            double beta = 2.0 * dsp_decibels(gain_tenths_db, 800) * alpha;
            b[0] = a * ((a + 1.0) - (a - 1.0) * m + beta);
            b[1] = sign * 2.0 * a * ((a - 1.0) - (a + 1.0) * m);
            b[2] = a * ((a + 1.0) - (a - 1.0) * m - beta);
            d[0] = (a + 1.0) + (a - 1.0) * m + beta;
            d[1] = sign * -2.0 * ((a - 1.0) + (a + 1.0) * m);
            d[2] = (a + 1.0) + (a - 1.0) * m - beta;
        }
    }
    for (unsigned int i = 0; i < 3; i++)
        b[i] *= attenuation;
    return stable(out, b, d);
}

/* Follows Rockbox lib/rbcodec/dsp/dsp_filter.c filter_shelf_coefs and
 * filter_bishelf_coefs (Copyright (C) 2006-2007 Thom Johansen). Modified by
 * the RepriseOS and RevolaOS authors, 2026. Rockbox is GPL-2.0-or-later; this
 * version is GPL-3.0-only.
 *
 * Each shelf is a bilinear first-order section at s = sin and c = cos of
 * pi f / rate with g = 10^(dB / 40): the low shelf (s g + c, s g - c) over
 * (s / g + c, s / g - c) has the gain g^2 at DC and 1 at Nyquist, the high
 * shelf (s + c g, s - c g) over (s + c / g, s - c / g) the reverse. */
static void shelf(double n[2], double d[2], unsigned int hz, int gain_tenths, int low,
                  unsigned int rate)
{
    double s, c;
    dsp_sin_cos(3.141592653589793238 * hz / rate, &s, &c);
    double g = dsp_decibels(gain_tenths, 400);
    if (low) {
        n[0] = s * g + c;
        n[1] = s * g - c;
        d[0] = s / g + c;
        d[1] = s / g - c;
    } else {
        n[0] = s + c * g;
        n[1] = s - c * g;
        d[0] = s + c / g;
        d[1] = s - c / g;
    }
}

int dsp_bishelf(int32_t out[5], unsigned int low_hz, unsigned int high_hz,
                int low_gain_tenths, int high_gain_tenths, int gain_tenths,
                unsigned int rate)
{
    if (low_hz < 20 || low_hz > 20000 || high_hz < 20 || high_hz > 20000 ||
        low_gain_tenths < -240 || low_gain_tenths > 240 || high_gain_tenths < -240 ||
        high_gain_tenths > 240 || gain_tenths < -240 || gain_tenths > 240 ||
        (rate != 44100 && rate != 48000))
        return 0;
    /* 10^(dB / 20) as the square of 10^(dB / 40), which keeps dsp_exp in range. */
    double half = dsp_decibels(gain_tenths, 400), gain = half * half;
    double b[3] = {gain, 0.0, 0.0}, d[3] = {1.0, 0.0, 0.0};
    if (low_gain_tenths != 0 || high_gain_tenths != 0) {
        double ln[2], ld[2], hn[2], hd[2];
        shelf(ln, ld, low_hz, low_gain_tenths, 1, rate);
        shelf(hn, hd, high_hz, high_gain_tenths, 0, rate);
        b[0] = gain * ln[0] * hn[0];
        b[1] = gain * (ln[0] * hn[1] + ln[1] * hn[0]);
        b[2] = gain * ln[1] * hn[1];
        d[0] = ld[0] * hd[0];
        d[1] = ld[0] * hd[1] + ld[1] * hd[0];
        d[2] = ld[1] * hd[1];
    }
    return stable(out, b, d);
}

void dsp_attenuate(int32_t coefficients[3], unsigned int precut_tenths_db)
{
    double gain = dsp_decibels(-(int)precut_tenths_db, 200);
    for (unsigned int i = 0; i < 3; i++) {
        double scaled = coefficients[i] * gain;
        coefficients[i] = (int32_t)(scaled + (scaled < 0.0 ? -0.5 : 0.5));
    }
}

/* A power ratio in `steps` per decibel within +/-48 dB, rounded or rounded up. */
static __attribute__((noinline)) int power_steps(double power, int steps, int round_up)
{
    if (!(power > 0.000015848931924611))
        return -48 * steps;
    if (!(power < 63095.7344480193))
        return 48 * steps;
    double value = dsp_log(power) * 4.342944819032518 * steps;
    int result = (int)value;
    if (round_up)
        return result < value ? result + 1 : result;
    return (int)(value + (value < 0.0 ? -0.5 : 0.5));
}

/* |H|^2 of one biquad is a quadratic in cos(w) over another; both per stage. */
struct peak_stage {
    double numerator[3], denominator[3];
};

static void peak_stages(struct peak_stage *stages, const int32_t (*coefficients)[5],
                        unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        double b0 = coefficients[i][0] / (double)SCALE,
               b1 = coefficients[i][1] / (double)SCALE,
               b2 = coefficients[i][2] / (double)SCALE,
               a1 = coefficients[i][3] / (double)SCALE,
               a2 = coefficients[i][4] / (double)SCALE;
        stages[i] = (struct peak_stage){
            {b0 * b0 + b1 * b1 + b2 * b2, 2.0 * (b0 * b1 + b1 * b2), 2.0 * b0 * b2},
            {1.0 + a1 * a1 + a2 * a2, 2.0 * (a1 + a1 * a2), 2.0 * a2},
        };
    }
}

/* Cascade power at c = cos(w); a singular response reports a huge peak. */
static double stage_power(const struct peak_stage *stages, unsigned int count, double c)
{
    double c2 = 2.0 * c * c - 1.0, numerator = 1.0, denominator = 1.0;
    for (unsigned int i = 0; i < count; i++) {
        const double *n = stages[i].numerator, *d = stages[i].denominator;
        numerator *= n[0] + n[1] * c + n[2] * c2;
        denominator *= d[0] + d[1] * c + d[2] * c2;
    }
    return denominator > 0.0 ? numerator / denominator : 1e30;
}

void dsp_response(const int32_t (*coefficients)[5], unsigned int count,
                  unsigned int rate, int16_t *hundredths, unsigned int points)
{
    struct peak_stage stages[DSP_STAGES];
    if (count > DSP_STAGES) {
        memset(hundredths, 0, points * sizeof *hundredths);
        return;
    }
    peak_stages(stages, coefficients, count);
    /* ln 1000 over the steps: three decades from 20 Hz. */
    double ratio = dsp_exp(6.907755278982137 / (points - 1)), hz = 20.0;
    for (unsigned int i = 0; i < points; i++) {
        double s, c;
        dsp_sin_cos(6.283185307179586477 * hz / rate, &s, &c);
        hundredths[i] = (int16_t)power_steps(stage_power(stages, count, c), 100, 0);
        hz *= ratio;
    }
}

/* At u = tan(w / 2), where cos(w) = (1 - u^2) / (1 + u^2). */
static double peak_power(const struct peak_stage *stages, unsigned int count, double u)
{
    double u2 = u * u;
    return stage_power(stages, count, (1.0 - u2) / (1.0 + u2));
}

static double tan_half(double hz, unsigned int rate)
{
    double s, c;
    dsp_sin_cos(6.283185307179586477 * hz / rate, &s, &c);
    return s / (1.0 + c);
}

/* Golden-section search for the maximum of a unimodal interval. */
static double peak_refine(const struct peak_stage *stages, unsigned int count, double a,
                          double b)
{
    const double g = 0.6180339887498949;
    double x1 = b - g * (b - a), x2 = a + g * (b - a);
    double f1 = peak_power(stages, count, x1), f2 = peak_power(stages, count, x2);
    for (unsigned int n = 0; n < 10; n++) {
        if (f1 < f2) {
            a = x1;
            x1 = x2;
            f1 = f2;
            x2 = a + g * (b - a);
            f2 = peak_power(stages, count, x2);
        } else {
            b = x2;
            x2 = x1;
            f2 = f1;
            x1 = b - g * (b - a);
            f1 = peak_power(stages, count, x1);
        }
    }
    return f1 > f2 ? f1 : f2;
}

int dsp_peak(const int32_t (*coefficients)[5], unsigned int count, unsigned int rate)
{
    enum { POINTS = 48 };
    struct peak_stage stages[DSP_STAGES];
    double grid[POINTS], starts[POINTS + DSP_STAGES];
    unsigned int start_count = 0;
    if (count > DSP_STAGES || (rate != 44100 && rate != 48000))
        return 0;
    peak_stages(stages, coefficients, count);

    /* RBJ filters keep their shape on a log tan(w / 2) axis, so a uniform grid
     * there resolves narrow bells near Nyquist as well as at low frequencies. */
    double low = tan_half(20.0, rate), high = tan_half(20000.0, rate);
    double ratio = dsp_exp(dsp_log(high / low) / (POINTS - 1)), u = low;
    double best = 0.0;
    for (unsigned int k = 0; k < POINTS; k++) {
        grid[k] = peak_power(stages, count, u);
        if (grid[k] > best)
            best = grid[k];
        u *= ratio;
    }
    u = low;
    for (unsigned int k = 0; k < POINTS; k++) {
        double left = k ? grid[k - 1] : -1.0,
               right = k + 1 < POINTS ? grid[k + 1] : -1.0;
        if (grid[k] > left && grid[k] >= right)
            starts[start_count++] = u;
        u *= ratio;
    }
    /* Resonant pole angles locate peaks that sit on another band's slope. */
    for (unsigned int i = 0; i < count; i++) {
        double a1 = coefficients[i][3] / (double)SCALE,
               a2 = coefficients[i][4] / (double)SCALE;
        if (!(a2 > 0.0) || a1 * a1 >= 4.0 * a2)
            continue;
        double c = -a1 / (2.0 * dsp_sqrt(a2));
        if (!(c > -1.0 && c < 1.0))
            continue;
        u = dsp_sqrt((1.0 - c) / (1.0 + c));
        if (u >= low && u <= high)
            starts[start_count++] = u;
    }
    for (unsigned int i = 0; i < start_count; i++) {
        double x = starts[i], a = x / ratio, b = x * ratio;
        double value = peak_power(stages, count, x);
        if (value > best)
            best = value;
        value = peak_refine(stages, count, a < low ? low : a, b > high ? high : b);
        if (value > best)
            best = value;
    }
    return power_steps(best, 10, 1);
}
