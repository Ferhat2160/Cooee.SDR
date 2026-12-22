/* test_display.c — display + touch drivers against fake hardware.
 *  1. Fake ILI9488: interprets CASET/PASET/RAMWR and 18-bpp pixel stream into
 *     a 480x320 image; checks our init sequence == stock 1.10d (emulated).
 *  2. Renders the bench screen (spectrum from synthetic IQ, waterfall, decodes)
 *     and writes host/bench_screen.ppm for visual inspection.
 *  3. Fake FT6336U register file: checks init writes, coordinate mapping,
 *     INT handling and the 5-px jitter filter (stock behaviour). */
#include "ili9488.h"
#include "ft6x36.h"
#include "gfx.h"
#include "spectrum.h"
#include "screen_bench.h"
#include "spec_fft.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- fake panel ---------------- */
static uint8_t fb[LCD_H][LCD_W][3];
static int cx0, cx1, cy0, cy1, px, py, in_ram, sub;
static uint8_t cur[3];
static int reset_level = 1, reset_pulses;
static struct { uint8_t cmd; uint8_t d[16]; int n; } cmdlog[64];
static int ncmd, pixels_written;

void lcd_bus_reset_pin(bool h) { if (reset_level && !h) reset_pulses++; reset_level = h; }
void lcd_bus_delay_ms(uint32_t ms) { (void)ms; }
void lcd_bus_cmd(uint8_t c, const uint8_t *d, size_t n)
{
    if (ncmd < 64 && c != 0x2A && c != 0x2B && c != 0x2C) { cmdlog[ncmd].cmd = c; cmdlog[ncmd].n = (int)n; memcpy(cmdlog[ncmd].d, d, n); ncmd++; }
    in_ram = 0;
    if (c == 0x2A) { cx0 = d[0] << 8 | d[1]; cx1 = d[2] << 8 | d[3]; }
    if (c == 0x2B) { cy0 = d[0] << 8 | d[1]; cy1 = d[2] << 8 | d[3]; }
    if (c == 0x2C) { in_ram = 1; px = cx0; py = cy0; sub = 0; }
}
void lcd_bus_pixels_begin(void) { if (!in_ram) { printf("FAIL: pixels without RAMWR\n"); exit(1); } }
void lcd_bus_pixels(const uint8_t *rgb, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        cur[sub++] = rgb[i];
        if (sub == 3) {
            sub = 0;
            if (py <= cy1 && px < LCD_W && py < LCD_H) { memcpy(fb[py][px], cur, 3); pixels_written++; }
            else { printf("FAIL: pixel outside window\n"); exit(1); }
            if (++px > cx1) { px = cx0; py++; }
        }
    }
}
void lcd_bus_pixels_end(void) { if (sub) { printf("FAIL: partial pixel\n"); exit(1); } }

/* ---------------- fake FT6336U ---------------- */
static uint8_t treg[256];
static int tint_low, twrites[256], trst_seq[16], ntrst, tsilent;
bool touch_i2c_read(uint8_t r, uint8_t *v) { if (tsilent) return false; *v = treg[r]; return true; }
bool touch_i2c_write(uint8_t r, uint8_t v) { treg[r] = v; twrites[r]++; return true; }
void touch_reset_pin(bool h) { if (ntrst < 16) trst_seq[ntrst++] = h; }
bool touch_int_pin(void) { return !tint_low; }
void touch_delay_ms(uint32_t ms) { (void)ms; }

static void set_touch(int panel_x, int panel_y, int npts)
{
    treg[0x02] = (uint8_t)npts;
    treg[0x03] = (uint8_t)(0x80 | (panel_x >> 8)); treg[0x04] = (uint8_t)panel_x;   /* event = contact */
    treg[0x05] = (uint8_t)(panel_y >> 8);          treg[0x06] = (uint8_t)panel_y;   /* touch id 0 */
    tint_low = npts > 0;
}

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6\n%d %d\n255\n", LCD_W, LCD_H);
    fwrite(fb, 1, sizeof fb, f);
    fclose(f);
}

int main(void)
{
    int fails = 0;
    /* 1. init sequence vs stock (from Unicorn emulation of stock 0x0801cbf8) */
    static const struct { uint8_t c; int n; uint8_t d[15]; } STOCK[] = {
        {0xE0,15,{0x00,0x03,0x09,0x08,0x16,0x0a,0x3f,0x78,0x4c,0x09,0x0a,0x08,0x16,0x1a,0x0f}},
        {0xE1,15,{0x00,0x16,0x19,0x03,0x0f,0x05,0x32,0x45,0x46,0x04,0x0e,0x0d,0x35,0x37,0x0f}},
        {0x0E,1,{0x0e}},{0xC0,2,{0x17,0x15}},{0xC1,1,{0x41}},{0xC5,3,{0x00,0x12,0x80}},{0x36,1,{0x28}},
        {0x3A,1,{0x66}},{0xB0,1,{0x81}},{0xB1,2,{0xa0,0x1f}},{0xB4,1,{0x02}},{0xB6,2,{0x02,0x02}},
        {0xE9,1,{0x00}},{0xF7,4,{0xa9,0x51,0x2c,0x82}},{0x11,0,{0}},{0x29,0,{0}} };
    ili9488_init();
    int nst = (int)(sizeof STOCK / sizeof STOCK[0]);
    int bad = ncmd != nst;
    for (int i = 0; i < nst && !bad; ++i)
        bad |= cmdlog[i].cmd != STOCK[i].c || cmdlog[i].n != STOCK[i].n || memcmp(cmdlog[i].d, STOCK[i].d, STOCK[i].n);
    printf("%s ILI9488 init sequence == stock 1.10d (%d commands), reset pulses %d\n", bad ? "FAIL" : "OK  ", ncmd, reset_pulses);
    fails += bad || reset_pulses != 1;

    /* 2. render the bench screen */
    gfx_init();
    screen_init();
    screen_freq(14074000);
    screen_mode_step("USB", 100);
    screen_smeter(-81.0f);
    screen_clock(12LL * 3600000 + 30 * 60000 + 15000, 2);
    screen_status("ZOOM x1  VOL 48  FT8  touch 123,45");
    static spec_t sp; spec_init(&sp);
    spec_fft_init();
    static int16_t iq[SPEC_FFT_N * 2];
    srand(3);
    for (int row = 0; row < WF_ROWS + 10; ++row) {
        for (int k = 0; k < SPEC_FFT_N; ++k) {
            double I = 0, Q = 0;
            const double tones[][2] = { {12000 + 1500, 0.02}, {-30000, 0.2}, {45000, 0.05}, {12000 + 600 + 50 * sin(row / 5.0), 0.01} };
            for (unsigned t = 0; t < 4; ++t) {
                double ph = 2 * M_PI * tones[t][0] * (k + row * SPEC_FFT_N) / 160000.0;
                I += tones[t][1] * cos(ph); Q += tones[t][1] * sin(ph);
            }
            I += 0.0005 * ((rand() % 2001) - 1000) / 1000.0; Q += 0.0005 * ((rand() % 2001) - 1000) / 1000.0;
            iq[2 * k] = (int16_t)(Q * 32767); iq[2 * k + 1] = (int16_t)(I * 32767);
        }
        float col[SPEC_COLS]; spec_fft_columns(iq, 0, 0, 1, 0.0f, col);
        spec_push(&sp, col);
    }
    sp.marker_x = SPEC_COLS / 2 + (int)lroundf(12000 / spec_fft_hz_per_col(1));
    pixels_written = 0;
    screen_spectrum(&sp);
    int spec_px = pixels_written;
    screen_decode("123000 -12 +0.2 1000 ~ CQ K1ABC FN42");
    screen_decode("123000 -17 +0.3 1500 ~ W9XYZ K1ABC -11");
    screen_decode("123000  -6 +0.1  600 ~ K1ABC W9XYZ RR73");
    write_ppm("bench_screen.ppm");
    printf("%s spectrum+waterfall = %d pixels (%dx180 expected)\n", spec_px == SPEC_W * 180 ? "OK  " : "FAIL", spec_px, SPEC_W);
    fails += spec_px != SPEC_W * 180;
    /* the strong -30 kHz carrier must show as the tallest column, 30 kHz left of the centre */
    int best = 0; for (int i = 1; i < SPEC_COLS; ++i) if (sp.avg_db[i] > sp.avg_db[best]) best = i;
    int want_c = SPEC_COLS / 2 - (int)lroundf(30000.0f / spec_fft_hz_per_col(1));
    printf("%s strongest spectrum column x=%d (expect ~%d for -30 kHz)\n", abs(best - want_c) <= 1 ? "OK  " : "FAIL", best, want_c);
    fails += abs(best - want_c) > 1;

    /* zoom: a +15 kHz tone must sit at centre + 15000/(hz per column) columns */
    for (int z = 1; z <= 4; z *= 2) {
        for (int k = 0; k < SPEC_FFT_N; ++k) {
            double ph = 2 * M_PI * 15000.0 * k / 160000.0;
            iq[2 * k] = (int16_t)(0.3 * sin(ph) * 32767); iq[2 * k + 1] = (int16_t)(0.3 * cos(ph) * 32767);
        }
        float col[SPEC_COLS]; spec_fft_columns(iq, 0, 0, z, 0.0f, col);
        int bx = 0; for (int i = 1; i < SPEC_COLS; ++i) if (col[i] > col[bx]) bx = i;
        int want = SPEC_COLS / 2 + (int)lroundf(15000.0f / spec_fft_hz_per_col(z));
        printf("%s zoom x%d: +15 kHz tone at column %d (expect %d), peak %.1f dBFS\n", abs(bx - want) <= 1 ? "OK  " : "FAIL", z, bx, want, col[bx]);
        fails += abs(bx - want) > 1;
        /* centred on the dial (12 kHz above the LO, as the firmware tunes): the tone at
         * the dial must be in the middle column at every zoom */
        float cc[SPEC_COLS]; spec_fft_columns(iq, 0, 0, z, 15000.0f, cc);
        int cx = 0; for (int i = 1; i < SPEC_COLS; ++i) if (cc[i] > cc[cx]) cx = i;
        int nodata = 0; for (int i = 0; i < SPEC_COLS; ++i) nodata += cc[i] == SPEC_NO_DATA_DB;
        int want_nd = z == 1 ? (int)lroundf(15000.0f / spec_fft_hz_per_col(1)) : 0;   /* x1: the far edge is past +80 kHz */
        bool ok = abs(cx - SPEC_COLS / 2) <= 1 && abs(nodata - want_nd) <= 1;
        printf("%s zoom x%d centred on +15 kHz: tone at column %d (expect %d), %d no-data columns (expect %d)\n",
               ok ? "OK  " : "FAIL", z, cx, SPEC_COLS / 2, nodata, want_nd);
        fails += !ok;
    }
    {   /* DC reject: a low-frequency noise hump at the LO (as measured: ~15 dB at 0 Hz,
         * ~3.5 dB at 1 kHz) and a weak tone inside it at +700 Hz */
        static int16_t dq[SPEC_FFT_N * 2];
        float cols[2][SPEC_COLS], one[SPEC_COLS];
        memset(cols, 0, sizeof cols);
        for (int pass = 0; pass < 2; ++pass) {
            spec_fft_dc_reject(pass == 0);
            srand(11);
            double lpI = 0, lpQ = 0;
            for (int fr = 0; fr < 40; ++fr) {
                for (int k = 0; k < SPEC_FFT_N; ++k) {
                    double nI = ((rand() % 2001) - 1000) / 1000.0, nQ = ((rand() % 2001) - 1000) / 1000.0;
                    double wI = ((rand() % 2001) - 1000) / 1000.0, wQ = ((rand() % 2001) - 1000) / 1000.0;
                    lpI += 0.012 * (wI - lpI); lpQ += 0.012 * (wQ - lpQ);         /* ~300 Hz corner */
                    double ph = 2 * M_PI * 700.0 * (k + fr * SPEC_FFT_N) / 160000.0;
                    double I = 0.002 * nI + 0.014 * lpI + 0.0015 * cos(ph), Q = 0.002 * nQ + 0.014 * lpQ + 0.0015 * sin(ph);
                    dq[2 * k] = (int16_t)lround(Q * 32767); dq[2 * k + 1] = (int16_t)lround(I * 32767);
                }
                spec_fft_columns(dq, 0, 0, 4, 0.0f, one);
                if (fr >= 20) for (int c = 0; c < SPEC_COLS; ++c) cols[pass][c] += one[c] / 20.0f;   /* mean dB */
            }
        }
        spec_fft_dc_reject(1);
        const int MID = SPEC_COLS / 2;
        float hz = spec_fft_hz_per_col(4), fl[SPEC_COLS]; int nf = 0;
        for (int c = 0; c < SPEC_COLS; ++c) if (abs(c - MID) > 60) fl[nf++] = cols[0][c];
        for (int i = 1; i < nf; ++i) for (int j = i; j > 0 && fl[j - 1] > fl[j]; --j) { float t = fl[j]; fl[j] = fl[j - 1]; fl[j - 1] = t; }
        float floor_db = fl[nf / 2];
        int tc = MID + (int)lroundf(700.0f / hz);
        float worst = -99, raw0 = cols[1][MID] - floor_db;
        for (int c = MID - (int)(2500 / hz); c <= MID + (int)(2500 / hz); ++c)
            if (abs(c - tc) > 3 && cols[0][c] - floor_db > worst) worst = cols[0][c] - floor_db;
        float tone = cols[0][tc] - floor_db;
        float tone_raw = cols[1][tc] - floor_db;
        int dc_ok = raw0 > 10 && worst < 6 && tone > 15;      /* the tone alone is ~19 dB over the noise */
        printf("%s DC reject: hump at the LO %.1f dB over the floor raw, highest within 2.5 kHz %.1f dB with reject, "
               "tone at +700 Hz %.1f dB (raw %.1f)\n", dc_ok ? "OK  " : "FAIL", raw0, worst, tone, tone_raw);
        fails += !dc_ok;
        if (getenv("DCDBG")) for (int c = MID - 40; c <= MID + 40; c += 2) printf("  col %d (%+.0f Hz): raw %.1f rej %.1f\n", c, (c - MID) * hz, cols[1][c] - floor_db, cols[0][c] - floor_db);
    }
    {   /* audio scope (FT8/FT4): tones at 1000 Hz (-20 dBFS) and 1506.25 Hz (-40 dBFS) in a
         * ring that wraps, a 5 kHz tone that must not alias in; columns are 3000/SPEC_COLS Hz */
        static float ring[8192];
        const uint32_t start = 8192 - 1000;                 /* wraps past the end */
        for (uint32_t i = 0; i < SPEC_AUD_N; ++i) {
            double t = i / 16000.0;
            ring[(start + i) & 8191u] = (float)(0.1 * sin(2 * M_PI * 1000.0 * t) + 0.01 * sin(2 * M_PI * 1506.25 * t + 1.0)
                                                + 0.1 * sin(2 * M_PI * 5000.0 * t));
        }
        float ac[SPEC_COLS]; spec_fft_audio_columns(ring, 8192, start, 16000.0f, ac);
        int a1 = 0; for (int i = 1; i < SPEC_COLS; ++i) if (ac[i] > ac[a1]) a1 = i;
        const float chz = SPEC_AUD_SPAN_HZ / SPEC_COLS;
        const int w1 = (int)(1000.0f / chz), w2 = (int)(1506.25f / chz);
        int a2 = w1 + 20; for (int i = w1 + 20; i < SPEC_COLS; ++i) if (ac[i] > ac[a2]) a2 = i;
        float far = -200; for (int i = 0; i < SPEC_COLS; ++i) if (abs(i - w1) > 4 && abs(i - w2) > 4 && ac[i] > far) far = ac[i];
        bool ok = abs(a1 - w1) <= 1 && fabsf(ac[a1] + 20.0f) < 1.5f && abs(a2 - w2) <= 1 && fabsf(ac[a2] + 40.0f) < 1.5f && far < -90.0f;
        printf("%s audio scope: 1000 Hz at column %d (%.1f dBFS), 1506 Hz at %d (%.1f dBFS), elsewhere at most %.1f dBFS\n",
               ok ? "OK  " : "FAIL", a1, ac[a1], a2, ac[a2], far);
        fails += !ok;
    }
    int hits_ok = screen_hit(400, 10) == HIT_CLOCK && screen_hit(300, 30) == HIT_SMETER &&
                  screen_hit(100, 100) == HIT_SPECTRUM && screen_hit(100, 250) == HIT_TEXT && screen_hit(100, 10) == HIT_NONE;
    printf("%s tap regions (clock / S-meter / spectrum / text)\n", hits_ok ? "OK  " : "FAIL");
    fails += !hits_ok;

    /* 3. touch */
    treg[0xA3] = 0x64;
    ft6x36_info_t ti;
    bool found = ft6x36_init(&ti);
    uint8_t id = ti.chip;
    int wr_ok = found && ti.configured && ti.tries == 1 && id == 0x64 && treg[0x86] == 1 && treg[0x87] == 2 && treg[0x89] == 0x1e && treg[0x88] == 4 && treg[0xA5] == 1 && treg[0xA4] == 0;
    int rst_ok = ntrst == 3 && trst_seq[0] == 1 && trst_seq[1] == 0 && trst_seq[2] == 1;
    printf("%s FT6336U init: id 0x%02x, register writes as stock, reset sequence %s\n", wr_ok && rst_ok ? "OK  " : "FAIL", id, rst_ok ? "ok" : "BAD");
    fails += !(wr_ok && rst_ok);
    touch_t t;
    set_touch(0, 0, 0);
    bool d0 = ft6x36_poll(&t);
    set_touch(300 - 45, 123, 1);              /* panel X=255 -> screen y 65; panel Y=123 -> screen x 123 */
    ft6x36_poll(&t);
    int map_ok = !d0 && t.down && t.x == 123 && t.y == 65;
    set_touch(300 - 45 - 3, 126, 1);          /* moved 3 px: filtered */
    ft6x36_poll(&t);
    int jit_ok = t.x == 123 && t.y == 65;
    set_touch(300 - 45 - 20, 200, 1);
    ft6x36_poll(&t);
    jit_ok &= t.x == 200 && t.y == 85;
    printf("%s touch mapping x=Y, y=320-X (got %d,%d), INT idle -> no touch, jitter filter %s\n",
           map_ok ? "OK  " : "FAIL", t.x, t.y, jit_ok ? "ok" : "BAD");
    fails += !(map_ok && jit_ok);

    /* other controllers (issue #8): stock polls whatever answers */
    {
        memset(twrites, 0, sizeof twrites); ntrst = 0;
        treg[0xA3] = 0x06; treg[0xA8] = 0x11; treg[0xA6] = 0x04; treg[0x86] = 0;
        bool f6 = ft6x36_init(&ti);
        int ok6 = f6 && ti.configured && ti.chip == 0x06 && ti.vendor == 0x11 && ti.fw == 0x04 && twrites[0x86] == 1 && treg[0x86] == 1;
        printf("%s FT6206 (id 0x06, a clone's): found, ids read, stock register writes\n", ok6 ? "OK  " : "FAIL");
        fails += !ok6;
        set_touch(300 - 45, 123, 1);
        ft6x36_poll(&t); ft6x36_poll(&t);
        int p6 = t.down && t.x == 123 && t.y == 65;
        printf("%s FT6206 touch polled (got %d,%d)\n", p6 ? "OK  " : "FAIL", t.x, t.y);
        fails += !p6;

        memset(twrites, 0, sizeof twrites);
        treg[0xA3] = 0x99;
        bool fu = ft6x36_init(&ti);
        int wsum = 0; for (int i = 0; i < 256; ++i) wsum += twrites[i];
        int oku = fu && !ti.configured && ti.chip == 0x99 && wsum == 0;
        printf("%s unknown id 0x99: found (polled), no register writes (%d), as stock\n", oku ? "OK  " : "FAIL", wsum);
        fails += !oku;

        tsilent = 1; ntrst = 0;
        bool fn = ft6x36_init(&ti);
        int okn = !fn && ti.tries == 3 && ntrst == 9;
        printf("%s no answer: not found after %d tries (%d reset edges)\n", okn ? "OK  " : "FAIL", ti.tries, ntrst);
        fails += !okn;
        tsilent = 0;
    }

    printf(fails ? "FAILED\n" : "PASSED\n");
    return fails;
}
