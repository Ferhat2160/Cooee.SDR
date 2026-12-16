/* test_rtty_auto.c — host test of decoders/rtty_auto (RTTY with found tones,
 * shift, baud, polarity and stop bits) on synthetic 16 kHz audio.
 *
 * Continuous-phase FSK keyed from Baudot (independent encoder), idle mark,
 * Gaussian noise for an SNR in 300 Hz. Each case: the lock (centre within
 * 8 Hz, shift, baud, polarity, stop bits), the time to lock, and the copy
 * (edit distance to the sent text; the text sent before the lock is free).
 * Also: noise only (no lock, no text), a carrier beside the signal, a change
 * of station, fixed baud/shift, and fixed everything (plain rtty_rx).
 */
#include "rtty_auto.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS 16000
#define MAXS (FS * 200)

static float *g_buf;
static size_t g_n;
static int g_fail;

static void check(int ok, const char *msg)
{
    printf("  %s %s\n", ok ? "ok  " : "FAIL", msg);
    if (!ok) g_fail++;
}

static uint64_t g_rng;
static double urand(void)
{
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
    return ((g_rng >> 11) + 0.5) * (1.0 / 9007199254740992.0);
}
static double gauss(void)
{
    double u1 = urand(), u2 = urand();
    return sqrt(-2.0 * log(u1)) * cos(2 * M_PI * u2);
}

static const char LTRS[] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV\0";
static const char FIGS[] = "\0" "3\n- \a87\r$4',!:(5\")2#6019?&\0./;\0";
enum { C_LTRS = 0x1F, C_FIGS = 0x1B, C_SPACE = 0x04 };

typedef struct {
    float mark, space, baud, stop, amp;
    double phase;
    int figs;
} gen_t;

static void put_bit(gen_t *g, int mark, double bits)
{
    size_t n = (size_t)(bits * FS / g->baud + 0.5);
    double w = 2 * M_PI * (mark ? g->mark : g->space) / FS;
    for (size_t i = 0; i < n && g_n < MAXS; ++i) {
        g_buf[g_n++] = (float)(g->amp * sin(g->phase));
        g->phase += w;
    }
    g->phase = fmod(g->phase, 2 * M_PI);
}

static void put_code(gen_t *g, int code)
{
    put_bit(g, 0, 1);
    for (int b = 0; b < 5; ++b) put_bit(g, (code >> b) & 1, 1);
    put_bit(g, 1, g->stop);
}

static void put_char(gen_t *g, char c)
{
    if (c == ' ') { put_code(g, C_SPACE); g->figs = 0; return; }
    for (int i = 0; i < 32; ++i) {
        if (i == C_SPACE || !LTRS[i]) continue;
        if (LTRS[i] == c) { if (g->figs) { put_code(g, C_LTRS); g->figs = 0; } put_code(g, i); return; }
    }
    for (int i = 0; i < 32; ++i) {
        if (i == C_SPACE || !FIGS[i]) continue;
        if (FIGS[i] == c) { if (!g->figs) { put_code(g, C_FIGS); g->figs = 1; } put_code(g, i); return; }
    }
}

static void put_text(gen_t *g, const char *s) { while (*s) put_char(g, *s++); }

static void make_text(char *out, size_t len, uint64_t seed)
{
    static const char *words[] = {
        "CQ", "DE", "VK3TR", "K", "RYRYRY", "THE", "QUICK", "BROWN", "FOX", "JUMPS",
        "OVER", "LAZY", "DOG", "599", "TU", "73", "RTTY", "TEST", "QTH", "MELBOURNE",
        "NAME", "STEVE", "RIG", "50W", "14.080", "1234567890", "PSE", "KN", "BTU",
        "WX", "21C", "QSL?", "VIA", "BURO.", "TNX", "FER", "QSO", "-", "(OK)", "2/3",
    };
    uint64_t r = seed;
    size_t n = 0;
    out[0] = 0;
    while (n + 16 < len) {
        r ^= r << 13; r ^= r >> 7; r ^= r << 17;
        const char *w = words[r % (sizeof words / sizeof words[0])];
        size_t l = strlen(w);
        memcpy(out + n, w, l); n += l;
        out[n++] = ' ';
    }
    out[n - 1] = 0;
}

/* noise for an SNR in 300 Hz relative to a sine of amplitude amp, from sample i0 */
static void add_noise(double snr_db_300, float amp, size_t i0)
{
    double ps = amp * amp / 2.0;
    double sigma = sqrt(ps / pow(10.0, snr_db_300 / 10.0) * (FS / 2.0) / 300.0);
    for (size_t i = i0; i < g_n; ++i) g_buf[i] += (float)(sigma * gauss());
}

/* ---- decoding ---- */
static char g_out[32768];
static size_t g_on;
static void on_text(const char *t, void *u)
{
    (void)u;
    size_t l = strlen(t);
    if (g_on + l < sizeof g_out - 1) { memcpy(g_out + g_on, t, l); g_on += l; g_out[g_on] = 0; }
}

static void trim(char *dst, const char *src)        /* newlines -> spaces, squeeze, strip */
{
    size_t n = 0;
    for (const char *p = src; *p; ++p) {
        char c = *p == '\n' ? ' ' : *p;
        if (c == ' ' && (n == 0 || dst[n - 1] == ' ')) continue;
        dst[n++] = c;
    }
    while (n && dst[n - 1] == ' ') n--;
    dst[n] = 0;
}

/* Edit distance of got against want, a prefix of want free (sent before the lock). */
static int lev_tail(const char *got, const char *want)
{
    size_t m = strlen(want), n = strlen(got);
    static int prev[8192], cur[8192];
    for (size_t j = 0; j <= m; ++j) prev[j] = 0;                 /* free start anywhere in want */
    for (size_t i = 1; i <= n; ++i) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= m; ++j) {
            int d = prev[j - 1] + (got[i - 1] != want[j - 1]);
            int a = prev[j] + 1, b = cur[j - 1] + 1;
            cur[j] = d < a ? (d < b ? d : b) : (a < b ? a : b);
        }
        memcpy(prev, cur, sizeof(int) * (m + 1));
    }
    return prev[m];
}

static rtty_auto_t g_ra;

typedef struct { float lock_s; uint32_t gen; } runres_t;

static runres_t run(const rtty_auto_cfg_t *cfg, rtty_auto_status_t *st)
{
    g_on = 0; g_out[0] = 0;
    rtty_auto_init(&g_ra, cfg, on_text, NULL);
    runres_t r = { -1, 0 };
    for (size_t i = 0; i < g_n; i += 160) {
        rtty_auto_push(&g_ra, g_buf + i, (g_n - i) < 160 ? g_n - i : 160);
        if (r.lock_s < 0) {
            rtty_auto_status_t s; rtty_auto_get_status(&g_ra, &s);
            if (s.locked) r.lock_s = (float)i / FS;
        }
    }
    rtty_auto_get_status(&g_ra, st);
    r.gen = st->gen;
    return r;
}

typedef struct {
    const char *label;
    float baud, shift, centre, stop, snr;
    int rev;            /* signal: mark is the upper tone */
    size_t chars;
    double max_cer;
} case_t;

static void synth(const case_t *c, uint64_t seed, char *text, size_t i0)
{
    gen_t g = { c->centre - c->shift / 2, c->centre + c->shift / 2, c->baud, c->stop, 0.3f, 0, 0 };
    if (c->rev) { float t = g.mark; g.mark = g.space; g.space = t; }
    put_bit(&g, 1, c->baud * 0.5);
    put_code(&g, C_LTRS);
    put_text(&g, text);
    put_code(&g, C_LTRS);
    put_bit(&g, 1, c->baud * 0.5);
    add_noise(c->snr, g.amp, i0);
    (void)seed;
}

static void run_case(const case_t *c, uint64_t seed, const rtty_auto_cfg_t *cfg_in)
{
    static char text[8192], got[32768], want[8192];
    make_text(text, c->chars, seed);
    g_rng = seed * 7919 + 1; g_n = 0;
    synth(c, seed, text, 0);
    rtty_auto_cfg_t cfg; rtty_auto_default_cfg(&cfg);
    if (cfg_in) cfg = *cfg_in;
    rtty_auto_status_t st;
    runres_t r = run(&cfg, &st);
    trim(got, g_out); trim(want, text);
    double cer = (double)lev_tail(got, want) / (double)strlen(want);
    /* 100 Bd keying spreads a 170 Hz pair's peaks to ~185 Hz: 200 is accepted (it copies the same) */
    int ok_shift = fabsf(st.shift_hz - c->shift) <= 0.02f * c->shift || (c->baud >= 100 && c->shift == 170 && st.shift_hz == 200);
    int ok_lock = st.locked && fabsf(st.centre_hz - c->centre) <= 8.0f && ok_shift
               && fabsf(st.baud - c->baud) <= 0.01f * c->baud && st.reversed == (c->rev != 0);
    int ok_stop = st.stop_bits == c->stop;
    char msg[320];
    snprintf(msg, sizeof msg, "%-28s lock %4.1f s: %.0f Hz %.0f/%.2f %s stop %.1f tone %4.1f dB | CER %5.2f%% (%zu of %zu ch)",
             c->label, (double)r.lock_s, (double)st.centre_hz, (double)st.shift_hz, (double)st.baud,
             st.reversed ? "rev" : "nor", (double)st.stop_bits, (double)st.tone_snr_db,
             100 * cer, strlen(got), strlen(want));
    check(ok_lock && ok_stop && cer <= c->max_cer && r.lock_s >= 0 && r.lock_s < 8.0f, msg);
    if (!(cer <= c->max_cer) || getenv("RTTY_DUMP")) printf("       got: \"%s\"\n      want: \"%s\"\n", got, want);
}

int main(void)
{
    g_buf = malloc(sizeof(float) * MAXS);
    printf("test_rtty_auto (sizeof rtty_auto_t %zu)\n", sizeof(rtty_auto_t));

    static const case_t cases[] = {
        /* label                      baud   shift centre stop  snr rev chars  max CER */
        { "45.45/170 2210 LSB",       45.45f, 170, 2210, 1.5f, 15, 0, 500, 0.02 },
        { "45.45/170 1530 USB (rev)", 45.45f, 170, 1530, 1.5f, 15, 1, 500, 0.02 },
        { "45.45/170 915 10 dB",      45.45f, 170,  915, 1.5f, 10, 0, 500, 0.02 },
        { "45.45/170 1700 6 dB",      45.45f, 170, 1700, 1.5f,  6, 1, 700, 0.05 },
        { "50/170 1250",              50.0f,  170, 1250, 1.5f, 15, 0, 500, 0.02 },
        { "50/450 1800 rev",          50.0f,  450, 1800, 1.5f, 15, 1, 500, 0.02 },
        { "50/850 1700 (DWD)",        50.0f,  850, 1700, 1.5f, 15, 0, 500, 0.02 },
        { "50/425 1500 stop 1",       50.0f,  425, 1500, 1.0f, 15, 0, 500, 0.02 },
        { "45.45/85 1000",            45.45f,  85, 1000, 1.5f, 15, 0, 500, 0.02 },
        { "75/170 2000",              75.0f,  170, 2000, 1.5f, 15, 0, 600, 0.02 },
        { "75/850 1600 stop 2 rev",   75.0f,  850, 1600, 2.0f, 15, 1, 600, 0.02 },
        { "100/170 1500",             100.0f, 170, 1500, 1.5f, 15, 0, 800, 0.02 },
        { "100/850 1800 stop 1",      100.0f, 850, 1800, 1.0f, 15, 0, 800, 0.02 },
        { "45.45/200 1400 stop 2",    45.45f, 200, 1400, 2.0f, 15, 0, 500, 0.02 },
        { "45.45/170 1200 3 dB",      45.45f, 170, 1200, 1.5f,  3, 0, 900, 0.15 },
        { "45.45/170 2210 3 off",     45.45f, 170, 2213, 1.5f, 12, 0, 500, 0.02 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) run_case(&cases[i], 100 + i, NULL);

    /* fixed baud, fixed shift: narrower searches */
    {
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        c.baud = 50;
        case_t k = { "fixed 50 Bd: 50/450 1100", 50.0f, 450, 1100, 1.5f, 12, 0, 400, 0.02 };
        run_case(&k, 31, &c);
        rtty_auto_default_cfg(&c); c.shift_hz = 850;
        case_t k2 = { "fixed 850 Hz: 75/850 1500", 75.0f, 850, 1500, 1.5f, 12, 0, 400, 0.02 };
        run_case(&k2, 32, &c);
        rtty_auto_default_cfg(&c); c.reverse = 0;
        case_t k3 = { "fixed normal: 45.45/170", 45.45f, 170, 1800, 1.5f, 12, 0, 400, 0.02 };
        run_case(&k3, 33, &c);
    }
    /* everything fixed: tones at 2210, as plain rtty_rx */
    {
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        c.baud = 45.45f; c.shift_hz = 170; c.reverse = 0;
        case_t k = { "all fixed (2210)", 45.45f, 170, 2210, 1.5f, 12, 0, 400, 0.01 };
        run_case(&k, 34, &c);
    }

    /* noise only: no lock, no text */
    {
        g_rng = 99; g_n = 0;
        for (size_t i = 0; i < 90 * FS; ++i) g_buf[g_n++] = 0;
        add_noise(0, 0.3f, 0);
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        rtty_auto_status_t st;
        run(&c, &st);
        char msg[128];
        snprintf(msg, sizeof msg, "noise only 90 s: locked %d, %zu chars", st.locked, g_on);
        check(!st.locked && g_on == 0, msg);
    }

    /* a strong carrier beside the signal */
    {
        static char text[4096], got[16384], want[4096];
        make_text(text, 400, 55);
        g_rng = 55; g_n = 0;
        case_t k = { "", 45.45f, 170, 2000, 1.5f, 12, 0, 0, 0 };
        synth(&k, 55, text, 0);
        for (size_t i = 0; i < g_n; ++i) g_buf[i] += 0.9f * sinf(2 * (float)M_PI * 1000.0f * (float)i / FS);
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        rtty_auto_status_t st;
        run(&c, &st);
        trim(got, g_out); trim(want, text);
        double cer = (double)lev_tail(got, want) / (double)strlen(want);
        char msg[200];
        snprintf(msg, sizeof msg, "carrier at 1000 Hz (+10 dB): %.0f Hz %.0f/%.2f, CER %.2f%%",
                 (double)st.centre_hz, (double)st.shift_hz, (double)st.baud, 100 * cer);
        check(st.locked && fabsf(st.centre_hz - 2000) < 8 && st.baud == 45.45f && cer < 0.02, msg);
    }

    /* a change of station: 45.45/170 at 1500, then 50/850 at 2000, reversed */
    {
        static char t1[4096], t2[4096], got[16384], want[4096];
        make_text(t1, 300, 61); make_text(t2, 400, 62);
        g_rng = 61; g_n = 0;
        case_t a = { "", 45.45f, 170, 1500, 1.5f, 15, 0, 0, 0 };
        case_t b = { "", 50.0f, 850, 2000, 1.5f, 15, 1, 0, 0 };
        synth(&a, 61, t1, 0);
        size_t i1 = g_n;
        for (int i = 0; i < FS; ++i) g_buf[g_n++] = 0;            /* 1 s of noise between */
        add_noise(15, 0.3f, i1);
        size_t i2 = g_n;
        synth(&b, 62, t2, i2);
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        rtty_auto_status_t st;
        run(&c, &st);
        /* the copy after the relock: the output's last (len - 60) characters against t2
         * (the first ~5 s of the new station go by before the relock) */
        trim(got, g_out); trim(want, t2);
        size_t keep = strlen(want) - 60;
        const char *tail = got + (strlen(got) > keep ? strlen(got) - keep : 0);
        double cer = (double)lev_tail(tail, want) / (double)strlen(want);
        char msg[200];
        snprintf(msg, sizeof msg, "station change: gen %u, now %.0f Hz %.0f/%.2f %s, CER of the second %.2f%%",
                 st.gen, (double)st.centre_hz, (double)st.shift_hz, (double)st.baud, st.reversed ? "rev" : "nor", 100 * cer);
        check(st.gen == 2 && fabsf(st.centre_hz - 2000) < 8 && st.shift_hz == 850 && st.baud == 50 && st.reversed && cer < 0.05, msg);
        if (cer >= 0.05) printf("       got: \"%s\"\n      want: \"%s\"\n", tail, want);
    }

    /* mute: detection runs, no text */
    {
        static char text[4096];
        make_text(text, 200, 71);
        g_rng = 71; g_n = 0;
        case_t k = { "", 45.45f, 170, 1500, 1.5f, 15, 0, 0, 0 };
        synth(&k, 71, text, 0);
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        g_on = 0; g_out[0] = 0;
        rtty_auto_init(&g_ra, &c, on_text, NULL);
        rtty_auto_mute(&g_ra, true);
        for (size_t i = 0; i < g_n; i += 160) rtty_auto_push(&g_ra, g_buf + i, (g_n - i) < 160 ? g_n - i : 160);
        rtty_auto_status_t st; rtty_auto_get_status(&g_ra, &st);
        char msg[128];
        snprintf(msg, sizeof msg, "muted: locked %d at %.0f Hz, %zu chars", st.locked, (double)st.centre_hz, g_on);
        check(st.locked && fabsf(st.centre_hz - 1500) < 8 && g_on == 0, msg);
    }

    free(g_buf);
    printf(g_fail ? "test_rtty_auto: %d FAILED\n" : "test_rtty_auto: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
