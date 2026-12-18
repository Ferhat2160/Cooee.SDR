/* spec_fft.c — see spec_fft.h. Uses kiss_fft (BSD, vendored with ft8_lib). */
#include "spec_fft.h"
#include "rx_chain.h"
#include <fft/kiss_fft.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

#ifndef BULK_RAM_SECTION
#define BULK_RAM_SECTION                     /* target: D2 SRAM (".d2_ram") */
#endif
BULK_RAM_SECTION static float s_win[SPEC_FFT_N];
static float s_norm;
BULK_RAM_SECTION static kiss_fft_cpx s_in[SPEC_FFT_N], s_out[SPEC_FFT_N];
BULK_RAM_SECTION static char s_cfg_mem[SPEC_FFT_N * 16 + 512];
static kiss_fft_cfg s_cfg;
/* DC reject: slow power average of bins -SPEC_DC_BINS..+SPEC_DC_BINS+24 (index j + DC_K),
 * the reference bins beyond the hump, and the power gain per hump bin */
#define DC_K   SPEC_DC_BINS
#define DC_REF 24                                 /* reference: bins DC_K+1 .. DC_K+DC_REF each side */
static int   s_dc_on = 1, s_dc_n;
static float s_dc_avg[2 * (DC_K + DC_REF) + 1], s_dc_gain[2 * DC_K + 1];

void spec_fft_dc_reject(int on) { if (!on != !s_dc_on) { s_dc_on = on; s_dc_n = 0; } }

static int cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

static void dc_learn(void)
{
    const int R = DC_K + DC_REF;
    float a = s_dc_n < 16 ? 1.0f / (float)(s_dc_n + 1) : 1.0f / 16.0f;
    if (s_dc_n < 16) s_dc_n++;
    for (int j = -R; j <= R; ++j) {
        int k = (j + SPEC_FFT_N) % SPEC_FFT_N;
        float p = s_out[k].r * s_out[k].r + s_out[k].i * s_out[k].i;
        s_dc_avg[j + R] += a * (p - s_dc_avg[j + R]);
    }
    float ref[2 * DC_REF];
    for (int i = 0; i < DC_REF; ++i) { ref[i] = s_dc_avg[R - DC_K - 1 - i]; ref[DC_REF + i] = s_dc_avg[R + DC_K + 1 + i]; }
    qsort(ref, 2 * DC_REF, sizeof ref[0], cmpf);
    float floor_p = 0.5f * (ref[DC_REF - 1] + ref[DC_REF]);        /* median: a signal there does not count */
    const float gmin = powf(10.0f, -SPEC_DC_MAX_DB / 10.0f);
    for (int j = -DC_K; j <= DC_K; ++j) {
        /* the hump is symmetric about the LO (bench: +-0.5 dB); a signal sits on one
         * side only, so the lower of the mirror pair is the hump there */
        float a1 = s_dc_avg[j + R], a2 = s_dc_avg[-j + R], avg = a1 < a2 ? a1 : a2;
        float g = avg > floor_p ? floor_p / avg : 1.0f;
        s_dc_gain[j + DC_K] = g < gmin ? gmin : g;
    }
}

void spec_fft_init(void)
{
    double sum = 0;
    for (int i = 0; i < SPEC_FFT_N; ++i) {          /* 4-term Blackman-Harris */
        double a = 2 * M_PI * i / (SPEC_FFT_N - 1);
        s_win[i] = (float)(0.35875 - 0.48829 * cos(a) + 0.14128 * cos(2 * a) - 0.01168 * cos(3 * a));
        sum += s_win[i];
    }
    s_norm = (float)(1.0 / sum);                   /* full-scale complex tone -> 0 dBFS */
    size_t len = sizeof s_cfg_mem;
    s_cfg = kiss_fft_alloc(SPEC_FFT_N, 0, s_cfg_mem, &len);
}

float spec_fft_hz_per_col(int zoom) { return (float)RX_FS_IN / zoom / SPEC_COLS; }

void spec_fft_columns(const int16_t *iq, int iq_swap, int q_invert, int zoom, float centre_hz, float *col_db)
{
    const float sc = 1.0f / 32768.0f;
    for (int i = 0; i < SPEC_FFT_N; ++i) {
        float q = iq[2 * i] * sc, in = iq[2 * i + 1] * sc;
        if (iq_swap) { float t = q; q = in; in = t; }
        if (q_invert) q = -q;
        s_in[i].r = in * s_win[i] * s_norm;
        s_in[i].i = q * s_win[i] * s_norm;
    }
    kiss_fft(s_cfg, s_in, s_out);
    if (s_dc_on) dc_learn();
    if (zoom != 2 && zoom != 4) zoom = 1;
    const int off = (int)lroundf(centre_hz * SPEC_FFT_N / (float)RX_FS_IN);   /* centre, in bins from the LO */
    const int span = SPEC_FFT_N / zoom, first = (SPEC_FFT_N - span) / 2 + off;
    for (int c = 0; c < SPEC_COLS; ++c) {
        int b0 = first + c * span / SPEC_COLS, b1 = first + (c + 1) * span / SPEC_COLS;
        if (b1 <= b0) b1 = b0 + 1;
        if (b0 < 0 || b1 > SPEC_FFT_N) { col_db[c] = SPEC_NO_DATA_DB; continue; }   /* beyond +-80 kHz */
        float pk = 1e-20f;
        for (int b = b0; b < b1; ++b) {
            int k = (b + SPEC_FFT_N / 2) % SPEC_FFT_N;     /* fftshift: column 0 = -80 kHz */
            float p = s_out[k].r * s_out[k].r + s_out[k].i * s_out[k].i;
            int j = b - SPEC_FFT_N / 2;                    /* bins from the LO */
            if (s_dc_on && j >= -DC_K && j <= DC_K) p *= s_dc_gain[j + DC_K];
            if (p > pk) pk = p;
        }
        col_db[c] = 10.0f * log10f(pk);
    }
}

void spec_fft_audio_columns(const float *ring, uint32_t ring_n, uint32_t start, float fs_hz, float *col_db)
{
    const int N = SPEC_AUD_N, M = SPEC_FFT_N;
    double sum = 0;
    /* pack: z[m] = x[2m] + j x[2m+1], Blackman-Harris over the N real samples */
    for (int i = 0; i < N; ++i) {
        float c = cosf(2.0f * (float)M_PI * (float)i / (float)(N - 1));
        float w = 0.35875f - 0.48829f * c + 0.14128f * (2.0f * c * c - 1.0f) - 0.01168f * (4.0f * c * c * c - 3.0f * c);
        sum += w;
        float v = ring[(start + (uint32_t)i) & (ring_n - 1u)] * w;
        if (i & 1) s_in[i >> 1].i = v; else s_in[i >> 1].r = v;
    }
    kiss_fft(s_cfg, s_in, s_out);
    const float norm = (float)(2.0 / sum);        /* full-scale real sine -> 0 dBFS */
    const float bin_hz = fs_hz / (float)N, col_hz = SPEC_AUD_SPAN_HZ / (float)SPEC_COLS;
    int kmax = (int)(SPEC_AUD_SPAN_HZ / bin_hz) + 2;
    if (kmax > M / 2) kmax = M / 2;
    BULK_RAM_SECTION static float pw[SPEC_FFT_N / 2 + 1];
    for (int k = 0; k <= kmax; ++k) {
        /* unpack: X[k] = E[k] + W^k O[k], E = (Z[k] + Z*[M-k]) / 2, O = (Z[k] - Z*[M-k]) / 2j */
        kiss_fft_cpx a = s_out[k], b = s_out[(M - k) % M];
        float er = 0.5f * (a.r + b.r), ei = 0.5f * (a.i - b.i);
        float or_ = 0.5f * (a.i + b.i), oi = -0.5f * (a.r - b.r);
        float ph = -2.0f * (float)M_PI * (float)k / (float)N, cr = cosf(ph), ci = sinf(ph);
        float xr = er + cr * or_ - ci * oi, xi = ei + cr * oi + ci * or_;
        pw[k] = (xr * xr + xi * xi) * norm * norm;
    }
    for (int c = 0; c < SPEC_COLS; ++c) {
        int b0 = (int)lroundf((float)c * col_hz / bin_hz), b1 = (int)lroundf((float)(c + 1) * col_hz / bin_hz);
        if (b1 <= b0) b1 = b0 + 1;
        if (b1 > kmax + 1) b1 = kmax + 1;
        float pk = 1e-20f;
        for (int b = b0; b < b1; ++b) if (pw[b] > pk) pk = pw[b];
        col_db[c] = 10.0f * log10f(pk);
    }
}
