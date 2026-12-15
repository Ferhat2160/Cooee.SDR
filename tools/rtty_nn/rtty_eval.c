/* rtty_eval.c — run decoders/rtty_rx over clips of raw float32 16 kHz audio,
 * one output line per clip (for eval.py). Usage: rtty_eval FILE NCLIPS NSAMPLES
 * Settings as on the radio (center 2210, 45.45 Bd, 170 Hz, USOS), no squelch. */
#include "rtty_rx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char out[65536];
static size_t no;
static void on_text(const char *t, void *u)
{
    (void)u;
    for (; *t && no < sizeof out - 1; ++t) out[no++] = (*t == '\n' || *t == '\r') ? ' ' : *t;
}

int main(int argc, char **argv)
{
    if (argc != 4) { fprintf(stderr, "usage: %s FILE NCLIPS NSAMPLES\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    int nc = atoi(argv[2]), ns = atoi(argv[3]);
    float *x = malloc(sizeof(float) * (size_t)ns);
    static rtty_rx_t rx;
    for (int c = 0; c < nc; ++c) {
        if (fread(x, sizeof(float), (size_t)ns, f) != (size_t)ns) { fprintf(stderr, "short file\n"); return 1; }
        rtty_rx_cfg_t cfg; rtty_rx_default_cfg(&cfg);
        cfg.min_snr_db = -100;
        rtty_rx_init(&rx, &cfg, on_text, NULL);
        no = 0;
        for (int i = 0; i < ns; i += 160) rtty_rx_push(&rx, x + i, (size_t)(ns - i < 160 ? ns - i : 160));
        out[no] = 0;
        printf("%s\n", out);
    }
    free(x);
    fclose(f);
    return 0;
}
