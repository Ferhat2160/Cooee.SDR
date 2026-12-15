/* test_deepcw.c — DeepCW neural CW decoder (decoders/deepcw_*.c).
 *
 * 1. Golden: deepcw_golden.bin holds the model input and output for the test
 *    audio of tools/deepcw_export.py ("CQ DE VK3TR", 20 WPM, 700 Hz, noise),
 *    made by its Python port of DeepCW's preprocessing and by running the ONNX
 *    graph itself: once as published, once with the matrices as stored in
 *    flash (int8, a scale per row). Checks the C spectrogram, the C network
 *    against the int8 graph (the port) and against the original (the
 *    quantisation: log-probs move up to ~0.4, no class changes; `sweep`
 *    shows the same CER as float32 weights).
 * 2. Streaming: synthetic CW at 16 kHz with noise through deepcw_rx (decimate,
 *    pitch search, model, commit); character error rate per case. SNR is
 *    DeepCW's: average signal power over the keyed record vs noise in 2500 Hz.
 * 3. Noise only: (almost) no text.
 *
 *   ./test_deepcw          all
 *   ./test_deepcw quick    golden + two streaming cases
 *   ./test_deepcw sweep    golden + CER against SNR, -6..-16 dB (report only)
 */
#include "deepcw_net.h"
#include "deepcw_rx.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static const char *morse(char c)
{
    static const char *L[26] = { ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..", ".---", "-.-", ".-..", "--",
                                 "-.", "---", ".--.", "--.-", ".-.", "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--.." };
    static const char *N[10] = { "-----", ".----", "..---", "...--", "....-", ".....", "-....", "--...", "---..", "----." };
    if (c >= 'A' && c <= 'Z') return L[c - 'A'];
    if (c >= '0' && c <= '9') return N[c - '0'];
    if (c == '/') return "-..-.";
    if (c == '?') return "..--..";
    return NULL;
}

/* key intervals (s) of text at wpm, starting at lead (gaps 1 / 3 / 7 dots,
 * as deepcw_export.py); returns the count, *end the time after the last element */
static int keying(const char *text, double wpm, double lead, double *on, double *off, int max, double *end)
{
    double dot = 1.2 / wpm, t = lead;
    int n = 0;
    bool first_word = true;
    for (const char *w = text; *w;) {
        while (*w == ' ') w++;
        if (!*w) break;
        if (!first_word) t += 7 * dot;
        first_word = false;
        bool first_ch = true;
        for (; *w && *w != ' '; ++w) {
            const char *m = morse(*w);
            if (!m) continue;
            if (!first_ch) t += 3 * dot;
            first_ch = false;
            for (int e = 0; m[e]; ++e) {
                if (e) t += dot;
                double d = m[e] == '.' ? dot : 3 * dot;
                if (n < max) { on[n] = t; off[n] = t + d; n++; }
                t += d;
            }
        }
    }
    *end = t;
    return n;
}

static double envelope(double ts, const double *on, const double *off, int n)
{
    for (int k = 0; k < n; ++k)
        if (on[k] - 0.005 <= ts && ts < off[k] + 0.005) {
            if (ts < on[k] + 0.005) return 0.5 - 0.5 * cos(M_PI * (ts - (on[k] - 0.005)) / 0.01);
            if (ts >= off[k] - 0.005) return 0.5 + 0.5 * cos(M_PI * (ts - (off[k] - 0.005)) / 0.01);
            return 1.0;
        }
    return 0.0;
}

static uint32_t xs32(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

/* ---------------------------------------------------------------- golden */

static void test_golden(void)
{
    FILE *f = fopen("deepcw_golden.bin", "rb");
    CHECK(f, "deepcw_golden.bin missing");
    if (!f) return;
    char magic[4]; uint32_t h[3];
    if (fread(magic, 1, 4, f) != 4 || fread(h, 4, 3, f) != 3 || memcmp(magic, "DCWG", 4)) { CHECK(0, "golden header"); fclose(f); return; }
    int ns = (int)h[0], T = (int)h[1], N = (int)h[2];
    float *gspec = malloc((size_t)T * 3 * 4), *g0 = malloc((size_t)N * 42 * 4), *glp = malloc((size_t)N * 42 * 4);
    size_t r1 = fread(gspec, 4, (size_t)T * 3, f), r2 = fread(g0, 4, (size_t)N * 42, f), r3 = fread(glp, 4, (size_t)N * 42, f);
    fclose(f);
    CHECK(r1 == (size_t)T * 3 && r2 == (size_t)N * 42 && r3 == (size_t)N * 42, "golden body");

    /* the audio of deepcw_export.py golden_audio(), bit for bit in double */
    double on[200], off[200], end;
    int nk = keying("CQ DE VK3TR", 20.0, 0.5, on, off, 200, &end);
    int n = (int)lround((end + 0.5) * 3200);
    CHECK(n == ns, "golden audio length %d, want %d", n, ns);
    float *audio = malloc((size_t)n * 4);
    uint32_t st = 12345;
    for (int i = 0; i < n; ++i) {
        double ts = (double)i / 3200, u = 0;
        double env = envelope(ts, on, off, nk);
        for (int k = 0; k < 12; ++k) u += xs32(&st) / 4294967296.0;
        audio[i] = (float)(env * sin(2 * M_PI * 700.0 * ts) + 0.25 * (u - 6.0));
    }
    float *spec = malloc((size_t)T * 3 * 4), *tmp = malloc((size_t)T * 3 * 4);
    int t2 = deepcw_spectrogram(audio, n, 700.0f, spec, T, tmp);
    CHECK(t2 == T, "spectrogram frames %d, want %d", t2, T);
    double md = 0;
    for (int i = 0; i < T * 3; ++i) md = fmax(md, fabs(spec[i] - gspec[i]));
    CHECK(md < 1e-3, "spectrogram differs from the Python port by %g", md);
    printf("golden: spectrogram %d frames, max diff %.2g\n", T, md);

    void *mem = aligned_alloc(8, (deepcw_net_size(T) + 7) & ~(size_t)7);
    deepcw_net_t *net = deepcw_net_init(mem, T);
    CHECK(net, "model blob rejected");
    if (!net) return;
    float *lp = malloc((size_t)N * 42 * 4);
    deepcw_net_begin(net, gspec, T, lp);
    int steps = 0;
    while (!deepcw_net_step(net, 1)) steps++;
    steps++;
    CHECK(steps == deepcw_net_units(T), "steps %d, deepcw_net_units %d", steps, deepcw_net_units(T));
    int nb; const uint8_t *best = deepcw_net_best(net, &nb);
    CHECK(nb == N, "outputs %d, want %d", nb, N);
    double ld = 0, l0 = 0; int amis = 0, amis0 = 0;
    for (int t = 0; t < N; ++t) {
        int ra = 0, r0 = 0;
        for (int c = 0; c < 42; ++c) {
            if (glp[t * 42 + c] > -30) ld = fmax(ld, fabs(lp[t * 42 + c] - glp[t * 42 + c]));
            if (g0[t * 42 + c] > -30) l0 = fmax(l0, fabs(lp[t * 42 + c] - g0[t * 42 + c]));
            if (glp[t * 42 + c] > glp[t * 42 + ra]) ra = c;
            if (g0[t * 42 + c] > g0[t * 42 + r0]) r0 = c;
        }
        if (ra != best[t]) amis++;
        if (r0 != best[t]) amis0++;
    }
    CHECK(ld < 1e-3, "log-probs differ from the ONNX graph (int8 weights) by %g", ld);
    CHECK(amis == 0, "%d frames pick another class than the ONNX graph", amis);
    CHECK(l0 < 0.5 && amis0 == 0, "int8 weights move the log-probs by %g (%d class changes) from the original model", l0, amis0);
    printf("golden: vs the original model (float32 weights): log-prob max diff %.2g, %d class changes\n", l0, amis0);
    char txt[64]; int k = 0, prev = -1;
    for (int t = 0; t < N && k < 63; ++t) {
        if (best[t] == DEEPCW_BLANK) { prev = -1; continue; }
        if (best[t] == prev) continue;
        prev = best[t]; txt[k++] = DEEPCW_VOCAB[best[t]];
    }
    txt[k] = 0;
    CHECK(!strcmp(txt, "CQ DE VK3TR"), "golden text '%s'", txt);
    printf("golden: network %d steps, log-prob max diff %.2g, %d class mismatches, text '%s'\n", steps, ld, amis, txt);
    /* the network on the C spectrogram gives the same text */
    deepcw_net_begin(net, spec, T, NULL);
    while (!deepcw_net_step(net, 50)) {}
    best = deepcw_net_best(net, &nb);
    k = 0; prev = -1;
    for (int t = 0; t < nb && k < 63; ++t) {
        if (best[t] == DEEPCW_BLANK) { prev = -1; continue; }
        if (best[t] == prev) continue;
        prev = best[t]; txt[k++] = DEEPCW_VOCAB[best[t]];
    }
    txt[k] = 0;
    CHECK(!strcmp(txt, "CQ DE VK3TR"), "text from the C spectrogram '%s'", txt);
    free(audio); free(spec); free(tmp); free(gspec); free(g0); free(glp); free(lp); free(mem);
}

/* -------------------------------------------------------------- streaming */

static char s_out[4096];
static int s_nout;
static void on_text(const char *t, void *u)
{
    (void)u;
    while (*t && s_nout < (int)sizeof s_out - 1) s_out[s_nout++] = *t++;
    s_out[s_nout] = 0;
}

static int lev(const char *a, const char *b)
{
    int na = (int)strlen(a), nb = (int)strlen(b);
    int *d = malloc((size_t)(nb + 1) * sizeof *d);
    for (int j = 0; j <= nb; ++j) d[j] = j;
    for (int i = 1; i <= na; ++i) {
        int diag = d[0]; d[0] = i;
        for (int j = 1; j <= nb; ++j) {
            int up = d[j], v = diag + (a[i - 1] != b[j - 1]);
            if (up + 1 < v) v = up + 1;
            if (d[j - 1] + 1 < v) v = d[j - 1] + 1;
            d[j] = v; diag = up;
        }
    }
    int r = d[nb];
    free(d);
    return r;
}

typedef struct { const char *text; double wpm, pitch, snr_db; double max_cer; } case_t;

static double s_tail = 5.0;   /* audio after the last element: the flush needs 2-4 s */
static void *s_mem;
static deepcw_rx_t *s_rx;

static double run_case(const case_t *c, bool verbose)
{
    const int fs = 16000;
    static double on[4000], off[4000];
    double end;
    int nk = c->text ? keying(c->text, c->wpm, 1.0, on, off, 4000, &end) : 0;
    if (!c->text) end = 20.0;
    double dur = end + s_tail;
    /* signal amplitude 0.3; noise for the SNR: duty * A^2/2 = sigma^2 * 2500/(fs/2) * 10^(snr/10) */
    double keyed = 0;
    for (int k = 0; k < nk; ++k) keyed += off[k] - on[k];
    double duty = nk ? keyed / end : 0.5, A = 0.3;
    double sigma = sqrt(duty * A * A / 2 / (2500.0 / (fs / 2)) / pow(10, c->snr_db / 10));
    if (!c->text) sigma = 0.05;

    deepcw_rx_reset(s_rx);
    s_nout = 0; s_out[0] = 0;
    uint32_t st = 0x9E3779B9u ^ (uint32_t)(c->wpm * 100 + c->pitch);
    int n = (int)(dur * fs);
    float chunk[160];
    double ph = 0;
    for (int i = 0; i < n; i += 160) {
        for (int j = 0; j < 160; ++j) {
            double ts = (double)(i + j) / fs;
            double u1 = (xs32(&st) + 1.0) / 4294967297.0, u2 = xs32(&st) / 4294967296.0;
            double g = sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
            ph += 2 * M_PI * c->pitch / fs;
            chunk[j] = (float)(A * envelope(ts, on, off, nk) * sin(ph) + sigma * g);
        }
        deepcw_rx_push(s_rx, chunk, 160);
        deepcw_rx_poll(s_rx, 8);
    }
    deepcw_rx_status_t s;
    deepcw_rx_get_status(s_rx, &s);
    if (!c->text) {
        printf("noise only, 20 s: %d chars '%s' (runs %u)\n", s_nout, s_out, (unsigned)s.runs);
        return s_nout;
    }
    double cer = (double)lev(c->text, s_out) / (double)strlen(c->text);
    if (verbose || cer > c->max_cer * (c->max_cer < 1))
        printf("%4.0f WPM %4.0f Hz %+5.1f dB: CER %5.1f%%  pitch %.1f Hz, snr %.1f dB, runs %u, commits %u\n   sent '%s'\n   got  '%s'\n",
               c->wpm, c->pitch, c->snr_db, 100 * cer, s.pitch_hz, s.snr_db, (unsigned)s.runs, (unsigned)s.commits, c->text, s_out);
    return cer;
}

int main(int argc, char **argv)
{
    bool quick = argc > 1 && !strcmp(argv[1], "quick");
    bool sweep = argc > 1 && !strcmp(argv[1], "sweep");
    if (getenv("TAIL")) s_tail = atof(getenv("TAIL"));
    CHECK(deepcw_model_ok(), "model blob bad");
    test_golden();

    deepcw_rx_cfg_t cfg;
    deepcw_rx_default_cfg(&cfg);
    size_t sz = deepcw_rx_size(&cfg);
    s_mem = aligned_alloc(8, (sz + 7) & ~(size_t)7);
    s_rx = deepcw_rx_init(s_mem, &cfg, on_text, NULL);
    CHECK(s_rx, "deepcw_rx_init");
    if (!s_rx) return 1;
    printf("deepcw_rx: %zu bytes for a %.0f s window\n", sz, cfg.max_seconds);

    static const char *Q1 = "CQ CQ DE VK3TR VK3TR K";
    static const char *Q2 = "VK3TR DE W1AW GM ES TNX FER CALL UR RST 599 599 NAME BOB QTH NEWINGTON CT HW? VK3TR DE W1AW K";
    static const char *Q3 = "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 1234 5678 90";
    const case_t full[] = {
        { Q1, 20, 700, 10, 0.02 }, { Q2, 25, 650, 0, 0.03 }, { Q3, 15, 800, 0, 0.03 },
        { Q2, 35, 600, -3, 0.05 }, { Q3, 12, 900, -3, 0.05 }, { Q1, 30, 500, 20, 0.02 },
        { Q2, 20, 1000, -6, 0.15 }, { Q3, 25, 700, -8, 1.0 },  /* -8 dB: report only */
    };
    const case_t qk[] = { { Q1, 20, 700, 10, 0.02 }, { Q2, 25, 650, 0, 0.03 } };
    if (sweep) {        /* six texts / speeds / pitches per SNR; CER over all of them */
        const case_t sw[] = { { Q2, 20, 700, 0, 1 }, { Q3, 25, 600, 0, 1 }, { Q2, 30, 800, 0, 1 },
                              { Q3, 15, 650, 0, 1 }, { Q1, 22, 900, 0, 1 }, { Q2, 18, 550, 0, 1 } };
        printf("sweep: CER over %d cases per SNR (SNR in 2500 Hz)\n", (int)(sizeof sw / sizeof sw[0]));
        for (int snr = -6; snr >= -16; snr -= 2) {
            double errs = 0, chars = 0;
            for (size_t i = 0; i < sizeof sw / sizeof sw[0]; ++i) {
                case_t c = sw[i]; c.snr_db = snr;
                errs += run_case(&c, false) * strlen(c.text); chars += strlen(c.text);
            }
            printf("  %+4d dB: CER %5.1f%%\n", snr, 100 * errs / chars);
            fflush(stdout);
        }
        free(s_mem);
        return 0;
    }
    const case_t *cs = quick ? qk : full;
    int nc = quick ? 2 : (int)(sizeof full / sizeof full[0]);
    for (int i = 0; i < nc; ++i) {
        double cer = run_case(&cs[i], true);
        CHECK(cer <= cs[i].max_cer, "%.0f WPM %+.0f dB: CER %.1f%% > %.1f%%", cs[i].wpm, cs[i].snr_db, 100 * cer, 100 * cs[i].max_cer);
    }
    case_t noise = { NULL, 20, 700, 0, 0 };
    double nch = run_case(&noise, true);
    CHECK(nch <= 3, "noise only gave %.0f characters", nch);

    free(s_mem);
    printf(fails ? "test_deepcw: %d FAILED\n" : "test_deepcw: all passed\n", fails);
    return fails != 0;
}
