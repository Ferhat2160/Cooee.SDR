/* cnr_file.c — the Cooee NR network (dsp/ap_cnr.c) over a file, for checking it against
 * the trained model (tools/nr_train).
 *   cnr_file IN.f32 OUT.f32     float32 mono at 9.6 kHz; OUT is aligned with IN */
#include "ap_cnr.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: cnr_file IN.f32 OUT.f32\n"); return 2; }
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    if (!in || !out) { perror("open"); return 1; }
    static ap_cnr_t c;
    if (ap_cnr_init(&c)) { fprintf(stderr, "init\n"); return 1; }
    float x[CNR_HOP], y[CNR_HOP];
    long skip = CNR_DELAY, n;
    while ((n = (long)fread(x, sizeof x[0], CNR_HOP, in)) > 0) {
        for (long i = n; i < CNR_HOP; ++i) x[i] = 0.0f;
        ap_cnr_hop(&c, x, y);
        long o = skip < CNR_HOP ? skip : CNR_HOP;
        fwrite(y + o, sizeof y[0], CNR_HOP - o, out);
        skip -= o;
    }
    float z[CNR_HOP] = { 0 };                       /* flush the latency */
    for (long left = CNR_DELAY; left > 0; left -= CNR_HOP) {
        ap_cnr_hop(&c, z, y);
        fwrite(y, sizeof y[0], left < CNR_HOP ? left : CNR_HOP, out);
    }
    fclose(in); fclose(out);
    return 0;
}
