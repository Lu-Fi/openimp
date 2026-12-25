/*
 * openimp_hpf.h - libimp's high-pass filter set-up shared by the AI, AO and
 * DMIC paths (moved from src/t31/openimp_t31_audio.c, #2244): the default
 * WebRTC coefficient tables, Hpf_gen_filter_coefficients and the float
 * biquad overlay for libaudioProcess-neo.  Vendor T32 2.2.0 / T33 2.0.2.1
 * audio_common.c.o carry the same tables (kFilterCoefficients{,8kHz}) and
 * the same Hpf_gen_filter_coefficients.
 */
#ifndef OPENIMP_HPF_H
#define OPENIMP_HPF_H

#include <stdint.h>
#include <string.h>

/* HPF state as libimp's _ai/_ao_InitializeFilter sets it up. Ingenic's
 * libaudioProcess runs WebRTC's HighPassFilter on {int16 y[4]; int16 x[2];
 * const int16 *ba;} and dereferences ba, which libimp points at
 * kFilterCoefficients (kFilterCoefficients8kHz at 8 kHz) or at
 * coefficients designed for a cut-off; libaudioProcess-neo overlays its
 * own float biquad on the same 32 bytes, designs it on the first call
 * (while b0 is still zero) and overwrites ba. A zero ba crashes the former. */
static const int16_t openimp_hpf_coefficients[5] = {
    3665, -7330, 3665, 7285, -3280
};
static const int16_t openimp_hpf_coefficients_8k[5] = {
    3798, -7596, 3798, 7807, -3733
};

/* tan() for 0 <= x < pi/2 from the sine and cosine series, so libimp
 * keeps not depending on libm. */
static __attribute__((unused)) void openimp_hpf_sincos(double x, double *sin_out, double *cos_out)
{
    double sine = x, cosine = 1.0, term_s = x, term_c = 1.0;
    int n;

    for (n = 1; n < 24; n++) {
        term_s *= -x * x / (double)((2 * n) * (2 * n + 1));
        term_c *= -x * x / (double)((2 * n - 1) * (2 * n));
        sine += term_s;
        cosine += term_c;
    }
    *sin_out = sine;
    *cos_out = cosine;
}

static __attribute__((unused)) double openimp_hpf_tan(double x)
{
    double sine, cosine;

    openimp_hpf_sincos(x, &sine, &cosine);
    return sine / cosine;
}

/* libimp Hpf_gen_filter_coefficients: 2nd-order Butterworth high pass,
 * bilinear transform, 4096 = 1.0, same float/double steps. */
static __attribute__((unused)) void openimp_hpf_design(int16_t coefficients[5], int sample_rate,
                           int cutoff)
{
    float k = (float)openimp_hpf_tan((double)((float)cutoff / (float)sample_rate) *
                             3.14159265358979311600);
    double ks = (double)k * 1.41421356237309514547;
    float k2 = k * k;
    float denominator = (float)((double)k2 + ks + 1.0);
    float pole = (float)((double)k2 - ks + 1.0);
    float a1 = -((k + k) * k - 2.0f);
    int16_t b0 = (int16_t)(int)(1.0f / denominator * 4096.0f);

    coefficients[0] = b0;
    coefficients[1] = (int16_t)(-2 * b0);
    coefficients[2] = b0;
    coefficients[3] = (int16_t)(int)(a1 / denominator * 4096.0f);
    coefficients[4] = (int16_t)(int)(-pole / denominator * 4096.0f);
}

/* libaudioProcess-neo's HPF state: a float biquad over the 32 bytes. It
 * designs its own 300 Hz / 16 kHz filter while b0 is zero; with b0 set it
 * runs what it finds, so a cut-off asked for through
 * Set{AI,AO}HpfCoFrequency is put there (same RBJ design, Q 0.7071, at the
 * stream's sample rate). Beyond the original library, which takes libimp's
 * int16 coefficients through the pointer at +12. */
static __attribute__((unused)) void openimp_hpf_neo_overlay(int16_t state[16], int sample_rate,
                                int cutoff)
{
    double sine, cosine;
    float w0 = 2.0f * 3.14159265358979323846f * (float)cutoff /
               (float)sample_rate;
    float cw, alpha;
    float a0_inv;
    float bq[7];

    openimp_hpf_sincos((double)w0, &sine, &cosine);
    cw = (float)cosine;
    alpha = (float)sine / (2.0f * 0.7071f);
    a0_inv = 1.0f / (1.0f + alpha);

    bq[0] = ((1.0f + cw) / 2.0f) * a0_inv;
    bq[1] = -(1.0f + cw) * a0_inv;
    bq[2] = bq[0];
    bq[3] = (-2.0f * cw) * a0_inv;
    bq[4] = (1.0f - alpha) * a0_inv;
    bq[5] = 0.0f;
    bq[6] = 0.0f;
    memcpy(state, bq, sizeof(bq));
}


/* libimp _ai/_ao/_dmic_InitializeFilter coefficient choice: the cut-off
 * designs a filter, 0 takes the default table of the rate. */
static __attribute__((unused)) void openimp_hpf_pick(int16_t coefficients[5], int sample_rate,
                                    int cutoff)
{
    if (cutoff)
        openimp_hpf_design(coefficients, sample_rate, cutoff);
    else
        memcpy(coefficients,
               sample_rate == 8000 ? openimp_hpf_coefficients_8k
                                   : openimp_hpf_coefficients,
               5 * sizeof(int16_t));
}

#endif
