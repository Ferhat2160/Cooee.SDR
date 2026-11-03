/* rx_chain.c — see rx_chain.h. */
#include "rx_chain.h"
#include "filters_gen.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

_Static_assert(DEC1_TAPS <= 32, "d1 history too small");
_Static_assert(DEC2_TAPS <= 48, "d2 history too small");

/* Zeroth-order modified Bessel function, for the Kaiser window. */
static double bessel_i0(double x)
{
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 40; ++k) { term *= q / ((double)k * k); sum += term; if (term < 1e-12 * sum) break; }
    return sum;
}

/* Complex band-pass = Kaiser-windowed low-pass prototype (cutoff = half-width)
 * shifted to `centre_hz`. Taps are scaled for unity gain at the centre. */
static void design_bandpass(rx_t *rx, float centre_hz, float half_width_hz, float transition_hz)
{
    const double fs = RX_FS_OUT;
    const double atten = 70.0;
    int n = (int)ceil((atten - 8.0) / (2.285 * 2.0 * M_PI * transition_hz / fs)) | 1;
    if (n > RX_DEMOD_MAXTAPS) n = RX_DEMOD_MAXTAPS;
    if (n < 31) n = 31;
    const double beta = 0.1102 * (atten - 8.7);
    const double fc = (half_width_hz + transition_hz / 2.0) / fs;   /* -6 dB point mid-transition */
    const int m = (n - 1) / 2;
    const double i0b = bessel_i0(beta);
    double gain = 0.0;
    double lp[RX_DEMOD_MAXTAPS];
    for (int k = 0; k < n; ++k) {
        int t = k - m;
        double sinc = (t == 0) ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
        double r = (double)t / m;
        double w = bessel_i0(beta * sqrt(1.0 - r * r)) / i0b;
        lp[k] = sinc * w;
        gain += lp[k];
    }
    for (int k = 0; k < n; ++k) {
        int t = k - m;
        double ph = 2.0 * M_PI * centre_hz * t / fs;
        /* FIR stores taps for y[n] = sum h[k] x[n-k]; history index 0 = newest. */
        rx->hr[k] = (float)(lp[k] / gain * cos(ph));
        rx->hi[k] = (float)(lp[k] / gain * sin(ph));
    }
    rx->ntaps = n;
    memset(rx->fh, 0, sizeof rx->fh);
    rx->f_pos = 0;
}

void rx_init(rx_t *rx)
{
    memset(rx, 0, sizeof *rx);
    rx->nco_re = 1.0f; rx->nco_im = 0.0f;
    rx_set_shift(rx, 0.0f);
    rx_set_mode(rx, RX_MODE_USB, 200.0f, 3000.0f);
}

void rx_set_shift(rx_t *rx, float shift_hz)
{
    rx->shift_hz = shift_hz;
    double w = -2.0 * M_PI * shift_hz / RX_FS_IN;     /* rotate wanted signal down to 0 Hz */
    rx->step_re = (float)cos(w);
    rx->step_im = (float)sin(w);
}

void rx_set_mode(rx_t *rx, rx_mode_t mode, float lo, float hi)
{
    rx->mode = mode; rx->bw_lo_hz = lo; rx->bw_hi_hz = hi;
    switch (mode) {
    case RX_MODE_USB: case RX_MODE_CW:
        design_bandpass(rx, (lo + hi) * 0.5f, (hi - lo) * 0.5f, 150.0f); break;
    case RX_MODE_LSB:
        design_bandpass(rx, -(lo + hi) * 0.5f, (hi - lo) * 0.5f, 150.0f); break;
    case RX_MODE_AM:
        design_bandpass(rx, 0.0f, hi, 500.0f); break;
    }
}

static inline rx_cf32 fir_cplx_real(const rx_cf32 *x, const float *h, int n)
{
    /* x[0] = newest sample, h symmetric so direction does not matter */
    float re = 0.0f, im = 0.0f;
    for (int k = 0; k < n; ++k) { re += h[k] * x[k].re; im += h[k] * x[k].im; }
    rx_cf32 y = { re, im };
    return y;
}

static inline float demod_sample(rx_t *rx, rx_cf32 x)
{
    const int n = rx->ntaps;
    rx->f_pos = (rx->f_pos == 0) ? n - 1 : rx->f_pos - 1;     /* newest goes to lower index */
    rx->fh[rx->f_pos] = x;
    rx->fh[rx->f_pos + n] = x;
    const rx_cf32 *w = &rx->fh[rx->f_pos];
    if (rx->mode == RX_MODE_AM) {
        float re = 0.0f, im = 0.0f;
        for (int k = 0; k < n; ++k) {
            re += rx->hr[k] * w[k].re - rx->hi[k] * w[k].im;
            im += rx->hr[k] * w[k].im + rx->hi[k] * w[k].re;
        }
        float env = sqrtf(re * re + im * im);
        rx->am_dc += 0.0005f * (env - rx->am_dc);              /* ~5 Hz carrier tracker */
        return env - rx->am_dc;
    }
    float acc = 0.0f;                                           /* Re{h * x} */
    for (int k = 0; k < n; ++k) acc += rx->hr[k] * w[k].re - rx->hi[k] * w[k].im;
    return acc;
}

size_t rx_process(rx_t *rx, const int16_t *lr, size_t frames, float *audio, size_t cap)
{
    const float scale = 1.0f / 32768.0f;
    size_t out = 0;
    for (size_t i = 0; i < frames; ++i) {
        float q = lr[2 * i + 0] * scale;          /* L slot */
        float in = lr[2 * i + 1] * scale;         /* R slot */
        if (rx->iq_swap) { float t = q; q = in; in = t; }
        if (rx->q_invert) q = -q;

        /* NCO mix: x * e^{-j w n} */
        float xr = in * rx->nco_re - q * rx->nco_im;
        float xi = in * rx->nco_im + q * rx->nco_re;
        float nr = rx->nco_re * rx->step_re - rx->nco_im * rx->step_im;
        float ni = rx->nco_re * rx->step_im + rx->nco_im * rx->step_re;
        rx->nco_re = nr; rx->nco_im = ni;
        if (++rx->nco_renorm >= 1024) {                          /* keep |nco| == 1 */
            float g = 1.0f / sqrtf(nr * nr + ni * ni);
            rx->nco_re *= g; rx->nco_im *= g; rx->nco_renorm = 0;
        }

        /* DEC1: push, compute every 5th */
        rx->d1_pos = (rx->d1_pos == 0) ? DEC1_TAPS - 1 : rx->d1_pos - 1;
        rx->d1[rx->d1_pos].re = xr; rx->d1[rx->d1_pos].im = xi;
        rx->d1[rx->d1_pos + DEC1_TAPS] = rx->d1[rx->d1_pos];
        if (++rx->d1_phase < 5) continue;
        rx->d1_phase = 0;
        rx_cf32 y1 = fir_cplx_real(&rx->d1[rx->d1_pos], DEC1, DEC1_TAPS);

        /* DEC2: push, compute every 2nd */
        rx->d2_pos = (rx->d2_pos == 0) ? DEC2_TAPS - 1 : rx->d2_pos - 1;
        rx->d2[rx->d2_pos] = y1;
        rx->d2[rx->d2_pos + DEC2_TAPS] = y1;
        if (++rx->d2_phase < 2) continue;
        rx->d2_phase = 0;
        rx_cf32 y2 = fir_cplx_real(&rx->d2[rx->d2_pos], DEC2, DEC2_TAPS);

        float a = demod_sample(rx, y2);
        rx->lvl_acc += a * a; rx->lvl_n++;
        if (out < cap) audio[out++] = a;
    }
    return out;
}

float rx_take_level_db(rx_t *rx)
{
    float p = rx->lvl_n ? rx->lvl_acc / rx->lvl_n : 0.0f;
    rx->lvl_acc = 0; rx->lvl_n = 0;
    /* a real tone through Re{h x} keeps half the power of the complex tone: x2 */
    return 10.0f * log10f(2.0f * p + 1e-20f);
}

void rx_copy_mode(rx_t *dst, const rx_t *src)
{
    dst->mode = src->mode; dst->bw_lo_hz = src->bw_lo_hz; dst->bw_hi_hz = src->bw_hi_hz;
    memcpy(dst->hr, src->hr, sizeof dst->hr);
    memcpy(dst->hi, src->hi, sizeof dst->hi);
    dst->ntaps = src->ntaps;
    memset(dst->fh, 0, sizeof dst->fh);
    dst->f_pos = 0;
}
