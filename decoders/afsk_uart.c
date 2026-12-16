/* afsk_uart.c — AFSK over FM, 8N1 bytes (see afsk_uart.h). GPLv3. */
#include "afsk_uart.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct afsk_uart {
    afsk_byte_cb_t cb; void *user;
    float fs, sps;                       /* samples per bit */
    int   nbox;                          /* boxcar length (samples) */
    float pre, pim;                      /* previous sample (discriminator) */
    float hp_x, hp_y, hp_a, dc;          /* DC removal; dc = its running estimate */
    float wm_c, wm_s, ws_c, ws_s;        /* tone oscillators (cos, sin), rotated per sample */
    float rm_c, rm_s, rs_c, rs_s;        /* per-sample rotation */
    int   renorm;
    float *box;                          /* 4 x nbox: mark re/im, space re/im products */
    int   bpos;
    float smr, smi, ssr, ssi;            /* boxcar sums */
    float dprev;
    /* UART */
    int   state;                         /* 0 idle (waiting for an edge), 1 receiving */
    float *dl;                           /* decision values since the start edge */
    int   nd, ndl;                       /* held, capacity (to the last stop-bit read, 9.9 bits) */
    float phase;                         /* mean best sampling point, bits after the nominal one */
    uint32_t n, start_n, start_n_byte;
    afsk_uart_stats_t st;
};

size_t afsk_uart_state_size(float fs, float baud)
{
    int nbox = (int)lrintf(fs / baud);
    int ndl = (int)ceilf(9.9f * fs / baud) + 2;
    return sizeof(struct afsk_uart) + (4u * (size_t)nbox + (size_t)ndl) * sizeof(float);
}

afsk_uart_t *afsk_uart_create(float fs, float baud, float mark_hz, float space_hz, afsk_byte_cb_t cb, void *user)
{
    int nbox = (int)lrintf(fs / baud);
    afsk_uart_t *u = calloc(1, afsk_uart_state_size(fs, baud));
    if (!u) return NULL;
    u->cb = cb; u->user = user;
    u->fs = fs; u->sps = fs / baud; u->nbox = nbox;
    u->box = (float *)(u + 1);
    u->dl = u->box + 4 * nbox;
    u->ndl = (int)ceilf(9.9f * fs / baud) + 2;
    u->hp_a = expf(-2.0f * (float)M_PI * 300.0f / fs);
    u->rm_c = cosf(2.0f * (float)M_PI * mark_hz / fs);  u->rm_s = sinf(2.0f * (float)M_PI * mark_hz / fs);
    u->rs_c = cosf(2.0f * (float)M_PI * space_hz / fs); u->rs_s = sinf(2.0f * (float)M_PI * space_hz / fs);
    afsk_uart_reset(u);
    return u;
}

void afsk_uart_destroy(afsk_uart_t *u) { free(u); }

void afsk_uart_reset(afsk_uart_t *u)
{
    memset(u->box, 0, 4u * (size_t)u->nbox * sizeof(float));
    u->bpos = 0; u->smr = u->smi = u->ssr = u->ssi = 0;
    u->wm_c = u->ws_c = 1; u->wm_s = u->ws_s = 0; u->renorm = 0;
    u->hp_x = u->hp_y = 0; u->dc = 0; u->pre = 1; u->pim = 0;
    u->state = 0; u->dprev = 1; u->nd = 0; u->phase = 0;
}

float afsk_uart_freq_offset_hz(const afsk_uart_t *u) { return u->dc; }
void afsk_uart_get_stats(const afsk_uart_t *u, afsk_uart_stats_t *st) { *st = u->st; }

static float fast_atan2(float y, float x)
{
    float ax = fabsf(x), ay = fabsf(y), mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
    if (mx == 0) return 0;
    float z = mn / mx, z2 = z * z;
    float r = z * (0.99997726f + z2 * (-0.33262347f + z2 * (0.19354346f + z2 * (-0.11643287f + z2 * (0.05265332f + z2 * -0.01172120f)))));
    if (ay > ax) r = 1.57079633f - r;
    if (x < 0) r = 3.14159265f - r;
    return y < 0 ? -r : r;
}

/* A byte's decision values are in dl[0..nd): dl[0] is the start edge's zero crossing.
 * Nominally bit k (0 start, 1..8 data, 9 stop) is read (k + 0.5) bits after it. The
 * edge can be a fifth of a bit early or late (filtered audio, tones that differ in level
 * or switch at a cycle boundary), so the byte is read at the phase, within +-0.4 bit,
 * where the bits are surest (largest sum of |d|), pulled toward the mean phase of the
 * bytes before it. */
static float byte_at(const afsk_uart_t *u, float ph, uint8_t *out, int *ok)
{
    float s = 0; uint8_t b = 0; int good = 1;
    *out = 0; *ok = 0;
    for (int k = 0; k < 10; ++k) {
        float t = (k + 0.5f + ph) * u->sps;
        int i = (int)t; float fr = t - (float)i;
        if (i + 1 >= u->nd) return -1e9f;
        float d = u->dl[i] + fr * (u->dl[i + 1] - u->dl[i]);
        s += fabsf(d);
        if (k == 0) good &= d < 0;
        else if (k == 9) good &= d >= 0;
        else b = (uint8_t)(b >> 1 | (d >= 0 ? 0x80 : 0));
    }
    *out = b; *ok = good;
    return s;
}

static void uart_byte(afsk_uart_t *u)
{
    const float step = 1.0f / u->sps;                     /* one sample */
    float best = -1e9f, bph = 0; uint8_t bb = 0; int bok = 0;
    for (float ph = -0.4f; ph <= 0.4001f; ph += step) {
        uint8_t b; int ok;
        float sc = byte_at(u, ph, &b, &ok) - 2.0f * fabsf(ph - u->phase);   /* prior: the mean phase */
        if (ok > bok || (ok == bok && sc > best)) { best = sc; bph = ph; bb = b; bok = ok; }  /* framed first */
    }
    /* back-to-back bytes: the next start edge (10 bits on) can already be in the buffer */
    int e = 0;
    for (int i = (int)(9.5f * u->sps); i < u->nd; ++i)
        if (u->dl[i - 1] >= 0 && u->dl[i] < 0) { e = i; break; }
    u->state = 0;
    if (e) {
        u->nd -= e;
        memmove(u->dl, u->dl + e, (size_t)u->nd * sizeof(float));
        u->state = 1;
        u->start_n = u->n - (uint32_t)(u->nd - 1);
    }
    if (!bok) { u->st.framing_errors++; return; }
    u->phase += 0.1f * (bph - u->phase);
    u->st.bytes++;
    if (u->cb) u->cb(bb, u->start_n_byte, u->user);
}

void afsk_uart_process(afsk_uart_t *u, const int16_t *iq, size_t n)
{
    const float K = u->fs / (2.0f * (float)M_PI);
    for (size_t i = 0; i < n; ++i) {
        u->st.samples++; u->n++;
        float re = iq[2 * i], im = iq[2 * i + 1];
        float dr = re * u->pre + im * u->pim, di = im * u->pre - re * u->pim;
        u->pre = re; u->pim = im;
        float f = fast_atan2(di, dr) * K;                /* Hz */
        float y = u->hp_a * (u->hp_y + f - u->hp_x);     /* DC removal */
        u->hp_x = f; u->hp_y = y;
        u->dc += 0.001f * (f - u->dc);
        /* tone oscillators */
        float t = u->wm_c * u->rm_c - u->wm_s * u->rm_s; u->wm_s = u->wm_s * u->rm_c + u->wm_c * u->rm_s; u->wm_c = t;
        t = u->ws_c * u->rs_c - u->ws_s * u->rs_s; u->ws_s = u->ws_s * u->rs_c + u->ws_c * u->rs_s; u->ws_c = t;
        if (++u->renorm == 1024) {
            u->renorm = 0;
            float g = 1.0f / sqrtf(u->wm_c * u->wm_c + u->wm_s * u->wm_s); u->wm_c *= g; u->wm_s *= g;
            g = 1.0f / sqrtf(u->ws_c * u->ws_c + u->ws_s * u->ws_s); u->ws_c *= g; u->ws_s *= g;
        }
        float mr = y * u->wm_c, mi = y * u->wm_s, sr = y * u->ws_c, si = y * u->ws_s;
        float *b = u->box + 4 * u->bpos;
        u->smr += mr - b[0]; u->smi += mi - b[1]; u->ssr += sr - b[2]; u->ssi += si - b[3];
        b[0] = mr; b[1] = mi; b[2] = sr; b[3] = si;
        if (++u->bpos == u->nbox) u->bpos = 0;
        float em = u->smr * u->smr + u->smi * u->smi, es = u->ssr * u->ssr + u->ssi * u->ssi;
        float d = (em - es) / (em + es + 1e-3f);
        if (u->state == 0) {
            if (u->dprev >= 0 && d < 0) {                /* mark -> space: a start bit */
                u->state = 1; u->nd = 0;
                u->start_n = u->n;
            }
        }
        if (u->state == 1) {
            u->dl[u->nd++] = d;
            if (u->nd == u->ndl) { u->start_n_byte = u->start_n; uart_byte(u); }
        }
        u->dprev = d;
    }
}
