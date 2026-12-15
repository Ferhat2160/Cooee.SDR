/* rttynn_eval.c — run the C RTTY-DEEP chain (decoders/rttynn_net.c: front end
 * + network, one window per clip, frames stored as half floats as on the radio) over clips of raw float32 16 kHz audio; one
 * line of Baudot codes (decimal, CTC collapsed) per clip, for eval.py --c.
 * Usage: rttynn_eval FILE NCLIPS NSAMPLES */
#include "rttynn_net.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 4) { fprintf(stderr, "usage: %s FILE NCLIPS NSAMPLES\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    int nc = atoi(argv[2]), ns = atoi(argv[3]), tmax = ns / 120 + 8;
    float *x = malloc(sizeof(float) * (size_t)ns), *fr = malloc(sizeof(float) * (size_t)tmax * RTTYNN_NBINS);
    rttynn_half_t *ring = malloc(sizeof(rttynn_half_t) * (size_t)tmax * RTTYNN_NBINS);
    static rttynn_fe_t fe;
    void *mem = aligned_alloc(8, (rttynn_net_size(tmax) + 7) & ~(size_t)7);
    rttynn_net_t *net = rttynn_net_init(mem, tmax);
    if (!net) { fprintf(stderr, "bad model\n"); return 1; }
    for (int c = 0; c < nc; ++c) {
        if (fread(x, sizeof(float), (size_t)ns, f) != (size_t)ns) { fprintf(stderr, "short file\n"); return 1; }
        rttynn_fe_init(&fe, 2210.0f);
        int T = rttynn_fe_push(&fe, x, ns, fr, tmax);
        for (int i = 0; i < T * RTTYNN_NBINS; ++i) ring[i] = (rttynn_half_t)fr[i];
        rttynn_net_begin(net, ring, tmax, 0, T, NULL);
        while (!rttynn_net_step(net, 1000)) {}
        int n; const uint8_t *b = rttynn_net_best(net, &n);
        int prev = RTTYNN_BLANK;
        for (int i = 0; i < n; ++i) {
            if (b[i] != prev && b[i] != RTTYNN_BLANK) printf("%d ", b[i]);
            prev = b[i];
        }
        printf("\n");
    }
    return 0;
}
