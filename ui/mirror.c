/* mirror.c — see mirror.h */
#include "mirror.h"
#include "ili9488.h"
#include <string.h>


#define SYNC0 0xC5
#define SYNC1 0x5D
#define HDR   5u                        /* sync, sync, type, len */
#define WAIT_MS   50u                   /* longest wait for room, per frame */
#define RESYNC_MS 1000u                 /* at most one whole-screen resend per second after a loss */
#define barrier() __sync_synchronize()

static const mirror_port_t *s_port;
static uint8_t *s_ring;
static uint32_t s_mask;
static volatile uint32_t s_wr, s_rd;    /* producer: main loop; consumer: USB pump */
static volatile bool     s_active;      /* PC has the port open */
static volatile uint32_t s_open_seq;    /* bumped by the pump on open / hello */
static uint32_t s_open_seen;
static bool     s_lost;                 /* a frame was dropped: PC copy is stale */
static bool     s_paused;
static uint32_t s_last_full;
static uint32_t s_bytes, s_resyncs, s_wait_ms;

/* the scrolled region (waterfall) */
static struct { int x, y, w, h; bool valid; } s_reg;

/* input from the PC: SPSC queues, pump -> main loop */
typedef struct { int16_t x, y; uint8_t down; } touch_ev_t;
#define TQ 16u
static touch_ev_t s_tq[TQ];
static volatile uint32_t s_tq_w, s_tq_r;
static touch_ev_t s_touch;              /* main loop's current browser touch */
static touch_ev_t s_last_q;             /* last touch event queued (pump side) */
#define BQ 8u
static uint8_t s_bq[BQ][2];
static volatile uint32_t s_bq_w, s_bq_r;
#define WQ 8u
static struct { int16_t x, y; int8_t d; } s_wq[WQ];
static volatile uint32_t s_wq_w, s_wq_r;
static volatile int32_t s_tune_in, s_vol_in;   /* running sums, pump side */
static volatile bool    s_spk_mute;            /* page: radio speaker off */
static int32_t s_tune_seen, s_vol_seen;
/* frame parser (pump side) */
static uint8_t  s_pin[16];
static uint32_t s_pn, s_plen;

static void tap(int x, int y, int w, int h, const uint8_t *rgb) { mirror_strip(x, y, w, h, rgb); }

void mirror_init(uint8_t *ring, uint32_t size_pow2, const mirror_port_t *port)
{
    s_ring = ring; s_mask = size_pow2 - 1u; s_port = port;
    s_wr = s_rd = 0; s_active = false; s_open_seq = s_open_seen = 0;
    s_lost = false; s_paused = false; s_reg.valid = false;
    s_tq_w = s_tq_r = 0; s_bq_w = s_bq_r = 0; s_wq_w = s_wq_r = 0; s_tune_in = s_vol_in = 0; s_tune_seen = s_vol_seen = 0;
    s_spk_mute = false;
    memset(&s_touch, 0, sizeof s_touch); memset(&s_last_q, 0, sizeof s_last_q);
    s_pn = 0; s_bytes = s_resyncs = s_wait_ms = 0;
    gfx_tap = tap;
}

/* ------------------------------------------------------------ pump side */

void mirror_open(void)
{
    s_rd = s_wr;                        /* drop whole frames still queued (consumer side may) */
    s_spk_mute = false;                 /* a new page session starts with the speaker on */
    barrier();
    s_active = true;
    s_open_seq++;
}

static void queue_touch(touch_ev_t e)
{
    if (s_tq_w - s_tq_r >= TQ) return;
    s_tq[s_tq_w % TQ] = e;
    barrier(); s_tq_w++;
    s_last_q = e;
}

void mirror_close(void)
{
    s_active = false; s_pn = 0; s_spk_mute = false;
    if (s_last_q.down) { touch_ev_t up = s_last_q; up.down = 0; queue_touch(up); }   /* never leave a press held */
}

static void handle(uint8_t type, const uint8_t *p, uint32_t n)
{
    switch (type) {
    case 'H': mirror_open(); break;
    case 'T':
        if (n >= 5) {
            touch_ev_t e = { (int16_t)(p[0] | p[1] << 8), (int16_t)(p[2] | p[3] << 8), (uint8_t)(p[4] ? 1 : 0) };
            /* keep the last slot for a release, so a full queue never loses one */
            if (e.down && s_tq_w - s_tq_r >= TQ - 1u) break;
            queue_touch(e);
        }
        break;
    case 'E':
        if (n >= 2) { s_tune_in += (int8_t)p[0]; s_vol_in += (int8_t)p[1]; }
        break;
    case 'B':
        if (n >= 2 && p[0] >= 1 && p[0] <= 3 && s_bq_w - s_bq_r < BQ) {
            s_bq[s_bq_w % BQ][0] = p[0]; s_bq[s_bq_w % BQ][1] = p[1] ? 1 : 0;
            barrier(); s_bq_w++;
        }
        break;
    case 'W':
        if (n >= 5 && p[4]) {
            int16_t x = (int16_t)(p[0] | p[1] << 8), y = (int16_t)(p[2] | p[3] << 8);
            if (s_wq_w - s_wq_r >= WQ) break;
            s_wq[s_wq_w % WQ].x = x; s_wq[s_wq_w % WQ].y = y; s_wq[s_wq_w % WQ].d = (int8_t)p[4];
            barrier(); s_wq_w++;
        }
        break;
    case 'M':
        if (n >= 1) s_spk_mute = p[0] != 0;
        break;
    default: break;
    }
}

void mirror_in(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t b = p[i];
        if (s_pn == 0) { if (b == SYNC0) s_pin[s_pn++] = b; continue; }
        if (s_pn == 1) { if (b == SYNC1) s_pin[s_pn++] = b; else s_pn = (b == SYNC0); continue; }
        if (s_pn < HDR) {
            s_pin[s_pn++] = b;
            if (s_pn == HDR) {
                s_plen = (uint32_t)s_pin[3] | (uint32_t)s_pin[4] << 8;
                if (s_plen > sizeof s_pin - HDR) { s_pn = 0; continue; }     /* not ours: resync */
                if (s_plen == 0) { handle(s_pin[2], NULL, 0); s_pn = 0; }
            }
            continue;
        }
        s_pin[s_pn++] = b;
        if (s_pn == HDR + s_plen) { handle(s_pin[2], s_pin + HDR, s_plen); s_pn = 0; }
    }
}

uint32_t mirror_out(uint8_t *dst, uint32_t max)
{
    uint32_t rd = s_rd, avail = s_wr - rd;
    barrier();
    if (avail > max) avail = max;
    for (uint32_t i = 0; i < avail; ++i) dst[i] = s_ring[(rd + i) & s_mask];
    barrier();
    s_rd = rd + avail;
    return avail;
}

/* ------------------------------------------------------------ main loop side */

bool mirror_active(void) { return s_active; }

static uint32_t used(void) { return s_wr - s_rd; }

/* room for `need` bytes: wait for the PC (USB drains the ring from its interrupt)
 * unless a frame has already been lost, then the next resync catches up */
static bool reserve(uint32_t need)
{
    if (!s_active || s_lost || !s_ring) return false;
    if (need > s_mask + 1u) { s_lost = true; s_reg.valid = false; return false; }
    if (s_mask + 1u - used() >= need) return true;
    uint32_t t0 = s_port->millis();
    for (;;) {
        if (s_port->idle) s_port->idle();
        if (!s_active) return false;
        if (s_mask + 1u - used() >= need) { s_wait_ms += s_port->millis() - t0; return true; }
        if (s_port->millis() - t0 >= WAIT_MS) break;
    }
    s_wait_ms += WAIT_MS;
    s_lost = true; s_reg.valid = false;
    return false;
}

static inline void put(uint32_t *w, uint8_t b) { s_ring[(*w)++ & s_mask] = b; }
static inline void put16(uint32_t *w, int v) { put(w, (uint8_t)v); put(w, (uint8_t)(v >> 8)); }

static void begin(uint32_t *w, uint8_t type) { *w = s_wr; put(w, SYNC0); put(w, SYNC1); put(w, type); put(w, 0); put(w, 0); }

static void commit(uint32_t w)
{
    uint32_t len = w - s_wr - HDR;
    s_ring[(s_wr + 3u) & s_mask] = (uint8_t)len;
    s_ring[(s_wr + 4u) & s_mask] = (uint8_t)(len >> 8);
    barrier();
    s_bytes += w - s_wr;
    s_wr = w;
}

static void touched(int x, int y, int w, int h)
{
    if (s_reg.valid && x < s_reg.x + s_reg.w && s_reg.x < x + w && y < s_reg.y + s_reg.h && s_reg.y < y + h)
        s_reg.valid = false;
}

bool mirror_poll(void)
{
    uint32_t seq = s_open_seq;
    if (seq != s_open_seen) {
        s_lost = false; s_reg.valid = false;
        const char *rev = s_port && s_port->rev ? s_port->rev : "";
        size_t n = strlen(rev); if (n > 40) n = 40;
        if (!reserve(HDR + 5u + n)) { s_lost = false; return false; }   /* try again next poll */
        s_open_seen = seq;
        uint32_t w; begin(&w, 'H');
        put(&w, MIRROR_VERSION); put16(&w, LCD_W); put16(&w, LCD_H);
        for (size_t i = 0; i < n; ++i) put(&w, (uint8_t)rev[i]);
        commit(w);
        s_last_full = s_port->millis();
        return true;
    }
    if (s_active && s_lost && used() <= (s_mask + 1u) / 4u && s_port->millis() - s_last_full >= RESYNC_MS) {
        s_lost = false; s_reg.valid = false;
        s_last_full = s_port->millis(); s_resyncs++;
        return true;
    }
    return false;
}

static inline uint16_t rgb565(const uint8_t *p)
{
#ifdef LCD_SWAP_RB
    uint8_t r = p[2], g = p[1], b = p[0];
#else
    uint8_t r = p[0], g = p[1], b = p[2];
#endif
    return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

/* RLE frame for w*h RGB888 pixels; the caller has reserved the worst case */
static void encode(int x, int y, int w, int h, const uint8_t *rgb)
{
    uint32_t wp; begin(&wp, 'R');
    put16(&wp, x); put16(&wp, y); put16(&wp, w); put16(&wp, h);
    const int n = w * h;
    int i = 0;
    while (i < n) {
        uint16_t c = rgb565(rgb + 3 * i);
        int r = 1;
        while (i + r < n && r < 129 && rgb565(rgb + 3 * (i + r)) == c) r++;
        if (r >= 2) { put(&wp, (uint8_t)(0x80 + r - 2)); put16(&wp, c); i += r; continue; }
        /* literal: up to 128 pixels, stopping where a run of 2 starts */
        int k = 1;
        while (i + k < n && k < 128) {
            if (i + k + 1 < n && rgb565(rgb + 3 * (i + k)) == rgb565(rgb + 3 * (i + k + 1))) break;
            k++;
        }
        put(&wp, (uint8_t)(k - 1));
        for (int j = 0; j < k; ++j) put16(&wp, rgb565(rgb + 3 * (i + j)));
        i += k;
    }
    commit(wp);
}

static uint32_t worst(int npix) { return HDR + 8u + 2u * (uint32_t)npix + ((uint32_t)npix + 127u) / 128u; }

void mirror_strip(int x, int y, int w, int h, const uint8_t *rgb)
{
    if (s_paused || !s_active) return;
    touched(x, y, w, h);
    if (!reserve(worst(w * h))) return;
    encode(x, y, w, h, rgb);
}

void mirror_rows(int x, int y, int w, int h, gfx_row_fn fn, void *ctx)
{
    MIRROR_RAM_SECTION static uint8_t row[LCD_W * 3 * 4];
    if (!s_active || w <= 0 || w > LCD_W) return;
    const int per = 4;
    for (int r = 0; r < h; r += per) {
        int n = h - r < per ? h - r : per;
        for (int k = 0; k < n; ++k) fn(r + k, row + (size_t)k * w * 3, w, ctx);
        if (!reserve(worst(w * n))) return;
        encode(x, y + r, w, n, row);
    }
}

void mirror_scroll(int x, int y, int w, int h, int dy)
{
    if (!s_active || !reserve(HDR + 10u)) return;
    uint32_t wp; begin(&wp, 'S');
    put16(&wp, x); put16(&wp, y); put16(&wp, w); put16(&wp, h); put16(&wp, dy);
    commit(wp);
}

void mirror_pause(bool on) { s_paused = on; }

bool mirror_region_valid(int x, int y, int w, int h)
{
    return s_active && !s_lost && s_reg.valid && s_reg.x == x && s_reg.y == y && s_reg.w == w && s_reg.h == h;
}

void mirror_region_set(int x, int y, int w, int h)
{
    s_reg.x = x; s_reg.y = y; s_reg.w = w; s_reg.h = h;
    s_reg.valid = s_active && !s_lost;
}

/* ------------------------------------------------------------ input (main loop) */

bool mirror_touch(int *x, int *y, bool *down)
{
    bool was = s_touch.down, moved = false;
    while (s_tq_r != s_tq_w) {
        barrier();
        touch_ev_t e = s_tq[s_tq_r % TQ];
        if (moved && e.down != s_touch.down) break;       /* one press/release per poll */
        if (e.down != s_touch.down) moved = true;
        s_touch = e;
        barrier(); s_tq_r++;
    }
    if (!s_touch.down && !was) return false;
    *x = s_touch.x; *y = s_touch.y; *down = s_touch.down;
    return true;
}

void mirror_knobs(int *tune, int *vol)
{
    int32_t t = s_tune_in, v = s_vol_in;
    *tune = (int)(t - s_tune_seen); *vol = (int)(v - s_vol_seen);
    s_tune_seen = t; s_vol_seen = v;
}

bool mirror_button(int *knob, bool *long_press)
{
    if (s_bq_r == s_bq_w) return false;
    barrier();
    *knob = s_bq[s_bq_r % BQ][0]; *long_press = s_bq[s_bq_r % BQ][1];
    barrier(); s_bq_r++;
    return true;
}

bool mirror_wheel(int *x, int *y, int *detents)
{
    if (s_wq_r == s_wq_w) return false;
    barrier();
    *x = s_wq[s_wq_r % WQ].x; *y = s_wq[s_wq_r % WQ].y; *detents = s_wq[s_wq_r % WQ].d;
    barrier(); s_wq_r++;
    return true;
}

bool mirror_speaker_muted(void) { return s_active && s_spk_mute; }

void mirror_stats(uint32_t *bytes, uint32_t *resyncs, uint32_t *wait_ms)
{
    *bytes = s_bytes; *resyncs = s_resyncs; *wait_ms = s_wait_ms;
}
