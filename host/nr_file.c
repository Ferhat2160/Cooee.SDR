/* nr_file.c — a recording of the radio's I/Q through the firmware's receive chain and
 * audio processing, as the radio would play it, for comparing noise reduction settings
 * on real signals.
 *
 *   nr_file IQ.raw OFFSET_HZ OUT.wav [nr] [level] [bw]
 *     IQ.raw     s16 stereo at 160 kHz as the radio's USB I/Q stream gives it (L = Q, R = I):
 *                arecord -D hw:SDR,1 -f S16_LE -r 160000 -c 2 -t raw IQ.raw
 *     OFFSET_HZ  the dial frequency minus the I/Q centre (the radio's dial: 12000);
 *                "audio": IQ.raw is demodulated audio instead, s16 mono at 16 kHz
 *     nr         off | spectral | neural (default off)
 *     level      NR level 1..10 (default 5); bw: the USB filter's high edge (default 2800)
 *
 * Prints the pause depth: the 10th against the 90th percentile of the 50 ms frame levels
 * (dB), i.e. how far the noise between words lies below the speech. */
#include "rx_chain.h"
#include "audio_proc.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rx_t rx;
static audio_proc_t ap;

static void wav_header(FILE *f, uint32_t n)
{
    uint32_t v; uint16_t s;
    fwrite("RIFF", 1, 4, f); v = 36 + 2 * n; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); fwrite(&s, 2, 1, f);
    v = 16000; fwrite(&v, 4, 1, f); v = 32000; fwrite(&v, 4, 1, f); s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); v = 2 * n; fwrite(&v, 4, 1, f);
}

static int cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: nr_file IQ.raw OFFSET_HZ OUT.wav [off|spectral|neural] [level] [bw]\n"); return 2; }
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[3], "wb");
    if (!in || !out) { perror("open"); return 1; }
    int audio_in = !strcmp(argv[2], "audio");
    float off = audio_in ? 0.0f : (float)atof(argv[2]);
    const char *nr = argc > 4 ? argv[4] : "off";
    int level = argc > 5 ? atoi(argv[5]) : 5;
    float bw = argc > 6 ? (float)atof(argv[6]) : 2800.0f;

    rx_init(&rx);
    static rx_modecfg_t m;
    rx_design_mode(&m, RX_MODE_USB, 100, bw);
    rx_apply_mode(&rx, &m);
    rx_set_shift(&rx, off);
    if (audio_proc_init(&ap)) { fprintf(stderr, "audio_proc_init failed\n"); return 1; }
    static ap_hn_t hn;
    if (ap_hn_init(&hn)) { fprintf(stderr, "ap_hn_init failed\n"); return 1; }
    audio_proc_attach_hn(&ap, &hn);
    ap_config_t c; ap_config_default(&c);
    c.nr_on = strcmp(nr, "off") != 0; c.nr_neural = !strcmp(nr, "neural"); c.nr_thresh = level; c.bw_hz = bw - 100;
    c.agc_mode = getenv("NOAGC") ? AP_AGC_OFF : AP_AGC_MEDIUM;   /* NOAGC=1: the NR stage alone, fixed gain */ c.agc_lim_db = -3; c.agc_gain_db = 60; c.manual_gain_db = 20;
    audio_proc_config(&ap, &c);
    if (getenv("HNWET")) ap.hn->wet = (float)atof(getenv("HNWET"));   /* experiments: the model's share */

    enum { FR = 410 };                                   /* one SAI block (390 a second) */
    static int16_t iq[FR * 2];
    float audio[FR / RX_DECIM + 4];
    size_t cap = 16000 * 600;
    float *all = malloc(cap * sizeof *all);
    size_t na = 0, got;
    while ((got = fread(iq, audio_in ? 2 : 4, audio_in ? FR / RX_DECIM : FR, in)) > 0) {
        size_t n;
        float lvl = -60.0f;
        if (audio_in) { n = got; for (size_t i = 0; i < n; ++i) audio[i] = iq[i] / 32768.0f; }
        else { n = rx_process(&rx, iq, got, audio, sizeof audio / sizeof audio[0]); lvl = rx_take_level_db(&rx); }
        audio_proc_run(&ap, audio, n, lvl);
        for (size_t i = 0; i < n && na < cap; ++i) all[na++] = audio[i];
    }
    wav_header(out, (uint32_t)na);
    for (size_t i = 0; i < na; ++i) {
        float v = all[i] * 32767.0f;
        int16_t s = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        fwrite(&s, 2, 1, out);
    }
    fclose(out); fclose(in);

    /* pause depth over 50 ms frames, after the first 2 s (AGC and NR settling) */
    size_t fl = 800, nf = 0, skip = 32000;
    float *e = malloc((na / fl + 1) * sizeof *e);
    for (size_t i = skip; i + fl <= na; i += fl) {
        double p = 0; for (size_t k = 0; k < fl; ++k) p += (double)all[i + k] * all[i + k];
        e[nf++] = (float)(10.0 * log10(p / fl + 1e-20));
    }
    qsort(e, nf, sizeof *e, cmpf);
    float p10 = nf ? e[nf / 10] : 0, p50 = nf ? e[nf / 2] : 0, p90 = nf ? e[nf * 9 / 10] : 0;
    printf("%-9s level %2d: %.1f s, frame levels p10 %.1f p50 %.1f p90 %.1f dBFS, pause depth %.1f dB\n",
           nr, level, na / 16000.0, p10, p50, p90, p90 - p10);
    return 0;
}
