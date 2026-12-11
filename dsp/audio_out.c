/* audio_out.c — see audio_out.h */
#include "audio_out.h"
#include "filters_gen.h"
#include <math.h>
#include <string.h>

_Static_assert(INTERP_TAPS == 100, "interp expects 10 phases x 10 taps");

void aout_init(aout_t *a)
{
    memset(a, 0, sizeof *a);
    a->agc_gain = 1.0f; a->agc_env = 0.0f; a->volume = 0.5f;
    a->w = 320;                          /* pre-fill 20 ms of silence: absorbs 204/205 jitter */
}

size_t aout_level(const aout_t *a) { return (a->w - a->r) % AOUT_FIFO; }

void aout_push(aout_t *a, const float *x, size_t n)
{
    /* simple speech AGC: fast attack, ~0.5 s release, target -10 dBFS, max +60 dB */
    const float target = 0.3f, attack = 0.05f, release = 0.0001f;
    for (size_t i = 0; i < n; ++i) {
        float m = fabsf(x[i]);
        a->agc_env += (m > a->agc_env ? attack : release) * (m - a->agc_env);
        float g = target / (a->agc_env + 1e-4f);
        if (g > 1000.0f) g = 1000.0f;
        a->agc_gain += 0.01f * (g - a->agc_gain);
        float y = a->agc_bypass ? x[i] : x[i] * a->agc_gain;
        if (y > 1.0f) y = 1.0f; else if (y < -1.0f) y = -1.0f;
        uint32_t next = (a->w + 1) % AOUT_FIFO;
        if (next == a->r) break;         /* full: drop (should not happen) */
        a->fifo[a->w] = y; a->w = next;
    }
}

void aout_render(aout_t *a, int16_t *lr, size_t frames)
{
    for (size_t i = 0; i < frames; ++i) {
        if (a->phase == 0) {
            float s = 0.0f;
            if (a->r != a->w) { s = a->fifo[a->r]; a->r = (a->r + 1) % AOUT_FIFO; } else a->underruns++;
            a->hpos = (a->hpos == 0) ? 9 : a->hpos - 1;
            a->hist[a->hpos] = s; a->hist[a->hpos + 10] = s;
        }
        const float *h = &a->hist[a->hpos];
        float y = 0.0f;
        for (int k = 0; k < 10; ++k) y += INTERP[a->phase + 10 * k] * h[k];
        y *= a->volume * 32767.0f;
        int16_t v = (int16_t)(y > 32767.0f ? 32767 : (y < -32768.0f ? -32768 : (int)y));
        lr[2 * i] = v; lr[2 * i + 1] = v;
        if (++a->phase == 10) a->phase = 0;
    }
}
