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
    float next;                          /* samples to the next bit decision */
    int   bit;                           /* 0 start, 1..8 data, 9 stop */
    uint8_t byte;
    uint32_t n, start_n;
    afsk_uart_stats_t st;
};

size_t afsk_uart_state_size(float fs, float baud)
{
    int nbox = (int)lrintf(fs / baud);
    return sizeof(struct afsk_uart) + 4u * (size_t)nbox * sizeof(float);
}

afsk_uart_t *afsk_uart_create(float fs, float baud, float mark_hz, float space_hz, afsk_byte_cb_t cb, void *user)
{
    int nbox = (int)lrintf(fs / baud);
    afsk_uart_t *u = calloc(1, afsk_uart_state_size(fs, baud));
    if (!u) return NULL;
    u->cb = cb; u->user = user;
    u->fs = fs; u->sps = fs / baud; u->nbox = nbox;
    u->box = (float *)(u + 1);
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
    u->state = 0; u->dprev = 1;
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

static void uart_bit(afsk_uart_t *u, int b)
{
    if (u->bit == 0) {
        if (b) { u->state = 0; return; }                 /* a glitch, not a start bit */
    } else if (u->bit <= 8) {
        u->byte = (uint8_t)(u->byte >> 1 | (b ? 0x80 : 0));
    } else {
        u->state = 0;
        if (!b) { u->st.framing_errors++; return; }
        u->st.bytes++;
        if (u->cb) u->cb(u->byte, u->start_n, u->user);
        return;
    }
    u->bit++;
    u->next += u->sps;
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
                u->state = 1; u->bit = 0; u->byte = 0; u->next = 0.5f * u->sps;
                u->start_n = u->n;
            }
        } else if ((u->next -= 1.0f) <= 0) {
            uart_bit(u, d >= 0);
        }
        u->dprev = d;
    }
}
