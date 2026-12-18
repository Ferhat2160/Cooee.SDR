/* rf_agc.h — automatic MSI001 IF gain ("RF GAIN: AGC").
 *
 * Keeps the wideband I/Q peak inside a window below full scale, so a strong signal
 * anywhere in the I/Q bandwidth cannot clip the codec, while a quiet band gets as much
 * gain as the tuner has (lifting the tuner's noise well above the codec's own noise).
 *
 * Called every RF_AGC_TICK_MS with the largest |I| or |Q| seen in that time and the
 * count of clipped samples. Fast attack, slow release:
 *   clipped samples:                    -RF_AGC_CLIP_STEP at once (the true level is
 *                                       unknown, it may be far above full scale)
 *   peak > RF_AGC_HARD_DB:              -RF_AGC_HARD_STEP at once
 *   peak > RF_AGC_HIGH_DB:              -RF_AGC_STEP at once
 *   held peak < RF_AGC_LOW_DB for RF_AGC_HOLD_MS (unbroken):  +RF_AGC_STEP
 *   in between: hold (no hunting inside the 12 dB window)
 * The held peak remembers the strongest recent peak (scaled to the current gain) and
 * decays RF_AGC_DECAY_DB_S: after a burst (AIS, pager, a CW or SSB station keying)
 * the gain does not creep back up in the gaps and clip the next burst. On a quiet band
 * the held peak is the noise peak, so the gain still rises 3 dB a second.
 * rf_agc_retune() forgets the held peak (a frequency jump leaves the old signals). 
 * Gain stays within RF_AGC_MIN..RF_AGC_MAX dB. */
#ifndef RF_AGC_H
#define RF_AGC_H
#include <stdint.h>

#define RF_AGC_TICK_MS    250u
#define RF_AGC_MIN        0
#define RF_AGC_MAX        59
#define RF_AGC_HARD_DB    (-3.0f)
#define RF_AGC_HIGH_DB    (-9.0f)
#define RF_AGC_LOW_DB     (-21.0f)
#define RF_AGC_CLIP_STEP  15
#define RF_AGC_HARD_STEP  9
#define RF_AGC_STEP       3
#define RF_AGC_HOLD_MS    1000u
#define RF_AGC_DECAY_DB_S 1.0f

typedef struct {
    int      gain;        /* dB, the IF gain to use */
    uint32_t low_ms;      /* time the held peak has stayed below RF_AGC_LOW_DB */
    float    hold_db;     /* held peak, dBFS at the current gain */
} rf_agc_t;

void rf_agc_init(rf_agc_t *a, int start_gain);
/* peak: 0..1 of full scale; clips: samples at full scale in the tick.
 * Returns the new gain (also in a->gain). */
int  rf_agc_step(rf_agc_t *a, float peak, uint32_t clips, uint32_t dt_ms);
void rf_agc_retune(rf_agc_t *a);
#endif
