/* test_ism.c — host test of decoders/ism_rx on synthetic OOK transmissions at 32 kHz I/Q:
 * Nexus-TH, Fine Offset WH2, EV1527, an unknown PPM train, noise only. The transmitters are
 * written here from the protocol descriptions (rtl_433's nexus.c / fineoffset.c), the pulse
 * timing is the nominal one with a +-4 % clock error, an off-tune carrier, white noise. */
#include "ism_rx.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS 32000.0
static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static unsigned s_rng = 12345;
static double rnd(void) { s_rng = s_rng * 1664525u + 1013904223u; return (s_rng >> 8) / 16777216.0; }
static double gauss(void) { double u = rnd() + 1e-12, v = rnd(); return sqrt(-2 * log(u)) * cos(6.283185307 * v); }

static char s_lines[16][128]; static int s_nl;
static void cb(const char *l, void *u) { (void)u; if (s_nl < 16) snprintf(s_lines[s_nl++], 128, "%s", l); }

/* a pulse train (us) -> I/Q samples; the carrier is mistuned by off_hz, snr_db = peak over noise rms */
typedef struct { int n; double w[1500]; } seq_t;            /* alternating mark, space, mark, space, ... in us */
static void put(seq_t *s, double us) { s->w[s->n++] = us; }

static void render(ism_rx_t *rx, const seq_t *s, double off_hz, double amp, double noise, double clk)
{
    static int16_t buf[2 * 4096];
    double ph = 0;
    int nb = 0;
    #define EMIT(env) do { double I_ = amp * (env), c_ = cos(ph), s_ = sin(ph); ph += 6.283185307 * off_hz / FS; \
        double re = I_ * c_ + noise * gauss(), im = I_ * s_ + noise * gauss(); \
        buf[2 * nb] = (int16_t)re; buf[2 * nb + 1] = (int16_t)im; if (++nb == 4096) { ism_rx_process(rx, buf, 4096); nb = 0; } } while (0)
    for (int i = 0; i < 2000; ++i) EMIT(0);                                  /* 62 ms of noise first */
    for (int i = 0; i < s->n; ++i) {
        int len = (int)(s->w[i] * clk * 1e-6 * FS + 0.5);
        for (int k = 0; k < len; ++k) EMIT((i & 1) ? 0.0 : 1.0);
    }
    for (int i = 0; i < (int)(0.040 * FS); ++i) EMIT(0);                     /* the end gap */
    if (nb) ism_rx_process(rx, buf, (size_t)nb);
}

/* the same at 160 kHz (the wide path) */
static void render160(ism_rx_t *rx, const seq_t *s, double off_hz, double amp, double noise)
{
    static int16_t buf[2 * 4096];
    double ph = 0; int nb = 0;
    #define EMIT2(env) do { double I_ = amp * (env), c_ = cos(ph), s_ = sin(ph); ph += 6.283185307 * off_hz / 160000.0;         buf[2 * nb] = (int16_t)(I_ * c_ + noise * gauss()); buf[2 * nb + 1] = (int16_t)(I_ * s_ + noise * gauss());         if (++nb == 4096) { ism_rx_process_wide(rx, buf, 4096); nb = 0; } } while (0)
    for (int i = 0; i < 10000; ++i) EMIT2(0);
    for (int i = 0; i < s->n; ++i) {
        int len = (int)(s->w[i] * 1e-6 * 160000.0 + 0.5);
        for (int k = 0; k < len; ++k) EMIT2((i & 1) ? 0.0 : 1.0);
    }
    for (int i = 0; i < 200000 / 5 * 4; ++i) EMIT2(0);
    if (nb) ism_rx_process_wide(rx, buf, (size_t)nb);
}

static void ppm_row(seq_t *s, const uint8_t *b, int nbits, double mark, double g0, double g1, double sync)
{
    for (int i = 0; i < nbits; ++i) { put(s, mark); put(s, (b[i >> 3] >> (7 - (i & 7))) & 1 ? g1 : g0); }
    put(s, mark); put(s, sync);                                                /* the closing pulse and the sync gap */
}

static int has(const char *sub) { for (int i = 0; i < s_nl; ++i) if (strstr(s_lines[i], sub)) return 1; return 0; }
static void dump(void) { for (int i = 0; i < s_nl; ++i) printf("   > %s\n", s_lines[i]); }

int main(void)
{
    ism_rx_t *rx = ism_rx_create((float)FS, cb, NULL);
    CHECK(rx != NULL, "create");

    /* CRC-8 poly 0x31 init 0: the check value of "123456789" */
    CHECK(ism_crc8((const uint8_t *)"123456789", 9, 0x31, 0) == 0xA2, "crc8 check value %02X", ism_crc8((const uint8_t *)"123456789", 9, 0x31, 0));

    /* Nexus-TH id 0x5C, battery ok, ch 2, 21.7 C (217 = 0x0D9), 48 %: 5C 9 0D 9 F 30 -> bits */
    {
        uint8_t b[5] = { 0x5C, (uint8_t)(0x80 | (1 << 4) | 0x0), 0xD9, (uint8_t)(0xF0 | 0x03), 0x00 };
        b[1] |= 0x0;                                  /* temp high nibble 0 */
        b[3] = (uint8_t)(0xF0 | (48 >> 4)); b[4] = (uint8_t)((48 & 15) << 4);
        b[1] = (uint8_t)(0x80 | (1 << 4) | 0x0);      /* flags B=1 T=0 CC=01 ; temp bits 11..8 = 0 (in the low nibble) */
        seq_t s = { 0 };
        for (int r = 0; r < 12; ++r) ppm_row(&s, b, 36, 500, 1000, 2000, 4000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 1500, 6000, 150, 1.0);
        CHECK(has("Nexus-TH id 92 ch2 21.7 C 48 %"), "Nexus decoded"); if (!has("Nexus-TH")) dump();
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, -3000, 3000, 150, 1.04);
        CHECK(has("Nexus-TH id 92 ch2 21.7 C 48 %"), "Nexus decoded at +4 %% clock, -3 kHz, weaker"); if (!has("Nexus-TH")) dump();
        /* negative temperature: -5.3 C = -53 = 0xFCB (12 bit) */
        uint8_t c[5] = { 0x21, (uint8_t)(0x80 | 0x0F), 0xCB, (uint8_t)(0xF0 | 0x04), 0x30 };   /* ch1, humidity 0x43 = 67 */
        seq_t t = { 0 };
        for (int r = 0; r < 12; ++r) ppm_row(&t, c, 36, 500, 1000, 2000, 4000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &t, 0, 6000, 150, 1.0);
        CHECK(has("Nexus-TH id 33 ch1 -5.3 C 67 %"), "Nexus, negative temperature"); if (!has("Nexus-TH id 33")) dump();
    }

    /* the wide path: a transmitter 25 kHz off the dial, 40 kHz channel */
    {
        uint8_t b[5] = { 0x5C, 0x90, 0xD9, 0xF3, 0x00 };
        seq_t s = { 0 };
        for (int r = 0; r < 12; ++r) ppm_row(&s, b, 36, 500, 1000, 2000, 4000);
        ism_rx_set_bandwidth(rx, 40000.0f);
        s_nl = 0; ism_rx_reset(rx); render160(rx, &s, 25000, 6000, 400);
        CHECK(has("Nexus-TH id 92 ch2 21.7 C 48 %"), "Nexus 25 kHz off the dial, 40 kHz channel"); if (!has("Nexus-TH")) dump();
        s_nl = 0; ism_rx_reset(rx); render160(rx, &s, 0, 6000, 400);
        CHECK(has("Nexus-TH id 92"), "Nexus on the dial, 40 kHz channel");
    }

    /* Fine Offset WH2: id 0x7B, 19.4 C (194), 53 % */
    {
        uint8_t d[6]; d[0] = 0xFF;
        d[1] = (uint8_t)((4 << 4) | (0x7B >> 4)); d[2] = (uint8_t)(((0x7B & 15) << 4) | (194 >> 8)); d[3] = 194 & 255; d[4] = 53;
        d[5] = ism_crc8(d + 1, 4, 0x31, 0);
        seq_t s = { 0 };
        for (int p = 0; p < 2; ++p) {
            for (int i = 0; i < 48; ++i) { put(&s, (d[i >> 3] >> (7 - (i & 7))) & 1 ? 1524 : 544); put(&s, 1036); }
            s.w[s.n - 1] = 6000;
        }
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 800, 5000, 150, 1.0);
        CHECK(has("WH2 id 123 19.4 C 53 %"), "WH2 decoded"); if (!has("WH2")) dump();
        d[5] ^= 1; seq_t t = { 0 };
        for (int i = 0; i < 48; ++i) { put(&t, (d[i >> 3] >> (7 - (i & 7))) & 1 ? 1524 : 544); put(&t, 1036); }
        s_nl = 0; ism_rx_reset(rx); render(rx, &t, 0, 5000, 150, 1.0);
        CHECK(!has("WH2 id"), "a bad CRC is not decoded");
    }

    /* EV1527: id 0xA5C3E, key 0x8, T = 320 us, 4 frames */
    {
        uint32_t v = (0xA5C3Eu << 4) | 0x8;
        seq_t s = { 0 };
        for (int f = 0; f < 4; ++f) {
            put(&s, 320); put(&s, 31 * 320);
            for (int i = 23; i >= 0; --i) { if ((v >> i) & 1) { put(&s, 3 * 320); put(&s, 320); } else { put(&s, 320); put(&s, 3 * 320); } }
        }
        put(&s, 320); put(&s, 40000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, -2000, 5000, 150, 1.0);
        CHECK(has("EV1527 id A5C3E key 8"), "EV1527 decoded"); if (!has("EV1527")) dump();
    }

    /* Prologue: type 9, id 0xA7, battery ok, ch 1, 18.3 C (183) , 55 %; and -4.2 C without humidity */
    {
        uint8_t b[5] = { 0x9A, (uint8_t)(0x70 | 0x08), (uint8_t)(183 >> 4), (uint8_t)(((183 & 15) << 4) | (55 >> 4)), (uint8_t)((55 & 15) << 4) };
        seq_t s = { 0 };
        for (int r = 0; r < 7; ++r) ppm_row(&s, b, 36, 500, 2000, 4000, 9000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 1000, 6000, 150, 1.0);
        CHECK(has("Prologue id 167 ch1 18.3 C 55 %"), "Prologue decoded"); if (!has("Prologue")) dump();
        int t = -42 & 0xfff;
        uint8_t c[5] = { 0x51, (uint8_t)(0x00 | 0x02), (uint8_t)(t >> 4), (uint8_t)(((t & 15) << 4) | 0x0c), 0xc0 };
        seq_t u = { 0 };
        for (int r = 0; r < 7; ++r) ppm_row(&u, c, 36, 500, 2000, 4000, 9000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &u, 0, 6000, 150, 1.03);
        CHECK(has("Prologue id 16 ch3 -4.2 C BAT LOW"), "Prologue, negative, no humidity, low battery"); if (!has("Prologue id 16")) dump();
    }

    /* Acurite 609TXC: id 0x4B, 21.5 C (215), 47 %, checksum */
    {
        uint8_t b[5] = { 0x4B, 0x20 | 0x00, 215, 47, 0 };
        b[1] = (uint8_t)(0x20 | (215 >> 8)); b[4] = (uint8_t)(b[0] + b[1] + b[2] + b[3]);
        seq_t s = { 0 };
        for (int r = 0; r < 5; ++r) ppm_row(&s, b, 40, 500, 1000, 2000, 6000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 0, 6000, 150, 1.0);
        CHECK(has("Acurite-609 id 75 21.5 C 47 %"), "Acurite 609 decoded"); if (!has("Acurite-609")) dump();
    }

    /* Oregon Scientific v2.1 THN132N: ch 1, house 0xBC, 22.6 C; and THGR122N with 41 %; both preamble alignments */
    for (int variant = 0; variant < 4; ++variant) {
        int thgr = variant >> 1, align = variant & 1;
        uint8_t nib[24]; int nn = 0;
        if (!thgr) { nib[nn++] = 0xE; nib[nn++] = 0xC; nib[nn++] = 4; nib[nn++] = 0; }
        else { nib[nn++] = 0x1; nib[nn++] = 0xD; nib[nn++] = 2; nib[nn++] = 0; }
        nib[nn++] = 1; nib[nn++] = 0xC; nib[nn++] = 0xB; nib[nn++] = 0x0;
        nib[nn++] = 6; nib[nn++] = 2; nib[nn++] = 2; nib[nn++] = 0;            /* 22.6 C: tenths 6, units 2, tens 2, sign 0 */
        if (thgr) { nib[nn++] = 1; nib[nn++] = 4; nib[nn++] = 0; }  /* humidity 41: units nibble first, then tens; one spare nibble */
        unsigned sum = 0; for (int i = 0; i < nn; ++i) sum += nib[i];
        nib[nn++] = (uint8_t)(sum & 15); nib[nn++] = (uint8_t)((sum >> 4) & 15); nib[nn++] = 0; nib[nn++] = 0;
        uint8_t sl[400]; int ns = 0;
        for (int i = 0; i < 16; ++i) { sl[ns++] = align ? 0 : 1; sl[ns++] = align ? 1 : 0; }
        if (align) { /* the 0101 preamble ends on a 1: the sync starts after it */ }
        static const uint8_t sy[8] = { 1, 0, 0, 1, 1, 0, 0, 1 };
        for (int i = 0; i < 8; ++i) sl[ns++] = sy[i];
        for (int i = 0; i < nn; ++i) for (int k = 0; k < 4; ++k) { int bit = (nib[i] >> k) & 1; sl[ns++] = bit ? 0 : 1; sl[ns++] = bit ? 1 : 0; }
        sl[ns++] = 0; sl[ns++] = 0;
        seq_t s = { 0 };
        for (int rep = 0; rep < 2; ++rep) {
            int i = 0; while (i < ns && !sl[i]) ++i;                          /* starts on the first pulse */
            for (; i < ns;) {
                int j = i; while (j < ns && sl[j]) ++j; put(&s, (j - i) * 488.0 - 50);
                int k = j; while (k < ns && !sl[k]) ++k; put(&s, (k - j) * 488.0 + 50); i = k;
            }
            s.w[s.n - 1] = 3000;
        }
        s.w[s.n - 1] = 40000;
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 500, 6000, 150, variant == 1 ? 1.03 : 1.0);
        CHECK(has(thgr ? "THGR122N/228N id 188 ch1 22.6 C 41 %" : "THN132N/THR228N id 188 ch1 22.6 C"), "Oregon v2.1 variant %d", variant); if (s_nl == 0 || !has("Oregon")) dump();
    }

    /* an unknown PPM train: analysed */
    {
        uint8_t b[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
        seq_t s = { 0 };
        for (int r = 0; r < 4; ++r) ppm_row(&s, b, 32, 400, 800, 1600, 9000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 0, 5000, 150, 1.0);
        CHECK(has("OOK 406-406/813-1594 PPM 32b:DEADBEEF"), "unknown PPM analysed, short form"); dump();
        for (int i = 0; i < s_nl; ++i) CHECK(strlen(s_lines[i]) + 5 <= 53, "fits a screen line with the time: '%s'", s_lines[i]);
    }

    /* noise only, and a strong unmodulated carrier: no output */
    {
        seq_t s = { 0 };
        put(&s, 1); put(&s, 400000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &s, 0, 0, 300, 1.0);
        CHECK(s_nl == 0, "noise only: no output (%d)", s_nl);
        seq_t c = { 0 }; put(&c, 200000); put(&c, 1000);
        s_nl = 0; ism_rx_reset(rx); render(rx, &c, 0, 8000, 150, 1.0);
        CHECK(s_nl == 0, "a steady carrier: no output (%d)", s_nl); if (s_nl) dump();
        for (int r = 0; r < 60; ++r) { s_nl = 0; ism_rx_reset(rx); render(rx, &s, 0, 0, r % 2 ? 300 : 40, 1.0); CHECK(s_nl == 0, "noise only %d", r); if (s_nl) dump(); }
    }

    /* noise only through the wide path */
    {
        seq_t s = { 0 }; put(&s, 1); put(&s, 300000);
        ism_rx_set_bandwidth(rx, 40000.0f);
        for (int r = 0; r < 30; ++r) { s_nl = 0; ism_rx_reset(rx); render160(rx, &s, 0, 0, r % 2 ? 400 : 60); CHECK(s_nl == 0, "wide noise only %d", r); if (s_nl) dump(); }
    }

    /* the sender key: one line per sensor or remote key on the screen */
    {
        static const char *const L[][2] = {
            { "Nexus-TH id 229 ch1 16.9 C 14 %", "Nexus-TH id 229 ch1 " },
            { "Prologue id 16 ch3 -4.2 C BAT LOW", "Prologue id 16 ch3 " },
            { "Acurite-609 id 75 21.5 C 47 %", "Acurite-609 id 75 " },
            { "Oregon THGR122N/228N id 188 ch1 22.6 C 41 %", "Oregon THGR122N/228N id 188 ch1 " },
            { "WH2 id 123 19.4 C 53 %", "WH2 id 123 " },
            { "EV1527 id A5C3E key 8 (4 frames)", "EV1527 id A5C3E key 8 " },
        };
        char k[48];
        for (unsigned i = 0; i < sizeof L / sizeof L[0]; ++i)
            CHECK(ism_line_key(L[i][0], k, sizeof k) && !strcmp(k, L[i][1]), "key of '%s': '%s'", L[i][0], k);
        CHECK(ism_line_key("OOK 27p mark 469-531 us gap 969-2000 us PPM 26b:E580A680", k, sizeof k) == 0, "an analysed train has no key");
        CHECK(ism_line_key("Nexus-TH id 229 ch1 16.9 C 14 %", k, 10) == 0, "key too long for the buffer: 0");
    }
    ism_rx_destroy(rx);
    printf(g_fail ? "ism: FAILED (%d)\n" : "ism: OK\n", g_fail);
    return g_fail != 0;
}
