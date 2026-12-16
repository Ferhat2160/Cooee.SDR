/* imet_rx.c — iMet-1-RS / iMet-4 radiosondes (see imet_rx.h). GPLv3. */
#include "imet_rx.h"
#include "afsk_uart.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FS 32000.0f
#define BUF 64

struct imet_rx {
    imet_cb_t cb; void *user;
    afsk_uart_t *u;
    uint8_t  buf[BUF]; int nb;          /* the last bytes (oldest first) */
    imet_frame_t ptu; uint32_t ptu_at; bool ptu_ok;
    imet_frame_t gps; uint32_t gps_at; bool gps_wait;   /* a GPS frame waiting for its PTU */
    bool     have_prev; float prev_alt; int prev_tod;
    uint32_t now;
    imet_stats_t st;
};

uint16_t imet_crc16(const uint8_t *d, size_t n)
{
    uint16_t c = 0x1D0F;
    for (size_t i = 0; i < n; ++i) {
        c ^= (uint16_t)(d[i] << 8);
        for (int b = 0; b < 8; ++b) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}

static uint16_t u16le(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static float f32le(const uint8_t *p) { uint32_t v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; float f; memcpy(&f, &v, 4); return f; }

static void report(imet_rx_t *rx, imet_frame_t *f, const imet_frame_t *ptu)
{
    if (ptu) {
        f->have_ptu = true; f->frame = ptu->frame; f->temp_c = ptu->temp_c; f->rh = ptu->rh;
        f->press_hpa = ptu->press_hpa; f->batt_v = ptu->batt_v;
    }
    f->freq_offset_hz = rx->u ? afsk_uart_freq_offset_hz(rx->u) : 0.0f;
    if (rx->cb) rx->cb(f, rx->user);
}

static const uint32_t PAIR = (uint32_t)(0.6f * FS);     /* PTU and GPS of one frame: within 0.6 s */

static void packet(imet_rx_t *rx, const uint8_t *p, uint8_t id)
{
    if (id == 0x01 || id == 0x04) {
        imet_frame_t *f = &rx->ptu;
        f->frame = u16le(p + 2);
        f->press_hpa = (float)((uint32_t)p[4] | (uint32_t)p[5] << 8 | (uint32_t)p[6] << 16) / 100.0f;
        f->temp_c = (float)(int16_t)u16le(p + 7) / 100.0f;
        f->rh = (float)u16le(p + 9) / 100.0f;
        f->batt_v = p[11] / 10.0f;
        rx->st.ptu++;
        if (rx->gps_wait && rx->now - rx->gps_at < PAIR) {          /* iMet-4: GPS first */
            rx->gps_wait = false; rx->ptu_ok = false;
            report(rx, &rx->gps, f);
            return;
        }
        rx->ptu_at = rx->now; rx->ptu_ok = true;
        return;
    }
    /* GPS / eGPS */
    rx->st.gps++;
    if (rx->gps_wait) { rx->gps_wait = false; report(rx, &rx->gps, NULL); }   /* its PTU never came */
    imet_frame_t f;
    memset(&f, 0, sizeof f);
    float lat = f32le(p + 2), lon = f32le(p + 6);
    if (!(fabsf(lat) <= 90.0f && fabsf(lon) <= 180.0f)) return;
    f.lat = lat; f.lon = lon;
    f.alt_m = (float)u16le(p + 10) - 5000.0f;
    f.sats = p[12];
    f.fix = f.sats > 0;
    const uint8_t *tm = p + (id == 0x05 ? 25 : 13);
    f.hour = tm[0]; f.min = tm[1]; f.sec = tm[2];
    int tod = f.hour * 3600 + f.min * 60 + f.sec;
    if (!f.fix) {
        rx->have_prev = false;
    } else if (id == 0x05) {
        float ve = f32le(p + 13), vn = f32le(p + 17), vu = f32le(p + 21);
        f.vel_h = sqrtf(ve * ve + vn * vn);
        f.heading = atan2f(ve, vn) * (float)(180.0 / M_PI);
        if (f.heading < 0) f.heading += 360.0f;
        f.climb = vu;
    } else if (rx->have_prev) {
        int dt = tod - rx->prev_tod;
        if (dt < 0) dt += 86400;
        if (dt > 0 && dt <= 30) f.climb = (f.alt_m - rx->prev_alt) / (float)dt;
    }
    if (f.fix) { rx->have_prev = true; rx->prev_alt = f.alt_m; rx->prev_tod = tod; }
    if (rx->ptu_ok && rx->now - rx->ptu_at < PAIR) {                 /* iMet-1: PTU first */
        rx->ptu_ok = false;
        report(rx, &f, &rx->ptu);
        return;
    }
    rx->gps = f; rx->gps_at = rx->now; rx->gps_wait = true;
}

void imet_rx_push_byte(imet_rx_t *rx, uint8_t b, uint32_t sample)
{
    rx->now = sample;
    if (rx->gps_wait && rx->now - rx->gps_at >= PAIR) { rx->gps_wait = false; report(rx, &rx->gps, NULL); }
    if (rx->nb == BUF) { memmove(rx->buf, rx->buf + 1, BUF - 1); rx->nb--; }
    rx->buf[rx->nb++] = b;
    static const struct { uint8_t id, len; } P[] = { { 0x01, 14 }, { 0x04, 20 }, { 0x02, 18 }, { 0x05, 30 } };
    for (unsigned k = 0; k < sizeof P / sizeof P[0]; ++k) {
        int L = P[k].len;
        if (rx->nb < L) continue;
        const uint8_t *p = rx->buf + rx->nb - L;
        if (p[0] != 0x01 || p[1] != P[k].id) continue;
        if (imet_crc16(p, (size_t)L - 2) != (uint16_t)(p[L - 2] << 8 | p[L - 1])) { rx->st.crc_fail++; continue; }
        packet(rx, p, P[k].id);
        rx->nb = 0;                                      /* consumed */
        return;
    }
}

static void on_byte(uint8_t b, uint32_t sample, void *user) { imet_rx_t *rx = user; rx->st.bytes++; imet_rx_push_byte(rx, b, sample); }

size_t imet_rx_state_size(void) { return sizeof(struct imet_rx) + afsk_uart_state_size(FS, 1200.0f); }

imet_rx_t *imet_rx_create(float fs, imet_cb_t cb, void *user)
{
    imet_rx_t *rx = calloc(1, sizeof *rx);
    if (!rx) return NULL;
    rx->cb = cb; rx->user = user;
    rx->u = afsk_uart_create(fs, 1200.0f, 1200.0f, 2200.0f, on_byte, rx);
    if (!rx->u) { free(rx); return NULL; }
    return rx;
}

void imet_rx_destroy(imet_rx_t *rx) { if (rx) { afsk_uart_destroy(rx->u); free(rx); } }
void imet_rx_reset(imet_rx_t *rx) { afsk_uart_reset(rx->u); rx->nb = 0; rx->ptu_ok = false; rx->gps_wait = false; rx->have_prev = false; }
void imet_rx_process(imet_rx_t *rx, const int16_t *iq, size_t n) { afsk_uart_process(rx->u, iq, n); }

void imet_rx_get_stats(const imet_rx_t *rx, imet_stats_t *st)
{
    *st = rx->st;
    afsk_uart_stats_t u; afsk_uart_get_stats(rx->u, &u);
    st->framing_errors = u.framing_errors;
}
