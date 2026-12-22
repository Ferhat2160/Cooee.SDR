/* ap_hamnoise.h — neural noise reduction ("NR type: Neural") for the 16 kHz audio.
 *
 * Wraps HamNoise v2 (third_party/hamnoise, MIT, e04): a 64-unit GRU that predicts a
 * gain per bin of a 256-point STFT at 9.6 kHz (144-sample hop). Two models: CW (BW <=
 * 1 kHz) and voice, with int8 weights (ap_hamnoise_net.c, tools/hamnoise_q8.py; 103 KB).
 * Around the model:
 *
 *   16 kHz --(3/5 polyphase, 238-tap 48 kHz low-pass, 4.2 kHz)--> 9.6 kHz
 *     -> level normaliser (slow RMS to AP_HN_TARGET; the model has no gain invariance)
 *     -> model -> wet/dry mix with the dry signal delayed the model's 144 samples
 *     -> undo the normaliser gain -> (5/3 polyphase, same low-pass) -> 16 kHz
 *
 * Works in blocks of 240 input samples (one model hop); latency AP_HN_DELAY samples
 * at 16 kHz (35 ms). No allocation, fixed state, plain C.
 */
#ifndef AP_HAMNOISE_H
#define AP_HAMNOISE_H

#include <stdint.h>
#include <stddef.h>

#ifndef COOEE_HN
#define COOEE_HN 1                  /* 0: no network linked (make HN=0, NN=1): Neural = bypass */
#endif

#define AP_HN_BLK        240        /* 16 kHz samples per model hop */
#define AP_HN_HOP        144        /* 9.6 kHz samples per model hop */
#define AP_HN_TAPS       238        /* 48 kHz prototype low-pass (TAPS - 1 a multiple of 3: the
                                     * whole delay comes to a whole number of 16 kHz samples) */
#define AP_HN_HD         80         /* down-path history, 16 kHz samples (ceil(TAPS / 3)) */
#define AP_HN_HU         48         /* up-path history, 9.6 kHz samples (ceil(TAPS / 5)) */
#define AP_HN_MDLY       144        /* model latency, 9.6 kHz samples (the stream frames the
                                     * oldest 256 of 288 buffered: one hop) */
#define AP_HN_DELAY      559        /* whole latency, 16 kHz samples: (720 + 237 + 720) / 3 at 48 kHz */
#define AP_HN_STREAM_MEM 16384      /* bytes for the HamNoise stream state (checked at init) */

typedef enum { AP_HN_CW = 0, AP_HN_VOICE, AP_HN_BYPASS } ap_hn_model_t;

typedef struct {
    _Alignas(8) uint8_t stream[AP_HN_STREAM_MEM];   /* denoise_stream_t */
    float inq[AP_HN_BLK], outq[AP_HN_BLK];   /* 16 kHz block in / finished block out */
    int   k;                        /* position in the current block */
    float hd[AP_HN_HD];             /* down-path input history */
    float hu[AP_HN_HU];             /* up-path input history */
    float dry[AP_HN_MDLY + AP_HN_HOP];  /* normalised dry signal, delayed AP_HN_MDLY */
    float gd[AP_HN_MDLY + AP_HN_HOP];   /* normaliser gain per sample, same delay */
    float dn[3][AP_HN_HD];          /* down polyphase banks, taps reversed, x3 */
    float up[5][AP_HN_HU];          /* up polyphase banks, taps reversed, x5 */
    float buf[AP_HN_HD + AP_HN_BLK];    /* scratch (kept off the interrupt stack) */
    float ub[AP_HN_HU + AP_HN_HOP];
    float fo[256];                  /* synthesised frame */
    float pw, g;                    /* normaliser: smoothed power, gain */
    float wet;                      /* 0..1: share of the model output */
    ap_hn_model_t model;
} ap_hn_t;

/* Returns 0, or -1 if the stream state does not fit AP_HN_STREAM_MEM. */
int  ap_hn_init(ap_hn_t *h);
void ap_hn_reset(ap_hn_t *h);                    /* clear the signal state */
void ap_hn_set(ap_hn_t *h, ap_hn_model_t model, float wet);  /* resets on a model change */
void ap_hn_process(ap_hn_t *h, float *x, size_t n);          /* in place, delay AP_HN_DELAY */

#endif
