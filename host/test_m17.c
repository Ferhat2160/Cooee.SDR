/* test_m17.c — M17 receiver (decoders/m17_rx.c), phase 1.
 *
 * A transmitter built from the spec (frames, FEC, interleaving, randomizer;
 * RRC-shaped 4FSK at 4800 Bd, +-2.4 kHz) feeds the firmware's 32 kHz I/Q tap
 * (dsp/sonde_iq.c) at 160 kHz with a mistuning offset, a symbol-clock error
 * and white Gaussian noise. Checks:
 *   CRC, Golay, address, interleaver vectors from the spec;
 *   a voice stream: callsigns, TYPE, META text, length; joined late (LICH);
 *   an SMS packet over several frames;
 *   +-1 kHz offset and +-100 ppm symbol rate (the spec's tolerances);
 *   sensitivity over CNR (12.5 kHz);
 *   noise and random 4FSK without frames: no events.
 *   ./test_m17 [quick] | dump file.sym (the test frames' symbols) | dumpiq file.s16 (32 kHz I/Q, m17_m7)
 */
#include "sonde_iq.h"
#include "m17_rx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FS      160000.0
#define BLOCK   2048
#define AMP     3277.0          /* -20 dBFS peak */

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd32(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 16); }
static double urand(void) { return ((rnd32() >> 8) + 0.5) * (1.0 / 16777216.0); }
static double gauss(void) { return sqrt(-2.0 * log(urand())) * cos(2.0 * M_PI * urand()); }

/* ------------------------------------------------------------------ transmitter (from the spec) */
#define MAXSYM 40000
static int8_t g_sym[MAXSYM];
static int g_nsym;

static void put_sym(int8_t s) { if (g_nsym < MAXSYM) g_sym[g_nsym++] = s; }
static void put_dibits_word(uint16_t w)
{
    static const int8_t M[4] = { 1, 3, -1, -3 };            /* 00 +1, 01 +3, 10 -1, 11 -3 */
    for (int k = 0; k < 8; ++k) put_sym(M[w >> (14 - 2 * k) & 3]);
}
static void preamble(void) { for (int i = 0; i < 192; ++i) put_sym(i & 1 ? -3 : 3); }
static void eot(void) { for (int i = 0; i < 24; ++i) put_dibits_word(m17_eot); }

/* 368 type-3 bits -> interleave -> randomize -> sync + 184 symbols */
static void frame(uint16_t sync, const uint8_t *t3)
{
    static const int8_t M[4] = { 1, 3, -1, -3 };
    put_dibits_word(sync);
    uint8_t t4[368];
    for (int i = 0; i < 368; ++i) t4[i] = (uint8_t)(t3[m17_interleave_index(i)] ^ m17_rand_bit(i));
    for (int k = 0; k < 184; ++k) put_sym(M[t4[2 * k] << 1 | t4[2 * k + 1]]);
}

static void bytes_bits(const uint8_t *b, int nbits, uint8_t *o) { for (int i = 0; i < nbits; ++i) o[i] = b[i / 8] >> (7 - i % 8) & 1; }

typedef struct { uint8_t l[30]; } lsf_t;

static lsf_t make_lsf(const char *dst, const char *src, uint16_t type, const uint8_t meta[14])
{
    lsf_t f; memset(&f, 0, sizeof f);
    CHECK(m17_callsign_encode(dst, f.l) && m17_callsign_encode(src, f.l + 6), "encode %s %s", dst, src);
    f.l[12] = (uint8_t)(type >> 8); f.l[13] = (uint8_t)type;
    if (meta) memcpy(f.l + 14, meta, 14);
    uint16_t c = m17_crc(f.l, 28); f.l[28] = (uint8_t)(c >> 8); f.l[29] = (uint8_t)c;
    return f;
}

static void tx_lsf(const lsf_t *f)
{
    uint8_t b[240], t3[368];
    bytes_bits(f->l, 240, b);
    CHECK(m17_conv_encode(b, 240, m17_p1, 61, t3, 368) == 368, "P1 368");
    frame(m17_sync_lsf, t3);
}

static void tx_stream_frame(const lsf_t *f, int fn, bool last, const uint8_t payload[16])
{
    uint8_t t3[368], lich[6], b[144];
    int cnt = fn % 6;
    memcpy(lich, f->l + 5 * cnt, 5); lich[5] = (uint8_t)(cnt << 5);
    for (int w = 0; w < 4; ++w) {
        uint16_t d = w & 1 ? (uint16_t)((lich[3 * (w / 2) + 1] & 0x0F) << 8 | lich[3 * (w / 2) + 2])
                           : (uint16_t)(lich[3 * (w / 2)] << 4 | lich[3 * (w / 2) + 1] >> 4);
        uint32_t cw = m17_golay24_encode(d);
        for (int k = 0; k < 24; ++k) t3[24 * w + k] = cw >> (23 - k) & 1;
    }
    uint8_t d[18];
    uint16_t v = (uint16_t)((fn & 0x7FFF) | (last ? 0x8000 : 0));
    d[0] = (uint8_t)(v >> 8); d[1] = (uint8_t)v; memcpy(d + 2, payload, 16);
    bytes_bits(d, 144, b);
    CHECK(m17_conv_encode(b, 144, m17_p2, 12, t3 + 96, 272) == 272, "P2 272");
    frame(m17_sync_str, t3);
}

static void tx_packet(const uint8_t *data, int n)          /* data incl. type specifier; CRC added */
{
    uint8_t buf[830];
    memcpy(buf, data, (size_t)n);
    uint16_t c = m17_crc(buf, (size_t)n); buf[n] = (uint8_t)(c >> 8); buf[n + 1] = (uint8_t)c;
    int len = n + 2, nf = (len + 24) / 25;
    for (int i = 0; i < nf; ++i) {
        uint8_t ch[26] = { 0 }, b[206], t3[368];
        int left = len - 25 * i, k = left > 25 ? 25 : left;
        memcpy(ch, buf + 25 * i, (size_t)k);
        ch[25] = i == nf - 1 ? (uint8_t)((1u << 7) | (unsigned)k << 2) : (uint8_t)(i << 2);
        bytes_bits(ch, 206, b);
        CHECK(m17_conv_encode(b, 206, m17_p3, 8, t3, 368) == 368, "P3 368");
        frame(m17_sync_pkt, t3);
    }
}

/* META text blocks: control byte (need << 4 | block bit) + 13 characters */
static void meta_text_block(const char *msg, int blk, uint8_t meta[14])
{
    int n = (int)strlen(msg), nb = (n + 12) / 13; if (nb > 4) nb = 4;
    meta[0] = (uint8_t)(((1u << nb) - 1) << 4 | 1u << blk);
    for (int i = 0; i < 13; ++i) { int j = 13 * blk + i; meta[1 + i] = (uint8_t)(j < n ? msg[j] : ' '); }
}

/* ------------------------------------------------------------------ channel + receiver */
typedef struct { double off_hz, ppm, cnr_db; } chan_t;

#define MAXEV 64
static m17_event_t g_ev[MAXEV];
static int g_nev;
static void on_ev(const m17_event_t *e, void *u) { (void)u; if (g_nev < MAXEV) g_ev[g_nev++] = *e; }

static sonde_iq_t g_sq;
static sonde_iq_sample_t g_ring[SONDE_IQ_RING_DEFAULT];
static m17_rx_t *g_rx;
static int16_t g_lr[2 * BLOCK]; static int g_nlr;
static double g_ph;

static FILE *g_dump;
static void flush_block(void)
{
    sonde_iq_process(&g_sq, g_lr, (size_t)g_nlr);
    g_nlr = 0;
    sonde_iq_sample_t buf[512]; size_t k;
    while ((k = sonde_iq_read(&g_sq, buf, 512)) > 0) {
        if (g_dump) fwrite(buf, sizeof buf[0], k, g_dump);
        m17_rx_process(g_rx, (const int16_t *)buf, k);
    }
}
static int16_t clip16(double v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)lrint(v); }
static void put(double I, double Q, double sg)
{
    I += sg * gauss(); Q += sg * gauss();
    g_lr[2 * g_nlr] = clip16(Q); g_lr[2 * g_nlr + 1] = clip16(I);
    if (++g_nlr == BLOCK) flush_block();
}
static double sigma_for(const chan_t *c)
{
    if (c->cnr_db > 200) return 0.0;
    double n125 = AMP * AMP / pow(10.0, c->cnr_db / 10.0);
    return sqrt(n125 * FS / 12500.0 / 2.0);
}

static void rx_begin(void)
{
    g_nev = 0; g_nlr = 0; g_ph = urand() * 2 * M_PI;
    sonde_iq_init(&g_sq, g_ring, SONDE_IQ_RING_DEFAULT);
    sonde_iq_set_shift(&g_sq, 0.0f);
    sonde_iq_enable(&g_sq, 1);
    g_rx = m17_rx_create(SONDE_IQ_FS_OUT, on_ev, NULL);
}
static void rx_end(void) { if (g_nlr) flush_block(); }

/* RRC (alpha 0.5) table, 64 points per symbol, +-6 symbols; DC gain 1 */
#define RT_SPAN 6
#define RT_RES 64
static double g_rt[2 * RT_SPAN * RT_RES + 1];
static void rrc_table(void)
{
    double a = 0.5, s = 0;
    for (int i = 0; i <= 2 * RT_SPAN * RT_RES; ++i) {
        double t = (double)(i - RT_SPAN * RT_RES) / RT_RES, h;
        if (fabs(t) < 1e-9) h = 1 - a + 4 * a / M_PI;
        else if (fabs(fabs(t) - 1 / (4 * a)) < 1e-9) h = a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
        else h = (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
        g_rt[i] = h;
    }
    for (int k = -RT_SPAN; k <= RT_SPAN; ++k) s += g_rt[(k + RT_SPAN) * RT_RES];
    for (int i = 0; i <= 2 * RT_SPAN * RT_RES; ++i) g_rt[i] /= s;
}

/* the symbols g_sym[from..to) as 4FSK (+ silence noise before/after) */
static void modulate(const chan_t *c, int from, int to, double lead_s, double tail_s)
{
    double sg = sigma_for(c);
    for (long i = 0; i < (long)(lead_s * FS); ++i) put(0, 0, sg);
    double T = FS / (4800.0 * (1.0 + c->ppm * 1e-6));
    long ns = (long)((to - from) * T);
    for (long i = 0; i < ns; ++i) {
        double ts = i / T;                                   /* time in symbols */
        int k0 = (int)floor(ts);
        double f = 0;
        for (int k = k0 - RT_SPAN + 1; k <= k0 + RT_SPAN; ++k) {
            if (k < 0 || k >= to - from) continue;
            double x = (ts - k) * RT_RES + RT_SPAN * RT_RES;
            int xi = (int)x; double fr = x - xi;
            if (xi < 0 || xi >= 2 * RT_SPAN * RT_RES) continue;
            f += g_sym[from + k] * (g_rt[xi] * (1 - fr) + g_rt[xi + 1] * fr);
        }
        g_ph += 2 * M_PI * (f * 800.0 + c->off_hz) / FS;
        if (g_ph > M_PI) g_ph -= 2 * M_PI;
        if (g_ph < -M_PI) g_ph += 2 * M_PI;
        put(AMP * cos(g_ph), AMP * sin(g_ph), sg);
    }
    for (long i = 0; i < (long)(tail_s * FS); ++i) put(0, 0, sg);
}

static const m17_event_t *find(int kind)
{
    for (int i = 0; i < g_nev; ++i) if (g_ev[i].kind == kind) return &g_ev[i];
    return NULL;
}

/* ------------------------------------------------------------------ test signals */
static const char *TEXT = "Cooee SDR M17 test, three blocks";
#define VOICE_TYPE (1u | 2u << 1 | 0u << 3 | 0u << 5 | 3u << 7)       /* stream, voice, no enc, text, CAN 3 */

static int g_lsf_at;                                           /* symbol index where the LSF frame starts */
static void build_stream(int nframes)
{
    g_nsym = 0;
    uint8_t meta[14];
    meta_text_block(TEXT, 0, meta);
    lsf_t f = make_lsf("@ALL", "VK3ABC", VOICE_TYPE, meta);
    preamble();
    g_lsf_at = g_nsym;
    tx_lsf(&f);
    uint8_t pl[16];
    for (int fn = 0; fn < nframes; ++fn) {
        if (fn % 6 == 0) { meta_text_block(TEXT, (fn / 6) % 3, meta); f = make_lsf("@ALL", "VK3ABC", VOICE_TYPE, meta); }
        for (int i = 0; i < 16; ++i) pl[i] = (uint8_t)rnd32();
        tx_stream_frame(&f, fn, fn == nframes - 1, pl);
    }
    eot();
}

static const char *SMS = "Hello from the Cooee SDR test: this SMS spans three packet frames.";
static void build_packet(void)
{
    g_nsym = 0;
    uint8_t meta[14] = { 0 };
    lsf_t f = make_lsf("VK3XYZ", "VK3ABC", 0u | 0u << 7, meta);   /* packet, CAN 0 */
    preamble(); tx_lsf(&f);
    uint8_t d[200]; int n = 0;
    d[n++] = 0x05;
    memcpy(d + n, SMS, strlen(SMS) + 1); n += (int)strlen(SMS) + 1;
    tx_packet(d, n);
    eot();
}

/* ------------------------------------------------------------------ tests */
static void test_vectors(void)
{
    CHECK(m17_crc((const uint8_t *)"", 0) == 0xFFFF, "crc empty");
    CHECK(m17_crc((const uint8_t *)"A", 1) == 0x206E, "crc A %04X", m17_crc((const uint8_t *)"A", 1));
    CHECK(m17_crc((const uint8_t *)"123456789", 9) == 0x772B, "crc 123456789");
    uint8_t all[256]; for (int i = 0; i < 256; ++i) all[i] = (uint8_t)i;
    CHECK(m17_crc(all, 256) == 0x1C31, "crc 0..255");
    uint8_t a[6]; char s[M17_CALL_MAX + 1];
    CHECK(m17_callsign_encode("AB1CD", a) && a[0] == 0 && a[1] == 0 && a[2] == 0 && a[3] == 0x9F && a[4] == 0xDD && a[5] == 0x51, "AB1CD = 0x9fdd51");
    m17_callsign_decode(a, s); CHECK(strcmp(s, "AB1CD") == 0, "decode AB1CD: %s", s);
    CHECK(m17_callsign_encode("@ALL", a) && a[0] == 0xFF && a[5] == 0xFF, "@ALL");
    m17_callsign_decode(a, s); CHECK(strcmp(s, "@ALL") == 0, "decode @ALL");
    CHECK(m17_callsign_encode("#A", a), "#A");
    CHECK(a[0] == 0xEE && a[1] == 0x6B && a[2] == 0x28 && a[3] == 0 && a[4] == 0 && a[5] == 1, "#A = 0xEE6B28000001");
    m17_callsign_decode(a, s); CHECK(strcmp(s, "#A") == 0, "decode #A: %s", s);
    CHECK(m17_callsign_encode(".........", a) && a[0] == 0xEE && a[1] == 0x6B && a[2] == 0x27 && a[5] == 0xFF, "......... = 0xEE6B27FFFFFF");
    CHECK(!m17_callsign_encode("   ", a) && !m17_callsign_encode("ABCDEFGHIJ", a) && !m17_callsign_encode("A_B", a), "rejects");
    CHECK(m17_callsign_encode("vk3abc", a), "lowercase"); m17_callsign_decode(a, s); CHECK(strcmp(s, "VK3ABC") == 0, "upper %s", s);
    /* interleaver: a permutation; spec index 1 = 137 */
    uint8_t seen[368] = { 0 }; int dup = 0;
    for (int i = 0; i < 368; ++i) { int j = m17_interleave_index(i); dup += seen[j]; seen[j] = 1; }
    CHECK(dup == 0 && m17_interleave_index(1) == 137 && m17_interleave_index(2) == 90, "QPP interleaver");
    /* Golay: every pattern of up to 3 errors corrected, 4 errors never miscorrected */
    int bad = 0, mis = 0;
    for (int t = 0; t < 2000; ++t) {
        uint16_t d = (uint16_t)(rnd32() & 0xFFF), o;
        uint32_t cw = m17_golay24_encode(d);
        CHECK(__builtin_popcount(cw) % 2 == 0, "even weight");
        int ne = t % 5; uint32_t e = 0;
        while (__builtin_popcount(e) < ne) e |= 1u << (rnd32() % 24);
        int r = m17_golay24_decode(cw ^ e, &o);
        if (ne <= 3 && (r != ne || o != d)) bad++;
        if (ne == 4 && r >= 0) mis++;
    }
    CHECK(bad == 0 && mis == 0, "golay: %d not corrected, %d of 4 errors accepted", bad, mis);
}

static void test_stream(const chan_t *c, const char *what, bool quiet)
{
    build_stream(30);
    rx_begin();
    modulate(c, 0, g_nsym, 0.1, 0.3);
    rx_end();
    const m17_event_t *s = find(M17_EV_STREAM), *t = find(M17_EV_TEXT), *e = find(M17_EV_STREAM_END);
    CHECK(s && !s->late && strcmp(s->src, "VK3ABC") == 0 && strcmp(s->dst, "@ALL") == 0 && s->stream == 1 &&
          s->data_type == M17_DT_VOICE && s->can == 3, "%s: stream start (%s %s)", what, s ? s->src : "-", s ? s->dst : "-");
    CHECK(t && strcmp(t->text, TEXT) == 0, "%s: META text '%s'", what, t ? t->text : "-");
    CHECK(e && e->frames == 30, "%s: stream end, %d frames", what, e ? e->frames : -1);
    if (!quiet && s) printf("  %-28s offset %+6.0f Hz (true %+5.0f), frames %d, missed syncs %d, BER %.3f\n", what,
                            (double)s->freq_offset_hz, c->off_hz, e ? e->frames : -1, e ? e->missed : -1, e ? (double)e->ber : -1.0);
    m17_rx_destroy(g_rx);
}

static void test_late(void)
{
    build_stream(40);
    chan_t c = { 300, 0, 300 };
    rx_begin();
    modulate(&c, g_lsf_at + 192 * 4 + 100, g_nsym, 0.05, 0.3);   /* from inside the 4th stream frame */
    rx_end();
    const m17_event_t *s = find(M17_EV_STREAM), *e = find(M17_EV_STREAM_END);
    CHECK(s && s->late && strcmp(s->src, "VK3ABC") == 0, "late join: LSF from the LICH");
    CHECK(e && e->frames >= 34 && e->frames <= 36, "late join: %d frames", e ? e->frames : -1);
    m17_rx_destroy(g_rx);
}

static void test_packet(const chan_t *c)
{
    build_packet();
    rx_begin();
    modulate(c, 0, g_nsym, 0.1, 0.3);
    rx_end();
    const m17_event_t *p = find(M17_EV_PACKET);
    CHECK(p && p->proto == 5 && strcmp(p->text, SMS) == 0 && strcmp(p->src, "VK3ABC") == 0 && strcmp(p->dst, "VK3XYZ") == 0 &&
          p->frames == 3 && p->stream == 0, "SMS packet: '%s'", p ? p->text : "-");
    m17_rx_destroy(g_rx);
}

/* fraction of streams received (start + end with all frames) and packets at a CNR */
static void sensitivity(bool quick)
{
    static const double CNR[] = { 2, 4, 6, 8, 10, 12, 18 };
    int runs = quick ? 4 : 12;
    printf("  CNR(12.5 kHz)  stream start  all frames  packet\n");
    for (unsigned i = 0; i < sizeof CNR / sizeof CNR[0]; ++i) {
        int ok_s = 0, ok_f = 0, ok_p = 0;
        for (int r = 0; r < runs; ++r) {
            chan_t c = { (r % 3 - 1) * 700.0, (r % 2 ? 80 : -80), CNR[i] };
            build_stream(12); rx_begin(); modulate(&c, 0, g_nsym, 0.1, 0.3); rx_end();
            const m17_event_t *s = find(M17_EV_STREAM), *e = find(M17_EV_STREAM_END);
            ok_s += s && strcmp(s->src, "VK3ABC") == 0;
            ok_f += e && e->frames == 12;
            m17_rx_destroy(g_rx);
            build_packet(); rx_begin(); modulate(&c, 0, g_nsym, 0.1, 0.3); rx_end();
            const m17_event_t *p = find(M17_EV_PACKET);
            ok_p += p && strcmp(p->text, SMS) == 0;
            m17_rx_destroy(g_rx);
        }
        printf("  %5.0f dB        %3d %%         %3d %%       %3d %%\n", CNR[i], 100 * ok_s / runs, 100 * ok_f / runs, 100 * ok_p / runs);
        if (CNR[i] >= 8) CHECK(ok_s == runs && ok_f == runs && ok_p == runs, "all decoded at %.0f dB", CNR[i]);
    }
}

static void test_false(bool quick)
{
    chan_t c = { 0, 0, 10 };
    rx_begin();
    g_nsym = 0;
    for (int i = 0; i < (quick ? 4800 * 5 : 4800 * 8) && g_nsym < MAXSYM; ++i) put_sym((int8_t)(2 * (int)(rnd32() % 4) - 3));
    modulate(&c, 0, g_nsym, quick ? 5 : 30, 0);                   /* noise, then random 4FSK */
    rx_end();
    m17_stats_t st; m17_rx_get_stats(g_rx, &st);
    CHECK(g_nev == 0, "noise and random 4FSK: %d events (first: %s)", g_nev, g_nev ? g_ev[0].src : "");
    printf("  false-alarm run: %lu sync candidates, LSF CRC fails %lu, no events\n", (unsigned long)st.syncs, (unsigned long)st.lsf_bad);
    m17_rx_destroy(g_rx);
}

int main(int argc, char **argv)
{
    bool quick = argc > 1 && strcmp(argv[1], "quick") == 0;
    if (getenv("M17_SEED")) g_rng += strtoull(getenv("M17_SEED"), NULL, 0) * 0x2545F4914F6CDD1Dull;
    rrc_table();
    if (argc > 2 && strcmp(argv[1], "dump") == 0) {          /* symbols of the test frames, for an outside check */
        FILE *f = fopen(argv[2], "wb");
        build_stream(6); fwrite(g_sym, 1, (size_t)g_nsym, f);
        build_packet(); fwrite(g_sym, 1, (size_t)g_nsym, f);
        fclose(f);
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "dumpiq") == 0) {        /* 32 kHz I/Q for m17_m7: noise, a stream, a packet, noise */
        g_dump = fopen(argv[2], "wb");
        chan_t c = { 300, 20, 12 };
        build_stream(60); rx_begin(); modulate(&c, 0, g_nsym, 10.0, 0.0);
        build_packet(); modulate(&c, 0, g_nsym, 0.5, 10.0); rx_end();
        printf("dumpiq: %d events\n", g_nev);
        fclose(g_dump);
        return 0;
    }
    printf("m17: state %zu bytes\n", m17_rx_state_size());
    test_vectors();
    chan_t clean = { 0, 0, 300 };
    test_stream(&clean, "clean", false);
    chan_t lo = { -1000, -100, 300 }, hi = { 1000, 100, 300 }, noisy = { 400, 50, 14 };
    test_stream(&lo, "-1 kHz, -100 ppm", false);
    test_stream(&hi, "+1 kHz, +100 ppm", false);
    test_stream(&noisy, "CNR 14 dB", false);
    test_late();
    test_packet(&clean);
    test_packet(&hi);
    sensitivity(quick);
    test_false(quick);
    printf("m17: %s\n", g_fail ? "FAILED" : "OK");
    return g_fail != 0;
}
