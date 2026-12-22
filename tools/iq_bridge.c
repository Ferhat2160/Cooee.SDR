/* iq_bridge.c — the radio's USB I/Q (160 kHz, s16 stereo, L = Q, R = I) to raw s16 I/Q at
 * 192 kHz (I first), for the CooeeHF desktop simulator's antenna (`cooeehf_desktop --iq -`).
 *
 *   arecord -D hw:CARD,1 -f S16_LE -r 160000 -c 2 -t raw | iq_bridge | cooeehf_desktop --iq - --iq-freq HZ
 *
 * Resampling 6/5: up 6 to 960 kHz, a 288-tap Kaiser low-pass at 78 kHz (the radio's span is
 * +-80 kHz; the edge is its own anti-alias roll-off anyway), down 5. Polyphase: 48 taps per
 * output. Options: -g DB gain (default 0), -n no I/Q swap (for a source already I first),
 * -p MS silence written first (default 250).
 *
 * Live input: the simulator's band process makes each 1 ms block about 40 ms before the
 * radio's tick needs it, which a live stream cannot do; every USB / pipe delay would be a
 * missing block. The silence at the start puts the stream that far behind real time, and
 * the pipe to the simulator is enlarged (F_SETPIPE_SZ, 1 MB = 1.3 s) to hold it, so the
 * jitter is absorbed. (Give arecord --buffer-time=500000 for the same reason.)
 * Build: cc -O2 -o iq_bridge tools/iq_bridge.c -lm
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UP    6
#define DOWN  5
#define TAPS  288                    /* UP x 48 */
#define PH    (TAPS / UP)            /* taps per phase */
#define BLK   4096                   /* input frames per read */

static double bessel_i0(double x)
{
    double s = 1.0, t = 1.0;
    for (int k = 1; k < 50; ++k) { t *= (x / (2.0 * k)) * (x / (2.0 * k)); s += t; if (t < 1e-14 * s) break; }
    return s;
}

int main(int argc, char **argv)
{
    double gain_db = 0.0;
    int swap = 1, prefill_ms = 250;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-g") && i + 1 < argc) gain_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "-n")) swap = 0;
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) prefill_ms = atoi(argv[++i]);
        else { fprintf(stderr, "usage: iq_bridge [-g DB] [-n] < 160k s16 stereo > 192k s16 stereo (I, Q)\n"); return 2; }
    }
    /* prototype at 960 kHz, unit DC gain per phase after x UP */
    static float bank[UP][PH];
    {
        const double fs = 160000.0 * UP, fc = 78000.0 / fs, beta = 7.0, mid = (TAPS - 1) / 2.0;
        double h[TAPS], sum = 0;
        for (int k = 0; k < TAPS; ++k) {
            double t = k - mid, r = t / mid;
            double s = t == 0 ? 2 * fc : sin(2 * M_PI * fc * t) / (M_PI * t);
            h[k] = s * bessel_i0(beta * sqrt(fmax(0.0, 1 - r * r))) / bessel_i0(beta);
            sum += h[k];
        }
        double g = UP / sum * pow(10.0, gain_db / 20.0);
        /* phase p, tap j: the input sample (PH - 1 - j) back from the newest, so a forward dot product */
        for (int p = 0; p < UP; ++p)
            for (int j = 0; j < PH; ++j) bank[p][j] = (float)(h[p + UP * (PH - 1 - j)] * g);
    }
    static float xi[PH + BLK], xq[PH + BLK];         /* history + new block */
    static int16_t in[2 * BLK], out[2 * (BLK * UP / DOWN + 2)];
    long phase = 0;                                  /* output position in 960 kHz units, relative to the block */
    size_t n;
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    if (fcntl(1, F_SETPIPE_SZ, 1 << 20) < 0) fcntl(1, F_SETPIPE_SZ, 1 << 18);   /* not a pipe: ignored */
    {
        static int16_t z[2 * 1920];                  /* 10 ms at 192 kHz */
        for (int k = 0; k < prefill_ms / 10; ++k) fwrite(z, 4, 1920, stdout);
        fflush(stdout);
    }
    while ((n = fread(in, 4, BLK, stdin)) > 0) {
        for (size_t k = 0; k < n; ++k) {
            int16_t a = in[2 * k], b = in[2 * k + 1];
            xi[PH + k] = (float)(swap ? b : a);
            xq[PH + k] = (float)(swap ? a : b);
        }
        size_t m = 0;
        /* output t (960 kHz) uses input index floor(t / UP) as the newest, phase t % UP */
        for (; phase < (long)n * UP; phase += DOWN) {
            long idx = phase / UP, p = phase % UP;
            const float *c = bank[p], *pi = xi + idx + 1, *pq = xq + idx + 1;   /* newest = PH + idx */
            float si = 0, sq = 0;
            for (int j = 0; j < PH; ++j) { si += c[j] * pi[j]; sq += c[j] * pq[j]; }
            float vi = si > 32767 ? 32767 : si < -32768 ? -32768 : si;
            float vq = sq > 32767 ? 32767 : sq < -32768 ? -32768 : sq;
            out[2 * m] = (int16_t)lrintf(vi); out[2 * m + 1] = (int16_t)lrintf(vq);
            ++m;
        }
        phase -= (long)n * UP;
        memmove(xi, xi + n, PH * sizeof(float));
        memmove(xq, xq + n, PH * sizeof(float));
        if (fwrite(out, 4, m, stdout) != m) return 0;   /* the reader has gone */
        fflush(stdout);
    }
    return 0;
}
