/* rf_agc.c — see rf_agc.h */
#include "rf_agc.h"
#include <math.h>

#define HOLD_FLOOR_DB (-200.0f)

void rf_agc_init(rf_agc_t *a, int start_gain)
{
    a->gain = start_gain < RF_AGC_MIN ? RF_AGC_MIN : start_gain > RF_AGC_MAX ? RF_AGC_MAX : start_gain;
    a->low_ms = 0;
    a->hold_db = HOLD_FLOOR_DB;
}

void rf_agc_retune(rf_agc_t *a) { a->hold_db = HOLD_FLOOR_DB; a->low_ms = 0; }

static void change(rf_agc_t *a, int d)
{
    int g = a->gain + d;
    if (g < RF_AGC_MIN) g = RF_AGC_MIN;
    if (g > RF_AGC_MAX) g = RF_AGC_MAX;
    a->hold_db += (float)(g - a->gain);       /* the remembered peak moves with the gain */
    a->gain = g;
    a->low_ms = 0;
}

int rf_agc_step(rf_agc_t *a, float peak, uint32_t clips, uint32_t dt_ms)
{
    float db = 20.0f * log10f(peak + 1e-9f);
    a->hold_db -= RF_AGC_DECAY_DB_S * (float)dt_ms / 1000.0f;
    if (a->hold_db < HOLD_FLOOR_DB) a->hold_db = HOLD_FLOOR_DB;
    if (db > a->hold_db) a->hold_db = db;
    if (clips)                    change(a, -RF_AGC_CLIP_STEP);
    else if (db > RF_AGC_HARD_DB) change(a, -RF_AGC_HARD_STEP);
    else if (db > RF_AGC_HIGH_DB) change(a, -RF_AGC_STEP);
    else if (a->hold_db < RF_AGC_LOW_DB) {
        a->low_ms += dt_ms;
        if (a->low_ms >= RF_AGC_HOLD_MS) change(a, +RF_AGC_STEP);
    } else a->low_ms = 0;
    return a->gain;
}
