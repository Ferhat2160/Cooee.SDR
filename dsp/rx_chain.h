/* rx_chain.h — portable receive DSP for the Malahit (runs on target and host).
 *
 *   SAI IQ (int16, 160 kHz, L slot = Q, R slot = I)
 *     -> complex x = I + jQ  (optional swap / Q invert = stock "IQ swap")
 *     -> NCO shift by -shift_hz (moves the wanted dial frequency to 0 Hz)
 *     -> DEC1 /5 -> 32 kHz -> DEC2 /2 -> 16 kHz complex baseband
 *     -> demod: complex band-pass (USB/LSB/CW) or envelope (AM)
 *     -> real audio, 16 kHz, nominal full scale +-1.0
 *
 * The tuner LO sits at (dial - shift_hz) so the signal of interest is away from
 * the DC/LO-leakage spike at the centre of the IQ spectrum.
 * Pure C99, no allocation, no platform headers.
 */
#ifndef RX_CHAIN_H
#define RX_CHAIN_H

#include <stdint.h>
#include <stddef.h>

#define RX_FS_IN        160000
#define RX_FS_OUT       16000
#define RX_DECIM        (RX_FS_IN / RX_FS_OUT)   /* 10 */
#define RX_DEMOD_MAXTAPS 255                     /* odd */

typedef enum { RX_MODE_USB = 0, RX_MODE_LSB, RX_MODE_CW, RX_MODE_AM } rx_mode_t;

typedef struct { float re, im; } rx_cf32;

typedef struct {
    /* configuration */
    rx_mode_t mode;
    float     bw_lo_hz, bw_hi_hz;   /* audio passband (SSB/CW); AM uses bw_hi as half-width */
    int       iq_swap;               /* 0: I=R slot, Q=L slot (stock wiring) */
    int       q_invert;              /* flip spectrum (sideband orientation fix) */
    float     shift_hz;

    /* NCO (complex phasor recurrence, renormalised) */
    float nco_re, nco_im, step_re, step_im;
    int   nco_renorm;

    /* decimators: history duplicated so the FIR window is contiguous */
    rx_cf32 d1[2 * 32]; int d1_pos, d1_phase;
    rx_cf32 d2[2 * 48]; int d2_pos, d2_phase;

    /* demodulation filter (complex taps) */
    float   hr[RX_DEMOD_MAXTAPS], hi[RX_DEMOD_MAXTAPS];
    int     ntaps;
    rx_cf32 fh[2 * RX_DEMOD_MAXTAPS]; int f_pos;

    float am_dc;                     /* AM carrier/DC removal state */
    float lvl_acc; uint32_t lvl_n;   /* S-meter: passband power accumulator */
} rx_t;

void   rx_init(rx_t *rx);
/* Set where the wanted signal is in the 160 kHz IQ window (Hz, + = above LO). */
void   rx_set_shift(rx_t *rx, float shift_hz);
/* Select demod + audio passband. Recomputes the demod filter (not ISR-cheap). */
void   rx_set_mode(rx_t *rx, rx_mode_t mode, float bw_lo_hz, float bw_hi_hz);
/* Copy the demod configuration (mode, passband, filter taps) from a staging rx_t
 * prepared with rx_set_mode(): lets the slow filter design run outside the ISR
 * and the swap happen in a short critical section. */
void   rx_copy_mode(rx_t *dst, const rx_t *src);
/* Mean passband power since the last call, dBFS (full-scale tone = 0). */
float  rx_take_level_db(rx_t *rx);
/* Process `frames` stereo int16 frames (L,R interleaved). Writes up to `cap`
 * 16 kHz audio samples to `audio`, returns the count (~frames/10, phase-exact). */
size_t rx_process(rx_t *rx, const int16_t *lr, size_t frames, float *audio, size_t cap);

#endif
