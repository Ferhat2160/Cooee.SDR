/* test_mirror.c — the screen mirror (ui/mirror.c) against the fake panel: the UI
 * draws as on the radio, the stream is decoded as the browser does it, and the
 * decoded screen must equal the panel (at RGB565) after every step. Also checks
 * the PC -> radio input frames, the waterfall scroll, loss + resync, and that a
 * resend for the PC leaves the panel alone. Writes mirror_stream.bin and
 * mirror_expect.rgb565 for the browser decoder's test (web/test_proto.js). */
#include "ili9488.h"
#include "gfx.h"
#include "spectrum.h"
#include "ui.h"
#include "mirror.h"
#include "settings.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- fake panel */
static uint8_t fb[LCD_H][LCD_W][3];
static int cx0, cx1, cy0, cy1, px, py, sub;
static uint8_t cur[3];
static unsigned long s_panel_px;                     /* pixels written to the panel */
void lcd_bus_reset_pin(bool h) { (void)h; }
void lcd_bus_delay_ms(uint32_t ms) { (void)ms; }
void lcd_bus_cmd(uint8_t c, const uint8_t *d, size_t n)
{
    (void)n;
    if (c == 0x2A) { cx0 = d[0] << 8 | d[1]; cx1 = d[2] << 8 | d[3]; }
    if (c == 0x2B) { cy0 = d[0] << 8 | d[1]; cy1 = d[2] << 8 | d[3]; }
    if (c == 0x2C) { px = cx0; py = cy0; sub = 0; }
}
void lcd_bus_pixels_begin(void) {}
void lcd_bus_pixels(const uint8_t *rgb, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        cur[sub++] = rgb[i];
        if (sub == 3) { sub = 0; memcpy(fb[py][px], cur, 3); s_panel_px++; if (++px > cx1) { px = cx0; py++; } }
    }
}
void lcd_bus_pixels_end(void) {}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---------------------------------------------------------------- the "USB" side */
static uint8_t ring[32768];
static uint32_t s_ms = 1000;
static bool s_drain = true;                          /* false: the PC stops reading */
static FILE *s_rec;                                   /* stream recording for the JS test */
static uint16_t pc[LCD_H][LCD_W];                    /* the PC's copy */
static bool s_hello;
static unsigned long s_frames_r, s_frames_s, s_rx_bytes;

static uint8_t sbuf[1 << 16]; static uint32_t sn;     /* parser buffer */

static void decode_frame(uint8_t type, const uint8_t *p, uint32_t n)
{
    if (type == 'H') {
        CHECK(n >= 5 && p[0] == MIRROR_VERSION && (p[1] | p[2] << 8) == LCD_W && (p[3] | p[4] << 8) == LCD_H, "hello fields");
        s_hello = true; return;
    }
    if (!s_hello) return;
    int x = p[0] | p[1] << 8, y = p[2] | p[3] << 8, w = p[4] | p[5] << 8, h = p[6] | p[7] << 8;
    if (type == 'S') {
        int dy = p[8] | p[9] << 8; s_frames_s++;
        for (int r = h - 1; r >= dy; --r) memcpy(&pc[y + r][x], &pc[y + r - dy][x], (size_t)w * 2);
        return;
    }
    CHECK(type == 'R', "frame type %c", type);
    s_frames_r++;
    uint32_t i = 8; int k = 0; const int npx = w * h;
    while (i < n && k < npx) {
        uint8_t t = p[i++];
        if (t < 0x80) {
            for (int j = 0; j <= t; ++j, i += 2, ++k) pc[y + k / w][x + k % w] = (uint16_t)(p[i] | p[i + 1] << 8);
        } else {
            uint16_t c = (uint16_t)(p[i] | p[i + 1] << 8); i += 2;
            for (int j = 0; j < t - 0x7e; ++j, ++k) pc[y + k / w][x + k % w] = c;
        }
    }
    CHECK(i == n && k == npx, "R frame length (%u/%u bytes, %d/%d px)", i, n, k, npx);
}

static void feed(const uint8_t *p, uint32_t n)
{
    s_rx_bytes += n;
    if (s_rec) fwrite(p, 1, n, s_rec);
    memcpy(sbuf + sn, p, n); sn += n;
    uint32_t i = 0;
    while (sn - i >= 5) {
        CHECK(sbuf[i] == 0xC5 && sbuf[i + 1] == 0x5D, "sync at frame start");
        uint32_t len = sbuf[i + 3] | sbuf[i + 4] << 8;
        if (sn - i < 5 + len) break;
        decode_frame(sbuf[i + 2], sbuf + i + 5, len);
        i += 5 + len;
    }
    memmove(sbuf, sbuf + i, sn - i); sn -= i;
}

static void drain(void)
{
    uint8_t t[512]; uint32_t n;
    while ((n = mirror_out(t, sizeof t)) > 0) feed(t, n);
}
static uint32_t t_millis(void) { return s_ms; }
static void t_idle(void) { s_ms++; if (s_drain) drain(); }
static const mirror_port_t s_port = { t_millis, t_idle, "test" };

/* main-loop step as app/main.c does it */
static void loop_draw(void)
{
    if (mirror_poll()) { ui_draw(); gfx_mirror_only(true); ui_full_redraw(); gfx_mirror_only(false); }
    ui_draw();
    if (s_drain) drain();
}

static int compare(const char *what)
{
    int bad = 0, bx = 0, by = 0;
    for (int y = 0; y < LCD_H; ++y)
        for (int x = 0; x < LCD_W; ++x) {
            const uint8_t *q = fb[y][x];
            uint16_t c = (uint16_t)((q[0] >> 3) << 11 | (q[1] >> 2) << 5 | (q[2] >> 3));
            if (pc[y][x] != c) { if (!bad) { bx = x; by = y; } bad++; }
        }
    CHECK(!bad, "%s: PC copy differs in %d pixels (first %d,%d)", what, bad, bx, by);
    return bad;
}

static settings_t S; static ui_status_t ST; static spec_t SP;
static void push_rows(int n, int seed)
{
    float col[SPEC_W];
    for (int r = 0; r < n; ++r) {
        for (int i = 0; i < SPEC_W; ++i)
            col[i] = -105 + 6.0f * (float)((unsigned)(i * 7919 + (r + seed) * 104729) % 1000) / 1000.0f
                     + ((i % 97) == 0 ? 50 : 0) + (abs(i - 300) < 3 ? 40 : 0);
        spec_push(&SP, col);
    }
}
static void tap(int x, int y)
{
    ui_touch(x, y, true); ST.now_ms += 50; ui_touch(x, y, true); ST.now_ms += 50; ui_touch(x, y, false);
}
static void send(uint8_t type, const uint8_t *p, int n)
{
    uint8_t f[32] = { 0xC5, 0x5D, type, (uint8_t)n, 0 };
    memcpy(f + 5, p, (size_t)n);
    mirror_in(f, 5u + (uint32_t)n);
}

int main(void)
{
    settings_defaults(&S);
    S.freq_hz = 7074000; S.mode = DM_USB; S.decoder = DEC_FT8;
    ST.smeter_dbm = -90; ST.snr_db = 12; ST.utc_ms = (4 * 3600 + 15 * 60 + 9) * 1000LL; ST.sync_state = 2;
    ST.batt_pct = 70; ST.agc_gain_db = 20; ST.centre_hz = 7074000; ST.hz_per_col = 160000.0f / SPEC_W;
    ST.now_ms = 1000;
    spec_init(&SP);
    push_rows(140, 0);
    SP.marker_x = SPEC_W / 2; SP.band_x0 = SPEC_W / 2; SP.band_x1 = SPEC_W / 2 + 18;
    mirror_init(ring, sizeof ring, &s_port);
    ui_init(&S, &ST, &SP);
    ui_decode_line("041500 -12 +0.1 1234 ~ CQ VK3TR QF22");
    ui_draw();
    CHECK(!mirror_active(), "inactive before the port opens");

    /* ---- open: hello + whole screen, panel untouched by the resend */
    s_rec = fopen("mirror_stream.bin", "wb");
    s_drain = true;
    mirror_open();
    unsigned long p0 = s_panel_px;
    loop_draw();
    CHECK(s_hello, "hello received");
    CHECK(s_panel_px == p0, "resend for the PC wrote %lu pixels to the panel", s_panel_px - p0);
    compare("after open");
    unsigned long full_bytes = s_rx_bytes;

    /* ---- spectrum updates: waterfall scrolls on the PC */
    unsigned long b0 = s_rx_bytes, s0 = s_frames_s;
    for (int i = 0; i < 20; ++i) { push_rows(1, 1000 + i); ui_spectrum_updated(); ST.now_ms += 100; loop_draw(); }
    compare("after 20 spectrum updates");
    CHECK(s_frames_s - s0 == 20, "waterfall scrolled 20 times (%lu)", s_frames_s - s0);
    unsigned long per_update = (s_rx_bytes - b0) / 20;
    push_rows(3, 77); ui_spectrum_updated(); loop_draw(); compare("3 rows in one update");

    /* ---- menus, keypad, tune, palette, zoom */
    tap(24, 293); loop_draw(); compare("MENU screen");
    tap(24, 293); loop_draw(); compare("MENU closed");
    push_rows(1, 5); ui_spectrum_updated(); loop_draw(); compare("spectrum after the menu (no stale scroll)");
    tap(24, 240); loop_draw(); compare("DSP screen");
    tap(24, 240); loop_draw();
    SP.pal_id = 2; push_rows(1, 6); ui_spectrum_updated(); loop_draw(); compare("palette change");
    tap(120, 20); loop_draw(); compare("keypad");
    ui_knob_button(1, UIB_SHORT); loop_draw(); compare("keypad closed");
    ui_encoders(5, -3); loop_draw(); compare("knobs");
    tap(24, 26); loop_draw(); compare("BAND screen");
    tap(24, 26); loop_draw();
    S.decoder = DEC_OFF; ui_full_redraw(); loop_draw(); compare("decoder off (taller waterfall)");
    push_rows(1, 9); ui_spectrum_updated(); loop_draw(); compare("taller waterfall scroll");

    /* ---- SSTV picture view and full size */
    {
        static uint16_t img[UI_SSTV_W * UI_SSTV_H];
        for (int i = 0; i < UI_SSTV_W * UI_SSTV_H; ++i) img[i] = (uint16_t)(i * 2654435761u >> 16);
        S.decoder = DEC_SSTV; ui_sstv_attach(img); ui_sstv_text(0, "SSTV PD 120");
        ui_full_redraw(); loop_draw(); compare("SSTV view");
        tap(100, 150); loop_draw(); compare("SSTV full size");
        mirror_open(); loop_draw(); compare("reopen while SSTV full size");
        tap(100, 150); loop_draw(); compare("SSTV back");
        ui_sstv_attach(NULL); S.decoder = DEC_FT8; ui_full_redraw(); loop_draw();
    }
    if (s_rec) { fclose(s_rec); s_rec = NULL; }
    {   /* expected screen for the JS decoder test */
        FILE *f = fopen("mirror_expect.rgb565", "wb"); fwrite(pc, 1, sizeof pc, f); fclose(f);
    }

    /* ---- the PC stops reading: frames are dropped, then one resync catches up */
    s_drain = false;
    for (int i = 0; i < 40; ++i) { push_rows(1, 300 + i); ui_spectrum_updated(); ST.now_ms += 100; s_ms += 100; loop_draw(); }
    tap(24, 293); loop_draw();
    s_drain = true; drain();
    uint32_t bytes, resyncs, wait_ms; mirror_stats(&bytes, &resyncs, &wait_ms);
    CHECK(resyncs == 0, "no resync before the ring drains");
    s_ms += 2000; loop_draw();
    mirror_stats(&bytes, &resyncs, &wait_ms);
    CHECK(resyncs == 1, "one resync after the loss (%u)", resyncs);
    compare("after loss + resync");
    tap(24, 293); loop_draw(); compare("after resync, menu closed");

    /* ---- input frames from the PC */
    {
        uint8_t junk[] = { 'h', 'e', 'l', 'p', '\r', 0xC5, 0xC5, 0x5D, 'Z', 40, 0 };    /* noise, oversized frame */
        mirror_in(junk, sizeof junk);
        uint8_t t1[] = { 100, 0, 200, 0, 1 }, t2[] = { 110, 0, 205, 0, 1 }, t3[] = { 110, 0, 205, 0, 0 };
        send('T', t1, 5); send('T', t2, 5); send('T', t3, 5);
        int x, y; bool d;
        CHECK(mirror_touch(&x, &y, &d) && d && x == 110 && y == 205, "touch: press, moves merged (%d,%d %d)", x, y, d);
        CHECK(mirror_touch(&x, &y, &d) && !d, "touch: release on the next poll");
        CHECK(!mirror_touch(&x, &y, &d), "touch: idle after release");
        send('T', t1, 5); send('T', t3, 5);
        CHECK(mirror_touch(&x, &y, &d) && d, "quick tap: press seen");
        CHECK(mirror_touch(&x, &y, &d) && !d, "quick tap: release seen");
        for (int i = 0; i < 40; ++i) send('T', t1, 5);                /* flood of presses */
        mirror_close();                                               /* port closes mid-press */
        int presses = 0, rel = 0;
        for (int i = 0; i < 40; ++i) if (mirror_touch(&x, &y, &d)) { if (d) presses++; else rel++; }
        CHECK(presses > 0 && rel == 1, "closing the port releases a held touch (%d %d)", presses, rel);
        mirror_open(); loop_draw();
        int8_t e1[] = { 3, -2 }, e2[] = { -1, 5 };
        send('E', (uint8_t *)e1, 2); send('E', (uint8_t *)e2, 2);
        int tu, vo; mirror_knobs(&tu, &vo); CHECK(tu == 2 && vo == 3, "knobs summed (%d %d)", tu, vo);
        mirror_knobs(&tu, &vo); CHECK(tu == 0 && vo == 0, "knobs taken once");
        uint8_t b1[] = { 2, 0 }, b2[] = { 3, 1 }, b3[] = { 9, 0 };
        send('B', b1, 2); send('B', b2, 2); send('B', b3, 2);
        int k; bool lp;
        CHECK(mirror_button(&k, &lp) && k == 2 && !lp, "button volume short");
        CHECK(mirror_button(&k, &lp) && k == 3 && lp, "button both long");
        CHECK(!mirror_button(&k, &lp), "bad knob number ignored");
        uint8_t w1[] = { 0x52, 0x01, 40, 0, 0xfe }, w0[] = { 1, 0, 2, 0, 0 };
        send('W', w1, 5); send('W', w0, 5);
        int wx, wy, wd;
        CHECK(mirror_wheel(&wx, &wy, &wd) && wx == 338 && wy == 40 && wd == -2, "wheel at a point (%d %d %d)", wx, wy, wd);
        CHECK(!mirror_wheel(&wx, &wy, &wd), "zero-detent wheel ignored");
        uint8_t m1[] = { 1 }, m0[] = { 0 };
        CHECK(!mirror_speaker_muted(), "speaker on by default");
        send('M', m1, 1); CHECK(mirror_speaker_muted(), "page mutes the speaker");
        send('M', m0, 1); CHECK(!mirror_speaker_muted(), "page unmutes the speaker");
        send('M', m1, 1); mirror_close(); CHECK(!mirror_speaker_muted(), "closing the port ends the mute");
        mirror_open(); loop_draw(); CHECK(!mirror_speaker_muted(), "reopening starts unmuted");
        s_hello = false; send('H', NULL, 0); loop_draw();
        CHECK(s_hello, "hello from the PC restarts the stream");
        compare("after PC hello");
    }

    mirror_stats(&bytes, &resyncs, &wait_ms);
    printf("mirror: whole screen %lu bytes, spectrum update %lu bytes (%.0f kB/s at 10/s), %lu R + %lu S frames\n",
           full_bytes, per_update, per_update * 10 / 1000.0, s_frames_r, s_frames_s);
    printf(fails ? "mirror: FAILED\n" : "mirror: OK\n");
    return fails;
}
