/* noise_blanker.h — impulse noise blanker on the 160 kHz IQ (before decimation).
 *
 * Why here and not on the audio: an impulse in the 160 kHz IQ is a few samples
 * long (plus the codec's decimation-filter ringing). After DEC1/DEC2 and the
 * demodulation filter it is smeared over milliseconds and mixed with the wanted
 * signal, so it can no longer be cut out. The blanker therefore works in place on
 * the SAI int16 block (L slot = Q, R slot = I) before rx_process(); I and Q are
 * treated alike, so the IQ swap setting does not matter. No interface change to
 * rx_chain is needed.
 *
 * Detection: |x|^2 > Threshold^2 * mean |x|^2 (Threshold is an amplitude ratio to
 * the RMS of the whole 160 kHz window; the manual advises >= 3). The mean (tau
 * 12.8 ms) is updated with the power clipped to the trigger level, so pulses do not
 * raise it but a real level step is followed within a few ms.
 * Output is delayed by NB_DELAY samples (200 us) so samples just before the
 * trigger can be blanked too.
 *
 * Config (stock "Config" values; the stock meanings are unknown):
 *   1: zero,        2 before / 6 after       (~50 us)
 *   2: zero,        4 before / 24 after      (~180 us, for ringing pulses)
 *   3: interpolate, 2 before / 6 after       (linear between the good neighbours)
 *   4: interpolate, 4 before / 24 after
 *   5: cubic (Hermite), 2 before / 6 after   (value and slope from the good samples on both sides)
 *   6: cubic, 4 before / 24 after
 * (Cubic fill from GALENA SDR by Selenium2106.)
 *
 * The fill is made where the wanted signal is at 0 Hz (nb_set_shift): the good samples either
 * side of the gap are turned back by the dial's offset in the I/Q (12 kHz on HF), the line or
 * cubic is drawn between them, and the fill is turned forward again. In the raw I/Q a 12 kHz
 * signal turns through a cycle across a 13-sample gap and neither a line nor a cubic can follow
 * it (host: GALENA's cubic fill was no better than the line there, and worse for long gaps).
 * Shift 0 is the plain fill.
 * Portable C, no allocation.
 */
#ifndef NOISE_BLANKER_H
#define NOISE_BLANKER_H
#include <stdint.h>
#include <stddef.h>

#define NB_DELAY      32            /* look-ahead, samples at 160 kHz */
#define NB_NCONFIG    6
#define NB_THRESH_MIN 1.5f
#define NB_THRESH_MAX 50.0f

typedef struct {
    int   on, config;
    float thresh;                   /* amplitude ratio */
    float th2;                      /* thresh^2 */
    int   pre, post, interp;
    float avg;                      /* mean power (int16 units^2) */
    int   warm;
    float dr[NB_DELAY], di[NB_DELAY];
    uint8_t mark[NB_DELAY];
    int   pos, post_cnt;
    int   gap_left;                 /* interpolation in progress */
    float ir, ii, sr, si;           /* current interpolated value and step (at 0 Hz) */
    float rot_r, rot_i;             /* e^{j w}: one sample of the dial's offset (nb_set_shift) */
    float ph_r, ph_i;               /* e^{j w n}, n samples into the gap */
    float last_r, last_i;           /* last sample output (good or interpolated) */
    float prev_r, prev_i;           /* the one before (slope at the start of a gap) */
    int   cub, gap_n, gap_j;        /* cubic gap in progress: length + 1, step */
    float c0r, c0i, c1r, c1i, m0r, m0i, m1r, m1i;   /* Hermite ends and slopes (per sample, at 0 Hz) */
    uint32_t pulses, blanked;       /* counters for the bench log */
} nb_t;

void nb_init(nb_t *nb);
/* config 1..NB_NCONFIG, thresh NB_THRESH_MIN..MAX (clamped). Cheap. */
void nb_set(nb_t *nb, int on, float thresh, int config);
/* Where the wanted signal sits in the I/Q this blanker sees (Hz at 160 kHz, the raw R + jL
 * slots: negate it when the I/Q swap or the Q invert, not both, mirrors the spectrum). It may be
 * called while nb_process_iq16 runs in an interrupt: a gap that starts between the two writes is
 * turned by a slightly wrong angle, nothing worse. */
void nb_set_shift(nb_t *nb, float hz);
/* In place on `frames` interleaved int16 stereo frames. When off, the samples pass
 * unchanged but still through the delay line (no click when NB is toggled). */
void nb_process_iq16(nb_t *nb, int16_t *lr, size_t frames);

#endif
