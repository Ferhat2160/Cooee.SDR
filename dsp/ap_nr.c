/* ap_nr.c — noise reduction for audio_proc (see audio_proc.h).
 *
 * Speech (BW > 1 kHz): short-time spectral Wiener filter. 256-point frames, hop 128,
 * sqrt-Hann analysis and synthesis windows (their product overlap-adds to 1), real
 * FFT from kiss_fft (BSD-3-Clause, third_party/ft8_lib/fft, already in the firmware).
 * Per bin: noise power tracked from frames that look like noise (power < 3x the
 * estimate) with a slow forced rise, capped at 2.5x the lowest estimate within
 * +-5 bins (so a steady carrier is not learned as noise); a priori SNR by Ephraim-Malah "decision
 * directed" smoothing (limits musical noise); gain = xi / (1 + xi), floored.
 * Threshold 1..10 sets the noise over-estimate (0..+5.7 dB) and the gain floor
 * (-8..-26 dB). Latency AP_NR_DELAY = 256 samples (16 ms).
 *
 * CW (BW <= 1 kHz): normalised-LMS adaptive line enhancer, 64 taps, decorrelation
 * delay 8. The predictor can only follow the periodic part of the input (the tone);
 * its output is the enhanced tone. No added latency. Threshold has no effect
 * (manual 6.14). */
#include "audio_proc.h"
#include "fft/kiss_fftr.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define NR_DD_ALPHA     0.98f        /* decision-directed smoothing */
#define NR_NOISE_ALPHA  0.05f        /* noise tracking per frame (~160 ms) */
#define NR_NOISE_GATE   3.0f         /* a bin counts as noise if P < 3 N */
#define NR_RISE         1.0037f      /* forced rise of N per frame: +2 dB/s */
#define NR_INIT_FRAMES  8            /* first 64 ms: plain average for N */
#define NR_NOISE_BIAS   1.15f        /* the gated mean underestimates the true mean */
#define NR_LOCAL_W      5            /* +-312 Hz */
#define NR_LOCAL_CAP    2.5f
#define LMS_MU          0.004f       /* normalised step */
#define LMS_LEAK        0.99995f

/* test hook: lets a host test apply the same gains to shadow signals (no-op here) */
#ifndef AP_NR_GAIN_HOOK
#define AP_NR_GAIN_HOOK(nr, k, g) ((void)0)
#endif

_Static_assert(sizeof(kiss_fft_cpx) == sizeof(ap_cpx), "cpx layout");

int ap_nr_init(ap_nr_t *nr)
{
    memset(nr, 0, sizeof *nr);
    size_t len = sizeof nr->fwd_mem;
    nr->fwd = kiss_fftr_alloc(AP_NR_FFT, 0, nr->fwd_mem, &len);
    len = sizeof nr->inv_mem;
    nr->inv = kiss_fftr_alloc(AP_NR_FFT, 1, nr->inv_mem, &len);
    if (!nr->fwd || !nr->inv) return -1;
    for (int i = 0; i < AP_NR_FFT; ++i)
        nr->win[i] = sqrtf(0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / AP_NR_FFT));
    ap_nr_set_thresh(nr, 5);
    ap_nr_reset(nr);
    return 0;
}

void ap_nr_reset(ap_nr_t *nr)
{
    memset(nr->in, 0, sizeof nr->in);
    memset(nr->ola, 0, sizeof nr->ola);
    memset(nr->outq, 0, sizeof nr->outq);
    memset(nr->in_s, 0, sizeof nr->in_s);
    memset(nr->ola_s, 0, sizeof nr->ola_s);
    memset(nr->outq_s, 0, sizeof nr->outq_s);
    memset(nr->noise, 0, sizeof nr->noise);
    memset(nr->xprev, 0, sizeof nr->xprev);
    nr->k = 0; nr->frames = 0;
    memset(nr->w, 0, sizeof nr->w);
    memset(nr->h, 0, sizeof nr->h);
    nr->hpos = 0;
    nr->mu = LMS_MU;
}

void ap_nr_set_thresh(ap_nr_t *nr, int t)
{
    if (t < AP_NR_THRESH_MIN) t = AP_NR_THRESH_MIN;
    if (t > AP_NR_THRESH_MAX) t = AP_NR_THRESH_MAX;
    nr->over   = 1.0f + 0.3f * (float)(t - 1);
    nr->gfloor = powf(10.0f, -(6.0f + 2.0f * (float)t) / 20.0f);
}

static void nr_frame(ap_nr_t *nr, int side)
{
    const float scale = 1.0f / AP_NR_FFT;
    for (int i = 0; i < AP_NR_FFT; ++i) nr->tbuf[i] = nr->in[i] * nr->win[i];
    kiss_fftr((kiss_fftr_cfg)nr->fwd, nr->tbuf, (kiss_fft_cpx *)nr->spec);

    const int init = nr->frames < NR_INIT_FRAMES;
    const float gf2 = nr->gfloor * nr->gfloor;
    /* 1: per-bin noise tracking (time) */
    for (int k = 0; k < AP_NR_BINS; ++k) {
        float p = nr->spec[k].r * nr->spec[k].r + nr->spec[k].i * nr->spec[k].i;
        float *N = &nr->noise[k];
        if (init)                         *N += (p - *N) / (float)(nr->frames + 1);
        else if (p < NR_NOISE_GATE * *N)  *N += NR_NOISE_ALPHA * (p - *N);
        else                              *N *= NR_RISE;
        nr->pw[k] = p;
    }
    /* 2: a steady narrowband line (carrier, CW note, hum harmonic) is stationary and
     * the time tracker learns it as noise. Noise is broadband, so cap each bin's
     * estimate at NR_LOCAL_CAP x the lowest estimate within +-NR_LOCAL_W bins. */
    for (int k = 0; k < AP_NR_BINS; ++k) {
        int lo = k - NR_LOCAL_W < 0 ? 0 : k - NR_LOCAL_W;
        int hi = k + NR_LOCAL_W >= AP_NR_BINS ? AP_NR_BINS - 1 : k + NR_LOCAL_W;
        float m = nr->noise[lo];
        for (int j = lo + 1; j <= hi; ++j) if (nr->noise[j] < m) m = nr->noise[j];
        float cap = NR_LOCAL_CAP * m;
        nr->nuse[k] = nr->noise[k] < cap ? nr->noise[k] : cap;
    }
    /* 3: decision-directed Wiener gain */
    for (int k = 0; k < AP_NR_BINS; ++k) {
        float p = nr->pw[k];
        float nn = nr->nuse[k] * NR_NOISE_BIAS * nr->over + 1e-30f;
        float gamma = p / nn;
        float ml = gamma - 1.0f; if (ml < 0.0f) ml = 0.0f;
        float xi = NR_DD_ALPHA * nr->xprev[k] / nn + (1.0f - NR_DD_ALPHA) * ml;
        float g = xi / (1.0f + xi);
        if (g < nr->gfloor) g = nr->gfloor;
        nr->xprev[k] = g * g * p;
        if (nr->xprev[k] < gf2 * nn) nr->xprev[k] = gf2 * nn;   /* keeps xi from collapsing */
        AP_NR_GAIN_HOOK(nr, k, g);
        nr->spec[k].r *= g * scale; nr->spec[k].i *= g * scale;
        nr->pw[k] = g * scale;                                  /* kept for the side channel */
    }
    nr->frames++;

    if (side) {   /* side channel: same window and gains, its own overlap-add */
        for (int i = 0; i < AP_NR_FFT; ++i) nr->tbuf[i] = nr->in_s[i] * nr->win[i];
        kiss_fftr((kiss_fftr_cfg)nr->fwd, nr->tbuf, (kiss_fft_cpx *)nr->spec_s);
        for (int k = 0; k < AP_NR_BINS; ++k) { nr->spec_s[k].r *= nr->pw[k]; nr->spec_s[k].i *= nr->pw[k]; }
        kiss_fftri((kiss_fftr_cfg)nr->inv, (const kiss_fft_cpx *)nr->spec_s, nr->tbuf);
        for (int i = 0; i < AP_NR_FFT; ++i) nr->ola_s[i] += nr->tbuf[i] * nr->win[i];
        memcpy(nr->outq_s, nr->ola_s, sizeof nr->outq_s);
        memmove(nr->ola_s, nr->ola_s + AP_NR_HOP, (AP_NR_FFT - AP_NR_HOP) * sizeof(float));
        memset(nr->ola_s + AP_NR_FFT - AP_NR_HOP, 0, AP_NR_HOP * sizeof(float));
    }

    kiss_fftri((kiss_fftr_cfg)nr->inv, (const kiss_fft_cpx *)nr->spec, nr->tbuf);
    for (int i = 0; i < AP_NR_FFT; ++i) nr->ola[i] += nr->tbuf[i] * nr->win[i];
    memcpy(nr->outq, nr->ola, sizeof nr->outq);
    memmove(nr->ola, nr->ola + AP_NR_HOP, (AP_NR_FFT - AP_NR_HOP) * sizeof(float));
    memset(nr->ola + AP_NR_FFT - AP_NR_HOP, 0, AP_NR_HOP * sizeof(float));
}

void ap_nr_speech(ap_nr_t *nr, float *x, size_t n)
{
    /* in[] holds the frame; the newest hop is filled in place at in[FFT-HOP + k] */
    float *newhop = nr->in + (AP_NR_FFT - AP_NR_HOP);
    for (size_t i = 0; i < n; ++i) {
        float v = x[i];
        x[i] = nr->outq[nr->k];
        newhop[nr->k] = v;
        if (++nr->k == AP_NR_HOP) {
            nr->k = 0;
            nr_frame(nr, 0);
            memmove(nr->in, nr->in + AP_NR_HOP, (AP_NR_FFT - AP_NR_HOP) * sizeof(float));
        }
    }
}

void ap_nr_speech_ms(ap_nr_t *nr, float *m, float *s, size_t n)
{
    float *newhop = nr->in + (AP_NR_FFT - AP_NR_HOP), *newhop_s = nr->in_s + (AP_NR_FFT - AP_NR_HOP);
    for (size_t i = 0; i < n; ++i) {
        float v = m[i], w = s[i];
        m[i] = nr->outq[nr->k]; s[i] = nr->outq_s[nr->k];
        newhop[nr->k] = v; newhop_s[nr->k] = w;
        if (++nr->k == AP_NR_HOP) {
            nr->k = 0;
            nr_frame(nr, 1);
            memmove(nr->in, nr->in + AP_NR_HOP, (AP_NR_FFT - AP_NR_HOP) * sizeof(float));
            memmove(nr->in_s, nr->in_s + AP_NR_HOP, (AP_NR_FFT - AP_NR_HOP) * sizeof(float));
        }
    }
}

void ap_nr_cw(ap_nr_t *nr, float *x, size_t n)
{
    enum { L = AP_LMS_TAPS, D = AP_LMS_DELAY, H = AP_LMS_TAPS + AP_LMS_DELAY };
    for (size_t i = 0; i < n; ++i) {
        float v = x[i];
        nr->hpos = (nr->hpos == 0) ? H - 1 : nr->hpos - 1;      /* newest at lower index */
        nr->h[nr->hpos] = v;
        nr->h[nr->hpos + H] = v;
        const float *ref = &nr->h[nr->hpos + D];                /* x[n-D] ... x[n-D-L+1] */
        float y = 0.0f, pw = 1e-9f;
        for (int k = 0; k < L; ++k) { y += nr->w[k] * ref[k]; pw += ref[k] * ref[k]; }
        float e = v - y;
        float m = nr->mu * e / pw;
        for (int k = 0; k < L; ++k) nr->w[k] = LMS_LEAK * nr->w[k] + m * ref[k];
        x[i] = y;
    }
}
