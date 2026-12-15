/* deepcw_rx.h — neural CW decoder: DeepCW's narrow model on the radio's audio.
 *
 * Follows DeepCW's web app (https://github.com/e04/web-deep-cw-decoder, MIT):
 *
 *   audio (16 kHz) -> low-pass, decimate to 3200 Hz -> pending buffer
 *   every second, with >= 2 s pending:
 *     pitch search: per 12.5 Hz bin, the 90th-percentile power over time vs the
 *       band median (estimateCwBinSnr); lock at >= 12 dB, hold to >= 9 dB
 *     no lock: keep only the last 2 s
 *     lock: spectrogram of the 3 bins around the tone (FFT 256, hop 48,
 *       noise-normalised) -> deepcw_net (run a few steps per poll)
 *     commit (useStreamingDecode): text up to the last word space that ends
 *       >= 2 s into the buffer and >= 1.25 s before its end; drop that audio.
 *       With max_seconds pending: up to the last whole character.
 *     the tone off for its last 2 s, or the lock lost: commit everything.
 *
 * So text arrives a word at a time, 1.5-3 s behind the signal (the last word
 * of an over 2-4 s after it ends). The callback gets one character at a time,
 * " " between words (as cw_rx).
 *
 * Memory: deepcw_rx_size(cfg) bytes, owned by the caller (286 KB for 8 s, 346 KB for
 * 10 s). Not thread-safe: push and poll from one context.
 */
#ifndef DEEPCW_RX_H
#define DEEPCW_RX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*deepcw_rx_cb)(const char *text, void *user);

typedef struct {
    int   sample_rate;      /* input Hz, a multiple of 3200; default 16000 */
    float search_lo_hz;     /* pitch search band, default 300 */
    float search_hi_hz;     /* default 1200 (max 1500) */
    float max_seconds;      /* longest window the model sees, 3..12, default 10 */
} deepcw_rx_cfg_t;

typedef struct {
    float pitch_hz;         /* tracked tone, 0 when not locked */
    float snr_db;           /* its detection SNR (noise alone ~5 dB) */
    bool  locked;
    bool  busy;             /* a model run is in progress */
    uint32_t runs;          /* model runs started */
    uint32_t commits;       /* text commits */
    float pending_s;        /* audio waiting to be committed */
} deepcw_rx_status_t;

typedef struct deepcw_rx deepcw_rx_t;

void   deepcw_rx_default_cfg(deepcw_rx_cfg_t *cfg);
size_t deepcw_rx_size(const deepcw_rx_cfg_t *cfg);
/* mem: deepcw_rx_size(cfg) bytes, 8-byte aligned. NULL on a bad cfg or model. */
deepcw_rx_t *deepcw_rx_init(void *mem, const deepcw_rx_cfg_t *cfg, deepcw_rx_cb cb, void *user);
void   deepcw_rx_reset(deepcw_rx_t *rx);
/* Buffer n samples (cheap: the decimator only). */
void   deepcw_rx_push(deepcw_rx_t *rx, const float *x, size_t n);
/* Do up to `units` model steps (each ~16 output frames of one layer, roughly
 * 0.2-0.5M multiply-adds), start runs and commit text. Calls cb from inside. */
void   deepcw_rx_poll(deepcw_rx_t *rx, int units);
void   deepcw_rx_get_status(const deepcw_rx_t *rx, deepcw_rx_status_t *st);
/* a model run is in progress (poll has more work) */
bool   deepcw_rx_busy(const deepcw_rx_t *rx);

/* The model input for audio at 3200 Hz (for tests): spec[T][3] around
 * pitch_hz, T = min(len/48 + 1, max_frames); tmp: 3*max_frames floats.
 * Returns T (0 if too short). */
int deepcw_spectrogram(const float *audio, int len, float pitch_hz, float *spec, int max_frames, float *tmp);

#endif
