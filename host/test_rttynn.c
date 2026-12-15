/* test_rttynn.c — RTTY-DEEP neural RTTY model (decoders/rttynn_net.c).
 *
 * Golden: rttynn_golden.bin (tools/rtty_nn/export.py) holds a 4 s clip of
 * synthetic RTTY at -6 dB, the Python front end's magnitudes for it, the
 * normalised network input, and the network's log-probabilities with the int8
 * weights as stored. Checks:
 *   1. the C front end against the Python magnitudes (whole clip, and pushed
 *      in odd-sized pieces: the same frames);
 *   2. the C network on the Python magnitudes (stored as half floats, as
 *      on the radio): the log-probabilities, the best class per frame, the
 *      decoded text; the same from a ring that wraps;
 *   3. the whole C chain (audio -> codes) gives the same codes as Python;
 *   4. the step count matches rttynn_net_units(); a cancelled run leaves the
 *      net reusable;
 *   5. streaming (rttynn_rx): a minute of text through 8 s windows every 4 s,
 *      pushed 160 samples at a time with one model step per push (about the
 *      radio's pace): exact at +10 dB (no character lost or doubled at the
 *      window joins), few errors at -6 and -9 dB (SNR in 2500 Hz); reversed
 *      tones; 30 Hz off tune; noise alone gives no text.
 *
 *   ./test_rttynn [GOLDEN]
 */
#include "rttynn_net.h"
#include "rttynn_rx.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static void *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc(*len);
    if (fread(p, 1, *len, f) != *len) { free(p); p = NULL; }
    fclose(f);
    return p;
}

/* CTC collapse: best classes -> codes */
static int collapse(const uint8_t *best, int n, uint8_t *codes)
{
    int k = 0, prev = RTTYNN_BLANK;
    for (int i = 0; i < n; ++i) {
        if (best[i] != prev && best[i] != RTTYNN_BLANK) codes[k++] = best[i];
        prev = best[i];
    }
    return k;
}

/* Baudot (US-TTY), unshift on space, as rttynn.decode */
static void decode(const uint8_t *c, int n, char *out)
{
    static const char L[] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV\0";
    static const char F[] = "\0" "3\n- \a87\r$4',!:(5\")2#6019?&\0./;\0";
    int figs = 0, k = 0;
    for (int i = 0; i < n; ++i) {
        if (c[i] == 0x1F) { figs = 0; continue; }
        if (c[i] == 0x1B) { figs = 1; continue; }
        char ch = (figs ? F : L)[c[i]];
        if (ch == ' ') figs = 0;
        if (ch == 0 || ch == '\r' || ch == '\a') continue;
        out[k++] = ch;
    }
    out[k] = 0;
}

static int run_ring(rttynn_net_t *net, const rttynn_half_t *ring, int cap, int start, int T, float *logp)
{
    rttynn_net_begin(net, ring, cap, start, T, logp);
    int steps = 0;
    while (!rttynn_net_step(net, 1)) steps++;
    return steps + 1;
}

static rttynn_half_t *s_ring;
static int run(rttynn_net_t *net, const float *spec, int T, float *logp)
{
    for (int i = 0; i < T * RTTYNN_NBINS; ++i) s_ring[i] = (rttynn_half_t)spec[i];
    return run_ring(net, s_ring, T, 0, T, logp);
}

/* ------------------------------------------------------------ streaming */

static uint64_t g_rng = 88172645463325252ull;
static double urand(void)
{
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
    return ((g_rng >> 11) + 0.5) * (1.0 / 9007199254740992.0);
}
static double gauss(void) { return sqrt(-2.0 * log(urand())) * cos(2 * M_PI * urand()); }

#define SFS 16000
#define SMAX (SFS * 120)
static float *s_audio;
static size_t s_n;
static double s_phase;

static void put_bit(double hz, double bits)
{
    size_t n = (size_t)(bits * SFS / 45.45 + 0.5);
    for (size_t i = 0; i < n && s_n < SMAX; ++i) {
        s_audio[s_n++] = (float)(0.5 * sin(s_phase));
        s_phase += 2 * M_PI * hz / SFS;
    }
    s_phase = fmod(s_phase, 2 * M_PI);
}

static void put_code(int code, double mark, double space)
{
    put_bit(space, 1);
    for (int b = 0; b < 5; ++b) put_bit((code >> b) & 1 ? mark : space, 1);
    put_bit(mark, 1.5);
}

/* AFSK, 45.45 Bd, 1.5 stop bits, sender assumes unshift on space */
static void put_text(const char *t, double mark, double space)
{
    static const char L[] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV\0";
    static const char F[] = "\0" "3\n- \a87\r$4',!:(5\")2#6019?&\0./;\0";
    int figs = 0;
    for (; *t; ++t) {
        if (*t == ' ') { put_code(4, mark, space); figs = 0; continue; }
        int k = -1;
        for (int i = 0; i < 32; ++i) if (i != 4 && L[i] && L[i] == *t) k = i;
        if (k >= 0) {
            if (figs) { put_code(0x1F, mark, space); figs = 0; }
            put_code(k, mark, space);
            continue;
        }
        for (int i = 0; i < 32; ++i) if (i != 4 && F[i] && F[i] == *t) k = i;
        if (k >= 0) {
            if (!figs) { put_code(0x1B, mark, space); figs = 1; }
            put_code(k, mark, space);
        }
    }
}

static char s_out[8192];
static size_t s_on;
static void on_rx(const char *t, void *u) { (void)u; while (*t && s_on < sizeof s_out - 1) s_out[s_on++] = *t++; s_out[s_on] = 0; }

static int lev(const char *a, const char *b)
{
    size_t na = strlen(a), nb = strlen(b);
    static int r0[8192], r1[8192];
    for (size_t j = 0; j <= nb; ++j) r0[j] = (int)j;
    for (size_t i = 1; i <= na; ++i) {
        r1[0] = (int)i;
        for (size_t j = 1; j <= nb; ++j) {
            int c = r0[j - 1] + (a[i - 1] != b[j - 1]);
            if (r0[j] + 1 < c) c = r0[j] + 1;
            if (r1[j - 1] + 1 < c) c = r1[j - 1] + 1;
            r1[j] = c;
        }
        memcpy(r0, r1, (nb + 1) * sizeof(int));
    }
    return r0[nb];
}

static const char *s_text =
    "CQ CQ CQ DE VK3TR VK3TR VK3TR PSE K "
    "VK3TR DE W1AW GM OM TNX FER CALL UR RST 599 599 NAME HIRAM QTH NEWINGTON CT "
    "RIG 100W ANT DIPOLE WX 21C SUNNY HW CPY? VK3TR DE W1AW KN "
    "W1AW DE VK3TR R R TNX HIRAM UR 579 579 QTH MELBOURNE NAME STEVE "
    "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 1234567890 QSL VIA BURO 73 SK";

/* text through rttynn_rx; returns the character error rate (message vs output, trimmed) */
static double stream_case(void *mem, const char *what, double snr_db, double off_hz, bool rev, bool signal)
{
    s_n = 0; s_phase = 0;
    double mark = 2125 + off_hz, space = 2295 + off_hz;
    if (rev) { double t = mark; mark = space; space = t; }
    if (signal) {
        put_bit(mark, 0.5 * 45.45);                 /* 0.5 s idle mark */
        put_text(s_text, mark, space);
        put_bit(mark, 8 * 45.45);                   /* 8 s idle mark: the last window */
    } else s_n = (size_t)SFS * 30;
    double sigma = sqrt(0.125 / pow(10.0, snr_db / 10.0) / 2500.0 * (SFS / 2.0));   /* key-down power 0.125 */
    for (size_t i = 0; i < s_n; ++i) s_audio[i] = (signal ? s_audio[i] : 0) + (float)(sigma * gauss());

    rttynn_rx_cfg_t c; rttynn_rx_default_cfg(&c);
    c.reverse = rev;
    rttynn_rx_t *rx = rttynn_rx_init(mem, &c, on_rx, NULL);
    CHECK(rx, "rx init");
    if (!rx) return 1;
    s_on = 0; s_out[0] = 0;
    for (size_t i = 0; i < s_n; i += 160) {
        rttynn_rx_push(rx, s_audio + i, s_n - i < 160 ? s_n - i : 160);
        rttynn_rx_poll(rx, 2);                  /* 200 steps a second: a run (447 steps at 8 s) fits in a 4 s hop */
    }
    while (rttynn_rx_busy(rx)) rttynn_rx_poll(rx, 100);
    rttynn_rx_status_t st; rttynn_rx_get_status(rx, &st);
    char got[8192]; const char *p = s_out;
    while (*p == ' ' || *p == '\n') ++p;
    strcpy(got, p);
    for (size_t l = strlen(got); l && (got[l - 1] == ' ' || got[l - 1] == '\n'); ) got[--l] = 0;
    double cer = signal ? (double)lev(s_text, got) / strlen(s_text) : (double)strlen(got);
    printf("  %-22s %+5.1f dB: %s %.1f%s, %lu runs, %lu overruns%s%.60s%s\n", what, snr_db,
           signal ? "CER" : "chars", signal ? 100 * cer : cer, signal ? "%" : "",
           (unsigned long)st.runs, (unsigned long)st.overruns, *got ? ", \"" : "", got, *got ? "...\"" : "");
    CHECK(st.overruns == 0, "%s: overruns", what);
    return cer;
}

static void streaming(void)
{
    rttynn_rx_cfg_t c; rttynn_rx_default_cfg(&c);
    size_t sz = rttynn_rx_size(&c);
    void *mem = aligned_alloc(8, (sz + 7) & ~(size_t)7);
    s_audio = malloc(sizeof(float) * SMAX);
    printf("streaming (rttynn_rx: %zu bytes, %zu chars of text):\n", sz, strlen(s_text));
    CHECK(stream_case(mem, "clean", 10, 0, false, true) == 0, "+10 dB not exact");
    CHECK(stream_case(mem, "noisy", -6, 0, false, true) < 0.02, "-6 dB");
    CHECK(stream_case(mem, "weak", -9, 0, false, true) < 0.08, "-9 dB");
    CHECK(stream_case(mem, "reversed (mark upper)", 0, 0, true, true) < 0.01, "reversed");
    CHECK(stream_case(mem, "30 Hz off tune", 0, 30, false, true) < 0.01, "off tune");
    CHECK(stream_case(mem, "noise alone", 0, 0, false, false) == 0, "noise gives text");
    free(mem); free(s_audio);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "rttynn_golden.bin";
    size_t len;
    uint8_t *g = read_file(path, &len);
    if (!g || len < 16 || memcmp(g, "RNG1", 4)) { printf("FAIL: cannot read %s\n", path); return 1; }
    uint32_t ns, T, N;
    memcpy(&ns, g + 4, 4); memcpy(&T, g + 8, 4); memcpy(&N, g + 12, 4);
    const int16_t *a16 = (const int16_t *)(g + 16);
    const float *raw = (const float *)(g + 16 + 2 * (size_t)ns);
    const float *spec = raw + (size_t)T * RTTYNN_NBINS;
    const float *glp = spec + (size_t)T * RTTYNN_NBINS;
    const char *gtxt = (const char *)(glp + (size_t)N * RTTYNN_NCLS);
    printf("golden: %u samples, T %u, N %u, text \"%s\"\n", ns, T, N, gtxt);

    CHECK(rttynn_model_ok(), "model blob");
    CHECK(rttynn_out_frames((int)T) == (int)N, "out frames %d vs %u", rttynn_out_frames((int)T), N);

    /* 1. front end */
    float *audio = malloc(sizeof(float) * ns);
    for (uint32_t i = 0; i < ns; ++i) audio[i] = a16[i] / 8192.0f;
    static rttynn_fe_t fe;
    float *fr = malloc(sizeof(float) * (T + 8) * RTTYNN_NBINS), *fr2 = malloc(sizeof(float) * (T + 8) * RTTYNN_NBINS);
    rttynn_fe_init(&fe, 2210.0f);
    int nf = rttynn_fe_push(&fe, audio, (int)ns, fr, (int)T + 8);
    CHECK(nf == (int)T, "front end frames %d vs %u", nf, T);
    double emax = 0, peak = 0;
    for (size_t i = 0; i < (size_t)T * RTTYNN_NBINS; ++i) {
        double e = fabs(fr[i] - raw[i]);
        if (e > emax) emax = e;
        if (raw[i] > peak) peak = raw[i];
    }
    printf("front end: max |C - Python| %.3g (peak %.3g)\n", emax, peak);
    CHECK(emax < 2e-4 * peak, "front end error %.3g", emax);
    rttynn_fe_init(&fe, 2210.0f);
    int nf2 = 0;
    for (uint32_t i = 0; i < ns;) {
        int n = 1 + (int)(i * 7919u % 997u);
        if (n > (int)(ns - i)) n = (int)(ns - i);
        nf2 += rttynn_fe_push(&fe, audio + i, n, fr2 + (size_t)nf2 * RTTYNN_NBINS, (int)T + 8 - nf2);
        i += (uint32_t)n;
    }
    CHECK(nf2 == nf && !memcmp(fr, fr2, sizeof(float) * (size_t)nf * RTTYNN_NBINS), "pieces differ (%d frames)", nf2);

    /* 2. network on the Python magnitudes */
    s_ring = malloc(sizeof(rttynn_half_t) * (T + 8) * RTTYNN_NBINS);
    size_t sz = rttynn_net_size((int)T);
    void *mem = aligned_alloc(8, (sz + 7) & ~(size_t)7);
    rttynn_net_t *net = rttynn_net_init(mem, (int)T);
    CHECK(net, "net init");
    if (!net) return 1;
    printf("net: %zu bytes for %u frames (%.1f s)\n", sz, T, T * RTTYNN_FRAME_S);
    float *lp = malloc(sizeof(float) * N * RTTYNN_NCLS);
    int steps = run(net, raw, (int)T, lp);
    CHECK(steps == rttynn_net_units((int)T), "steps %d vs units %d", steps, rttynn_net_units((int)T));
    (void)spec;
    double elp = 0;
    int cls_diff = 0;
    const uint8_t *best; int nb;
    best = rttynn_net_best(net, &nb);
    for (uint32_t t = 0; t < N; ++t) {
        int gb = 0;
        for (int c = 0; c < RTTYNN_NCLS; ++c) {
            double e = fabs(lp[t * RTTYNN_NCLS + c] - glp[t * RTTYNN_NCLS + c]);
            if (glp[t * RTTYNN_NCLS + c] > -20 && e > elp) elp = e;      /* ignore the far tail */
            if (glp[t * RTTYNN_NCLS + c] > glp[t * RTTYNN_NCLS + gb]) gb = c;
        }
        if (best[t] != gb) cls_diff++;
    }
    printf("network: noise %.4g, log-prob max err %.3g (half-float input), best class differs in %d of %u frames\n",
           rttynn_net_noise(net), elp, cls_diff, N);
    CHECK(elp < 0.05, "log-prob error %.3g", elp);
    CHECK(cls_diff == 0, "%d class changes", cls_diff);
    uint8_t codes[512]; char txt[1024];
    decode(codes, collapse(best, nb, codes), txt);
    printf("network text: \"%s\"\n", txt);
    CHECK(!strcmp(txt, gtxt), "text differs from Python");

    /* the same from a ring that wraps: frame 0 at slot cap - 100 */
    {
        int cap = (int)T + 37, st = cap - 100;
        rttynn_half_t *ring = calloc((size_t)cap * RTTYNN_NBINS, sizeof *ring);
        for (uint32_t t = 0; t < T; ++t)
            for (int b = 0; b < RTTYNN_NBINS; ++b)
                ring[((st + t) % cap) * RTTYNN_NBINS + b] = (rttynn_half_t)raw[t * RTTYNN_NBINS + b];
        uint8_t b0[512]; memcpy(b0, best, nb);
        run_ring(net, ring, cap, st, (int)T, NULL);
        int n2; const uint8_t *b2 = rttynn_net_best(net, &n2);
        CHECK(n2 == nb && !memcmp(b0, b2, nb), "wrapped ring gives different classes");
        free(ring);
        best = rttynn_net_best(net, &nb);
    }

    /* 3. whole C chain */
    run(net, fr, nf, NULL);
    best = rttynn_net_best(net, &nb);
    decode(codes, collapse(best, nb, codes), txt);
    printf("C chain text:  \"%s\"\n", txt);
    CHECK(!strcmp(txt, gtxt), "C chain text differs from Python");

    /* 4. cancel mid-run, then a shorter window */
    rttynn_net_begin(net, s_ring, (int)T, 0, (int)T, NULL);
    rttynn_net_step(net, 20);
    CHECK(rttynn_net_busy(net), "busy after 20 steps");
    rttynn_net_cancel(net);
    CHECK(!rttynn_net_busy(net), "idle after cancel");
    int Ts = (int)T / 2;
    steps = run(net, raw, Ts, NULL);
    CHECK(steps == rttynn_net_units(Ts), "short: steps %d vs units %d", steps, rttynn_net_units(Ts));
    best = rttynn_net_best(net, &nb);
    CHECK(nb == rttynn_out_frames(Ts), "short: frames %d", nb);

    streaming();

    printf(fails ? "test_rttynn: %d FAILED\n" : "test_rttynn: all passed\n", fails);
    free(lp); free(mem); free(s_ring); free(fr); free(fr2); free(audio); free(g);
    return fails != 0;
}
