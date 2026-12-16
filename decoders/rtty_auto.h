/* rtty_auto.h — RTTY with automatic tones, shift, baud and polarity.
 *
 * Wraps the classic decoder (rtty_rx) and sets it up from what it hears:
 *
 *   audio (16 kHz) -> 2:1 to 8 kHz
 *     -> spectrum: 1024-point FFT (7.8 Hz bins) every 64 ms, averaged (~1 s);
 *        the strongest pair of peaks of similar level (within 9 dB), 70..1000 Hz
 *        apart, at least 5 dB over the noise floor (median), inside the search
 *        range: the mark and space tones (with a fixed shift: the strongest
 *        pair that far apart). Shift snaps to the nearest of 85/170/200/340/425/450/
 *        850 Hz within 12 % (keying at 75-100 Bd pulls the peaks); the centre is the tones' measured midpoint.
 *     -> timing: the two tones, filtered about 1/shift long, give a
 *        decision; its transitions (with hysteresis) give intervals. For each
 *        rate 34..100 Bd (bit T) the intervals score
 *          mean cos(2 pi D/T) + mean cos(4 pi D/T)      (D < 8.5 T)
 *        (whole bits, and half bits for 1.5 stop bits), and the rate needs
 *        >= 10 % of its intervals near one bit, so half and double rates lose.
 *        Baud snaps to 45.45/50/75/100 within 3 %.
 *   A result has to repeat (0.5 s apart, measured shifts compared) to lock
 *   or to change a lock; then
 *   rtty_rx is reconfigured (gen counts these). Losing the signal keeps the
 *   lock. With reverse = auto the decoder's own test (the inverted framer
 *   frames clearly better) flips polarity; reconfiguring keeps the polarity.
 *   Stop bits (1, 1.5, 2) come from the decoder's character spacing.
 *
 * Fixed baud and/or shift narrow the search. With both fixed nothing is
 * searched: the tones sit at centre_hz (2210) as in plain rtty_rx.
 * Text is passed on only while locked and not muted (RTTY-DEEP decodes
 * instead; the classic decoder still finds the polarity for it).
 *
 * Memory: sizeof(rtty_auto_t), about 36 KB (the caller's).
 * About 1.1 s of signal for the tones, ~2-4 s for the baud. CPU: the FFT,
 * two NCOs at 8 kHz, a baud search once a second (~40 k cosf), plus rtty_rx.
 */
#ifndef RTTY_AUTO_H
#define RTTY_AUTO_H

#include "rtty_rx.h"

#define RTTY_AUTO_NFFT 1024              /* at 8 kHz: 7.8125 Hz bins */
#define RTTY_AUTO_NIV  256               /* transition intervals kept */
#define RTTY_AUTO_RING 32                /* tone filter, 0.5 ms ticks */

typedef struct {
    int   sample_rate;          /* 16000 (an even multiple of 4000) */
    float fmin_hz, fmax_hz;     /* tone search range, default 200..3000 */
    float baud;                 /* 0 = auto, else fixed (34..100) */
    float shift_hz;             /* 0 = auto, else fixed */
    float centre_hz;            /* used only when baud and shift are both fixed */
    int   reverse;              /* 0 mark low, 1 mark high, -1 auto */
    bool  reverse_guess;        /* the starting polarity for auto (USB: true) */
    bool  unshift_on_space;
    float min_snr_db;
} rtty_auto_cfg_t;

typedef struct {
    bool     locked;            /* the decoder runs with found settings */
    float    centre_hz, shift_hz, baud;
    float    stop_bits;         /* 1, 1.5, 2; 0 = not known yet */
    bool     reversed;          /* mark is the upper tone */
    float    tone_snr_db;       /* weaker tone over the noise floor (spectrum) */
    uint32_t gen;               /* counts (re)configurations */
    rtty_rx_status_t rx;
} rtty_auto_status_t;

typedef struct {
    rtty_auto_cfg_t cfg;
    rtty_rx_cb cb;
    void      *user;
    bool       mute;
    bool       search;          /* baud or shift is auto */
    /* 2:1 decimator */
    float      x1, x2;
    int        dphase, ddec;
    /* spectrum */
    float      fbuf[RTTY_AUTO_NFFT];
    int        fpos, fnew;
    float      tmp[RTTY_AUTO_NFFT];   /* windowed frame; median scratch */
    float      avg[RTTY_AUTO_NFFT / 2];
    int        nframes, hops;
    void      *fft;
    unsigned char fft_mem[RTTY_AUTO_NFFT * 12 + 512];   /* kiss_fftr state */
    float      fft_out[RTTY_AUTO_NFFT + 2];
    /* timing demod on the trial tones (8 kHz in, 2 kHz ticks) */
    float      trial_c, trial_s;  /* tones the timing runs on (0 = none) */
    float      nre[2], nim[2], rre[2], rim[2], are[2], aim[2];
    int        an;
    float      rgre[2][RTTY_AUTO_RING], rgim[2][RTTY_AUTO_RING], sre[2], sim[2];
    int        rp, L, resum;
    uint32_t   tick;
    float      d_prev;
    int        dstate;
    uint32_t   tz_i, tl_i;      /* last zero crossing, last transition: tick + fraction */
    float      tz_f, tl_f;
    bool       tl_ok;
    float      iv[RTTY_AUTO_NIV];
    int        niv, ivp;
    /* candidates and lock */
    float      cand_c, cand_s;  /* last pair seen: centre, measured shift */
    int        pair_rep;
    float      tone_snr;
    float      baud_est, baud_prev; /* last two baud searches (0 = none) */
    int        evals;
    bool       locked;
    float      lk_c, lk_r, lk_s, lk_b; /* lk_r: measured shift, lk_s: snapped */
    float      nc_c, nc_s, nc_b; /* a different result waiting for a repeat */
    int        nc_rep;
    uint32_t   gen;
    rtty_rx_t  rx;
} rtty_auto_t;

void rtty_auto_default_cfg(rtty_auto_cfg_t *c);
void rtty_auto_init(rtty_auto_t *a, const rtty_auto_cfg_t *cfg, rtty_rx_cb cb, void *user);
void rtty_auto_push(rtty_auto_t *a, const float *x, size_t n);
void rtty_auto_get_status(const rtty_auto_t *a, rtty_auto_status_t *st);
/* Text off (RTTY-DEEP is decoding); the detection keeps running. */
void rtty_auto_mute(rtty_auto_t *a, bool mute);

#endif
