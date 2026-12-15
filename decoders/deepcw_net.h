/* deepcw_net.h — the DeepCW "narrow" neural CW model, in plain C.
 *
 * Model: single-signal English CW model of DeepCW, (c) 2026 e04, MIT
 * (https://github.com/e04/web-deep-cw-decoder, models/en_narrow). Weights are in
 * third_party/deepcw/model_en_narrow.bin, made by tools/deepcw_export.py.
 *
 * Input: spectrogram [T][3], the magnitudes of the three 12.5 Hz bins around
 * the tone (FFT 256, hop 48 at 3200 Hz), noise-normalised with log1p (see
 * deepcw_rx.c). Output: one symbol per two input frames (every 30 ms),
 * DEEPCW_NCLS classes: DEEPCW_VOCAB, then the CTC blank.
 *
 * Network: 2 conv layers (12, 24 ch, group norm) -> linear 24->64 -> layer norm
 * + sinusoidal position -> 3 Conformer blocks (d 64, 4 heads, FFN 128, depthwise
 * conv 15) -> layer norm -> linear 64->42. 199200 weights; the matrices are
 * int8 with a scale per row (242 KB in flash: the firmware must stay under
 * 1 MB, the radio's ROM bootloader cannot write flash bank 2). Same CER as
 * float32 weights in host/test_deepcw sweep.
 *
 * The work is split into steps (one layer for up to 32 output frames), so the
 * caller can run it a few steps at a time from a main loop. Cost per run on
 * the M7, counted in Unicorn (host: make deepcw_m7): 37M instructions for a
 * 2 s window, 145M for 6 s (attention grows with the square of the window).
 *
 * Memory: deepcw_net_size(max_frames) bytes, owned by the caller.
 */
#ifndef DEEPCW_NET_H
#define DEEPCW_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DEEPCW_NBINS   3
#define DEEPCW_NCLS    42
#define DEEPCW_BLANK   41
#define DEEPCW_SPACE   40
#define DEEPCW_VOCAB   ",./0123456789?ABCDEFGHIJKLMNOPQRSTUVWXYZ "

typedef struct deepcw_net deepcw_net_t;

/* true if the linked model blob has the right magic, size and CRC */
bool deepcw_model_ok(void);

/* output frames for T input frames */
static inline int deepcw_out_frames(int T) { return T > 0 ? (T - 1) / 2 + 1 : 0; }

/* bytes needed for inputs of up to max_frames frames */
size_t deepcw_net_size(int max_frames);
/* mem: deepcw_net_size(max_frames) bytes, 8-byte aligned. Returns NULL if the
 * model blob is bad. */
deepcw_net_t *deepcw_net_init(void *mem, int max_frames);

/* Start a run on spec[T][3] (T <= max_frames; copied, the caller may reuse it).
 * logp: optional [out_frames][DEEPCW_NCLS] log-probabilities out, or NULL. */
void deepcw_net_begin(deepcw_net_t *net, const float *spec, int T, float *logp);
/* Do up to `units` steps. Returns true when the run is complete (also when idle). */
bool deepcw_net_step(deepcw_net_t *net, int units);
bool deepcw_net_busy(const deepcw_net_t *net);
/* Abandon a run in progress. */
void deepcw_net_cancel(deepcw_net_t *net);
/* After a run: the best class per output frame, and how many. */
const uint8_t *deepcw_net_best(const deepcw_net_t *net, int *n);
/* Steps one full run takes for T frames (for budgeting) */
int deepcw_net_units(int T);
/* the stage the next step works on (for profiling) */
const char *deepcw_net_stage(const deepcw_net_t *net);

/* While idle, the network's activation buffer is free scratch (the caller's
 * pitch search uses it). */
void *deepcw_net_scratch(deepcw_net_t *net, size_t *bytes);

#endif
