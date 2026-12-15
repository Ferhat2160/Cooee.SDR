/* rttynn_net.h — RTTY-DEEP: a small neural RTTY demodulator (our own model),
 * in plain C.
 *
 * Model: tools/rtty_nn (trained on synthetic RTTY, 45.45 Bd / 170 Hz, with
 * noise, Watterson fading, drift and QRM). Weights: models/rttynn.bin, made by
 * tools/rtty_nn/export.py; the matrices are int8 with a scale per row (148 KB).
 *
 * Front end (rttynn_fe_*): real audio at 16 kHz -> mixed so that the RTTY
 * centre (between mark and space) is at 0 Hz -> low pass (241 taps, 330 Hz)
 * and decimate by 20 to 800 Hz complex -> 24-sample Hann window in a 64-point
 * DFT every 6 samples (7.5 ms): RTTYNN_NBINS magnitudes, 12.5 Hz apart,
 * -150..+150 Hz. Mark is the lower tone (the radio's usual LSB sense).
 *
 * Network input: T frames of RTTYNN_NBINS raw magnitudes as half floats, read
 * in place from the caller's ring; the network divides them by a noise
 * estimate (the 25 % quantile of the window) and takes log1p. Output:
 * one symbol per four input frames (every 30 ms), RTTYNN_NCLS classes: the 32
 * Baudot codes (code value = class), then the CTC blank.
 *
 * Network: 2 conv layers 3x3 stride 2 (12, 24 ch, group norm, ReLU) ->
 * linear 168->48 -> layer norm + sinusoidal position -> 3 Conformer blocks
 * (d 48, 4 heads, FFN 96, depthwise conv 15) -> layer norm -> linear 48->33.
 * 122K weights.
 *
 * The work is split into steps (a pass of the frontend or one layer for up to
 * 32 output frames), so the caller can run it a few steps at a time from a
 * main loop. Memory: rttynn_net_size(max_frames) bytes, owned by the caller
 * (166 KB for 8 s), plus the caller's ring (50 bytes a frame).
 *
 * Cost on the M7 (Unicorn, host: make rttynn_m7): 80M instructions for a 4 s
 * window, 199M for 8 s; front end 3.1M per second of audio.
 */
#ifndef RTTYNN_NET_H
#define RTTYNN_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RTTYNN_NBINS   25
#define RTTYNN_NCLS    33
#define RTTYNN_BLANK   32
#define RTTYNN_FS      16000      /* audio rate in */
#define RTTYNN_FRAME_S 0.0075f    /* seconds per input frame */

/* half float (the M7 converts in one instruction; the firmware builds
 * rttynn_net.c with -mfp16-format=ieee) */
#if defined(__arm__)
typedef __fp16 rttynn_half_t;
#else
typedef _Float16 rttynn_half_t;
#endif

/* ------------------------------------------------------------ front end */

typedef struct {
    float lo_re, lo_im, rot_re, rot_im;  /* mixer phasor and its step */
    int lo_n;                            /* samples since the phasor was renormalised */
    float zr[512], zi[512];              /* mixed audio, last 241 twice (no wrap) */
    int zp;                              /* write position (0..255) */
    long nin;                            /* samples in */
    float br[64], bi[64];                /* decimated, last 24 twice */
    int bp;
    long nout;                           /* decimated samples */
    float h[241];                        /* low pass taps */
    float tw[RTTYNN_NBINS][24][2];       /* Hann window x DFT twiddle */
} rttynn_fe_t;

/* centre_hz: the audio frequency midway between mark and space (2210 for the
 * radio's RTTY default). The mixer starts at phase 0. */
void rttynn_fe_init(rttynn_fe_t *fe, float centre_hz);
/* Push n samples; writes up to max frames of RTTYNN_NBINS magnitudes to
 * frames (consecutive) and returns how many. A frame comes every 120 samples;
 * pass max >= n / 120 + 1 to lose none. */
int rttynn_fe_push(rttynn_fe_t *fe, const float *x, int n, float *frames, int max);

/* ------------------------------------------------------------ network */

typedef struct rttynn_net rttynn_net_t;

/* true if the linked model blob has the right magic, size, CRC and shape */
bool rttynn_model_ok(void);

/* output frames for T input frames */
static inline int rttynn_out_frames(int T)
{
    if (T <= 0) return 0;
    int t1 = (T - 1) / 2 + 1;
    return (t1 - 1) / 2 + 1;
}

/* bytes needed for inputs of up to max_frames frames */
size_t rttynn_net_size(int max_frames);
/* mem: rttynn_net_size(max_frames) bytes, 8-byte aligned. Returns NULL if the
 * model blob is bad or max_frames < 8. */
rttynn_net_t *rttynn_net_init(void *mem, int max_frames);

/* Start a run on T frames (T <= max_frames): frame i is
 * ring[((start + i) % cap) * RTTYNN_NBINS ...]. The ring is read during the
 * whole run: the caller must not overwrite those frames until it ends.
 * logp: optional [out_frames][RTTYNN_NCLS] log-probabilities out, or NULL. */
void rttynn_net_begin(rttynn_net_t *net, const rttynn_half_t *ring, int cap, int start, int T, float *logp);
/* Do up to `units` steps. Returns true when the run is complete (also when idle). */
bool rttynn_net_step(rttynn_net_t *net, int units);
bool rttynn_net_busy(const rttynn_net_t *net);
/* Abandon a run in progress. */
void rttynn_net_cancel(rttynn_net_t *net);
/* After a run: the best class per output frame, and how many. */
const uint8_t *rttynn_net_best(const rttynn_net_t *net, int *n);
/* After a run: the probability of the best class per output frame, 0..255 */
const uint8_t *rttynn_net_conf(const rttynn_net_t *net);
/* After a run: the noise estimate the input was divided by */
float rttynn_net_noise(const rttynn_net_t *net);
/* Steps one full run takes for T frames (for budgeting) */
int rttynn_net_units(int T);
/* the stage the next step works on (for profiling) */
const char *rttynn_net_stage(const rttynn_net_t *net);

#endif
