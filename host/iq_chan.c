/* iq_chan.c — demodulate SSB channels from a recording of the radio's I/Q through the
 * firmware's receive chain, and write each as the audio the noise reduction would see
 * (before the AGC), for building noise-reduction training data.
 *
 *   iq_chan IQ.raw OUTDIR FROM_HZ TO_HZ STEP_HZ [bw]
 *     IQ.raw  s16 stereo at 160 kHz (L = Q, R = I), as nr_file takes it
 *     writes OUTDIR/ch_<offset>.f32: float32 mono at 16 kHz, one file per USB channel
 *     with its dial at <offset> Hz from the I/Q centre */
#include "rx_chain.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc < 6) { fprintf(stderr, "usage: iq_chan IQ.raw OUTDIR FROM_HZ TO_HZ STEP_HZ [bw]\n"); return 2; }
    int from = atoi(argv[3]), to = atoi(argv[4]), step = atoi(argv[5]);
    float bw = argc > 6 ? (float)atof(argv[6]) : 2800.0f;
    static rx_modecfg_t m;
    rx_design_mode(&m, RX_MODE_USB, 100, bw);
    enum { FR = 410 };
    static int16_t iq[FR * 2];
    float audio[FR / RX_DECIM + 4];
    for (int off = from; off <= to; off += step) {
        FILE *in = fopen(argv[1], "rb");
        char name[512];
        snprintf(name, sizeof name, "%s/ch_%d.f32", argv[2], off);
        FILE *out = fopen(name, "wb");
        if (!in || !out) { perror(name); return 1; }
        static rx_t rx;
        rx_init(&rx);
        rx_apply_mode(&rx, &m);
        rx_set_shift(&rx, (float)off);
        size_t got;
        while ((got = fread(iq, 4, FR, in)) > 0) {
            size_t n = rx_process(&rx, iq, got, audio, sizeof audio / sizeof audio[0]);
            fwrite(audio, sizeof audio[0], n, out);
        }
        fclose(in); fclose(out);
    }
    return 0;
}
