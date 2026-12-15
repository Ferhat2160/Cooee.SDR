/* rttynn_rx.h — RTTY-DEEP: the neural RTTY model (rttynn_net) on the radio's audio.
 *
 *   audio (16 kHz) -> rttynn_fe (mix the RTTY centre to 0 Hz, 800 Hz complex,
 *     25 bins every 7.5 ms) -> ring of frames (half floats, 12 s)
 *   every hop (default 4 s): the model on the last window (default 8 s; the
 *     first runs on what there is), a few steps per poll
 *   commit: the characters (CTC spikes) between the end of the last commit
 *     and a cut about 2 s before the window's end, placed in the widest gap
 *     between characters within +-0.5 s of that point. So every character
 *     (after the first window) is read with >= ~1.5 s of signal on each side,
 *     and the next window takes over where this one stopped.
 *
 * Text arrives a few characters at a time, 2-6 s behind the signal (plus the
 * model run, ~0.5 s). The model knows 45.45 Bd / 170 Hz only, tuned within
 * about +-40 Hz of the centre. Mark is the lower tone (LSB); reverse = mark
 * upper (USB, or a reversed station). Gaussian noise alone gives no text; on
 * real band noise the model sees an occasional character, with low confidence:
 * characters under min_conf are dropped.
 * The callback gets one character at a time ('\n' for line feed; CR, BEL and
 * the shifts are not passed on), as rtty_rx.
 *
 * Memory: rttynn_rx_size(cfg) bytes, owned by the caller (277 KB for 8 s).
 * Not thread-safe: push and poll from one context.
 */
#ifndef RTTYNN_RX_H
#define RTTYNN_RX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*rttynn_rx_cb)(const char *text, void *user);

typedef struct {
    int   sample_rate;      /* input Hz: 16000 only */
    float centre_hz;        /* midway between mark and space; default 2210 */
    bool  reverse;          /* mark is the upper tone */
    bool  unshift_on_space; /* FIGS -> LTRS after a space (USOS), default true */
    float window_s;         /* model window, 4..8 s, default 8 */
    float hop_s;            /* time between runs, 1..window/2, default 4 */
    float min_conf;         /* drop characters the model gives less than this
                             * probability, 0..1, default 0.5 (a minute of 80 m noise:
                             * 15 -> 2 junk characters; ~0.5 dB on weak signals) */
} rttynn_rx_cfg_t;

typedef struct {
    bool     busy;          /* a model run is in progress */
    bool     active;        /* the last run found characters */
    uint32_t runs;          /* model runs done */
    uint32_t chars;         /* codes committed (shifts included) */
    uint32_t dropped;       /* codes under min_conf */
    uint32_t overruns;      /* runs abandoned: the ring overtook them */
    float    noise;         /* the last run's noise estimate (front end units) */
} rttynn_rx_status_t;

typedef struct rttynn_rx rttynn_rx_t;

void   rttynn_rx_default_cfg(rttynn_rx_cfg_t *cfg);
size_t rttynn_rx_size(const rttynn_rx_cfg_t *cfg);
/* mem: rttynn_rx_size(cfg) bytes, 8-byte aligned. NULL on a bad cfg or model. */
rttynn_rx_t *rttynn_rx_init(void *mem, const rttynn_rx_cfg_t *cfg, rttynn_rx_cb cb, void *user);
void   rttynn_rx_reset(rttynn_rx_t *rx);
/* Front end on n samples (~190 instructions a sample on the M7). */
void   rttynn_rx_push(rttynn_rx_t *rx, const float *x, size_t n);
/* Do up to `units` model steps (each at most ~3M instructions); start runs and
 * commit text. Calls cb from inside. */
void   rttynn_rx_poll(rttynn_rx_t *rx, int units);
bool   rttynn_rx_busy(const rttynn_rx_t *rx);
void   rttynn_rx_get_status(const rttynn_rx_t *rx, rttynn_rx_status_t *st);

#endif
