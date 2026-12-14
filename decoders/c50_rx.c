/* c50_rx.c — Meteolabor SRS-C50 radiosondes (see c50_rx.h). GPLv3. */
#include "c50_rx.h"
#include "afsk_uart.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FS 32000.0f

enum { V_DATE, V_TIME, V_LAT, V_LON, V_SN, V_T, V_RH, V_N };

struct c50_rx {
    c50_cb_t cb; void *user;
    afsk_uart_t *u;
    uint8_t  w[9]; int nw;
    uint32_t val[V_N], at[V_N]; bool got[V_N];
    bool     have_prev; float prev_alt; uint32_t prev_at;
    c50_stats_t st;
};

uint16_t c50_check(const uint8_t *d)
{
    unsigned s1 = 0, s2 = 0;
    for (int i = 0; i < 5; ++i) { s1 += d[i]; s2 += (unsigned)(5 - i) * d[i]; }
    return (uint16_t)((s1 & 0xFF) << 8 | (~s2 & 0xFF));
}

static double nmea(int32_t v)                       /* (D)DDMM.mmmmm x 1e5 -> degrees */
{
    int32_t a = v < 0 ? -v : v, deg = a / 10000000;
    double d = deg + (a - deg * 10000000) / 1e5 / 60.0;
    return v < 0 ? -d : d;
}

static bool fresh(const c50_rx_t *rx, int k, uint32_t now) { return rx->got[k] && now - rx->at[k] < (uint32_t)(0.6f * FS); }

static void value(c50_rx_t *rx, uint8_t id, uint32_t v, uint32_t now)
{
    int k = id == 0x14 ? V_DATE : id == 0x15 ? V_TIME : id == 0x16 ? V_LAT : id == 0x17 ? V_LON :
            id == 0x64 ? V_SN : id == 0x03 ? V_T : id == 0x10 ? V_RH : -1;
    if (k >= 0) { rx->val[k] = v; rx->at[k] = now; rx->got[k] = true; return; }
    if (id != 0x18) return;
    c50_frame_t f;
    memset(&f, 0, sizeof f);
    f.alt_m = (float)(int32_t)v / 10.0f;
    if (fresh(rx, V_LAT, now) && fresh(rx, V_LON, now)) {
        f.have_pos = true; f.lat = nmea((int32_t)rx->val[V_LAT]); f.lon = nmea((int32_t)rx->val[V_LON]);
    }
    if (rx->got[V_SN]) { f.have_serial = true; f.serial = rx->val[V_SN]; }
    if (fresh(rx, V_TIME, now)) { uint32_t t = rx->val[V_TIME]; f.have_time = true; f.hour = (int)(t / 10000); f.min = (int)(t / 100 % 100); f.sec = (int)(t % 100); }
    if (fresh(rx, V_DATE, now)) { uint32_t d = rx->val[V_DATE]; f.have_date = true; f.day = (int)(d / 10000); f.month = (int)(d / 100 % 100); f.year = 2000 + (int)(d % 100); }
    if (fresh(rx, V_T, now)) { float t; memcpy(&t, &rx->val[V_T], 4); if (t > -273.0f && t < 100.0f) { f.have_temp = true; f.temp_c = t; } }
    if (fresh(rx, V_RH, now)) { float h; memcpy(&h, &rx->val[V_RH], 4); if (h > -0.5f && h < 110.0f) { f.have_rh = true; f.rh = h; } }
    if (rx->have_prev) {
        float dt = (float)(now - rx->prev_at) / FS;
        if (dt > 0.3f && dt < 30.0f) f.climb = (f.alt_m - rx->prev_alt) / dt;
    }
    rx->have_prev = true; rx->prev_alt = f.alt_m; rx->prev_at = now;
    f.freq_offset_hz = rx->u ? afsk_uart_freq_offset_hz(rx->u) : 0.0f;
    if (rx->cb) rx->cb(&f, rx->user);
}

void c50_rx_push_byte(c50_rx_t *rx, uint8_t b, uint32_t sample)
{
    if (rx->nw == 9) { memmove(rx->w, rx->w + 1, 8); rx->nw = 8; }
    rx->w[rx->nw++] = b;
    if (rx->nw < 9 || rx->w[0] != 0x00 || rx->w[1] != 0xFF) return;
    if (c50_check(rx->w + 2) != (uint16_t)(rx->w[7] << 8 | rx->w[8])) { rx->st.check_fail++; return; }
    rx->st.packets++;
    uint32_t v = (uint32_t)rx->w[3] << 24 | (uint32_t)rx->w[4] << 16 | (uint32_t)rx->w[5] << 8 | rx->w[6];
    uint8_t id = rx->w[2];
    rx->nw = 0;
    value(rx, id, v, sample);
}

static void on_byte(uint8_t b, uint32_t sample, void *user) { c50_rx_t *rx = user; rx->st.bytes++; c50_rx_push_byte(rx, b, sample); }

size_t c50_rx_state_size(void) { return sizeof(struct c50_rx) + afsk_uart_state_size(FS, 2400.0f); }

c50_rx_t *c50_rx_create(float fs, c50_cb_t cb, void *user)
{
    c50_rx_t *rx = calloc(1, sizeof *rx);
    if (!rx) return NULL;
    rx->cb = cb; rx->user = user;
    rx->u = afsk_uart_create(fs, 2400.0f, 3000.0f, 4800.0f, on_byte, rx);
    if (!rx->u) { free(rx); return NULL; }
    return rx;
}

void c50_rx_destroy(c50_rx_t *rx) { if (rx) { afsk_uart_destroy(rx->u); free(rx); } }
void c50_rx_reset(c50_rx_t *rx) { afsk_uart_reset(rx->u); rx->nw = 0; memset(rx->got, 0, sizeof rx->got); rx->have_prev = false; }
void c50_rx_process(c50_rx_t *rx, const int16_t *iq, size_t n) { afsk_uart_process(rx->u, iq, n); }

void c50_rx_get_stats(const c50_rx_t *rx, c50_stats_t *st)
{
    *st = rx->st;
    afsk_uart_stats_t u; afsk_uart_get_stats(rx->u, &u);
    st->framing_errors = u.framing_errors;
}
