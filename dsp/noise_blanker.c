/* noise_blanker.c — see noise_blanker.h. */
#include "noise_blanker.h"
#include <string.h>

#define NB_AVG_ALPHA (1.0f / 2048.0f)               /* 12.8 ms at 160 kHz */
#define NB_WARM      2048

static const struct { int pre, post, interp; } k_cfg[NB_NCONFIG] = {
    { 2, 6, 0 }, { 4, 24, 0 }, { 2, 6, 1 }, { 4, 24, 1 },
};

void nb_init(nb_t *nb)
{
    memset(nb, 0, sizeof *nb);
    nb_set(nb, 0, 6.0f, 1);
}

void nb_set(nb_t *nb, int on, float thresh, int config)
{
    if (thresh < NB_THRESH_MIN) thresh = NB_THRESH_MIN;
    if (thresh > NB_THRESH_MAX) thresh = NB_THRESH_MAX;
    if (config < 1) config = 1;
    if (config > NB_NCONFIG) config = NB_NCONFIG;
    nb->on = on; nb->thresh = thresh; nb->th2 = thresh * thresh; nb->config = config;
    nb->pre = k_cfg[config - 1].pre; nb->post = k_cfg[config - 1].post;
    nb->interp = k_cfg[config - 1].interp;
}

static inline int16_t sat16(float v)
{
    v += v >= 0.0f ? 0.5f : -0.5f;
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)v;
}

void nb_process_iq16(nb_t *nb, int16_t *lr, size_t frames)
{
    int pos = nb->pos;
    for (size_t i = 0; i < frames; ++i) {
        const float q = lr[2 * i], in = lr[2 * i + 1];
        /* oldest sample leaves the delay line */
        float outr = nb->dr[pos], outi = nb->di[pos];
        int m = nb->mark[pos];

        /* detect on the newest sample */
        int mk = 0;
        if (nb->on) {
            const float p = in * in + q * q;
            const float trig = nb->th2 * nb->avg;
            if (nb->warm >= NB_WARM && p > trig) {
                if (nb->post_cnt == 0) nb->pulses++;
                mk = 1; nb->post_cnt = nb->post;
                for (int j = 1; j <= nb->pre; ++j) nb->mark[(pos - j + NB_DELAY) % NB_DELAY] = 1;
            } else if (nb->post_cnt > 0) { mk = 1; nb->post_cnt--; }
            nb->avg += NB_AVG_ALPHA * ((nb->warm >= NB_WARM && p > trig ? trig : p) - nb->avg);
            if (nb->warm < NB_WARM) nb->warm++;
        }
        nb->dr[pos] = in; nb->di[pos] = q; nb->mark[pos] = (uint8_t)mk;
        /* buffer, oldest first after the slot just written: pos+1 .. pos+D-1, pos */

        if (m && nb->on) {
            nb->blanked++;
            if (!nb->interp) { outr = 0.0f; outi = 0.0f; }
            else {
                if (nb->gap_left == 0) {
                    int k;
                    for (k = 1; k <= NB_DELAY; ++k) if (!nb->mark[(pos + k) % NB_DELAY]) break;
                    if (k <= NB_DELAY) {
                        int t = (pos + k) % NB_DELAY;
                        nb->sr = (nb->dr[t] - nb->last_r) / (float)(k + 1);
                        nb->si = (nb->di[t] - nb->last_i) / (float)(k + 1);
                        nb->ir = nb->last_r; nb->ii = nb->last_i;
                        nb->gap_left = k;
                    } else {                    /* burst longer than the look-ahead */
                        nb->sr = -nb->last_r / 8.0f; nb->si = -nb->last_i / 8.0f;
                        nb->ir = nb->last_r; nb->ii = nb->last_i;
                        nb->gap_left = 8;           /* ramp to zero, then re-scan */
                    }
                }
                nb->ir += nb->sr; nb->ii += nb->si; nb->gap_left--;
                outr = nb->ir; outi = nb->ii;
            }
        } else if (nb->gap_left > 0) {          /* planned gap but sample is good: stop */
            nb->gap_left = 0;
        }
        nb->last_r = outr; nb->last_i = outi;
        lr[2 * i] = sat16(outi);
        lr[2 * i + 1] = sat16(outr);
        if (++pos == NB_DELAY) pos = 0;
    }
    nb->pos = pos;
}
