/* test_rf_agc.c — RF AGC (dsp/rf_agc.c) against a simple tuner model: the I/Q peak at
 * the codec is the antenna peak (dBFS at IF gain 0) plus the IF gain; above 0 dBFS the
 * codec clips. */
#include "rf_agc.h"
#include <math.h>
#include <stdio.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL: " __VA_ARGS__); printf("\n"); g_fail++; } } while (0)

typedef struct { int changes, clipped_ticks; float pk_min, pk_max; } run_t;

/* run for ms with the antenna peak ant_db; stats from settle_ms on */
static run_t run(rf_agc_t *a, float ant_db, uint32_t ms, uint32_t settle_ms)
{
    run_t r = { 0, 0, 1e9f, -1e9f };
    for (uint32_t t = 0; t < ms; t += RF_AGC_TICK_MS) {
        float db = ant_db + (float)a->gain;
        uint32_t clips = db >= 0.0f ? 100u : 0u;
        float pk = db >= 0.0f ? 1.0f : powf(10.0f, db / 20.0f);
        int old = a->gain;
        rf_agc_step(a, pk, clips, RF_AGC_TICK_MS);
        if (t >= settle_ms) {
            if (a->gain != old) r.changes++;
            if (clips) r.clipped_ticks++;
            float now = ant_db + (float)a->gain;
            if (now < r.pk_min) r.pk_min = now;
            if (now > r.pk_max) r.pk_max = now;
        }
    }
    return r;
}

int main(void)
{
    rf_agc_t a;
    printf("RF AGC\n");

    /* 1. quiet band (noise peak -90 dBFS at gain 0): climbs to the maximum, +3 dB/s */
    rf_agc_init(&a, 30);
    run(&a, -90.0f, 5000, 0);
    printf("  quiet band: gain %d after 5 s\n", a.gain);
    CHECK(a.gain == 45, "quiet band: gain %d after 5 s, want 45 (+3 dB per second)", a.gain);
    run(&a, -90.0f, 10000, 0);
    CHECK(a.gain == RF_AGC_MAX, "quiet band: gain %d, want %d", a.gain, RF_AGC_MAX);

    /* 2. strong signal (-20 dBFS at gain 0) from full gain: down in under 1.5 s, then
     *    holds in the window without clipping or hunting */
    rf_agc_init(&a, RF_AGC_MAX);
    run_t r = run(&a, -20.0f, 1500, 0);
    float pk = -20.0f + (float)a.gain;
    printf("  strong signal: gain %d after 1.5 s (peak %.0f dBFS)\n", a.gain, pk);
    CHECK(pk <= RF_AGC_HIGH_DB, "strong signal: peak %.0f dBFS after 1.5 s", pk);
    r = run(&a, -20.0f, 60000, 0);
    printf("  strong signal, 60 s: %d gain changes, peak %.0f..%.0f dBFS\n", r.changes, r.pk_min, r.pk_max);
    CHECK(r.changes == 0, "strong signal: %d gain changes in 60 s (hunting)", r.changes);
    CHECK(r.clipped_ticks == 0, "strong signal: %d clipped ticks", r.clipped_ticks);
    CHECK(r.pk_max <= RF_AGC_HIGH_DB && r.pk_min >= RF_AGC_LOW_DB, "strong signal: peak %.0f..%.0f outside the window", r.pk_min, r.pk_max);

    /* 3. a strong carrier appears on a quiet band: clipping ends within 4 ticks (1 s) */
    rf_agc_init(&a, RF_AGC_MAX);
    run(&a, -90.0f, 2000, 0);
    int clipped = 0;
    for (int k = 0; k < 8; ++k) { run_t q = run(&a, -10.0f, RF_AGC_TICK_MS, 0); if (q.clipped_ticks) clipped = k + 1; }
    printf("  carrier appears: clipped for %d ticks, gain %d\n", clipped, a.gain);
    CHECK(clipped <= 4, "carrier appears: clipped for %d ticks", clipped);
    /*    and goes again: the held peak decays, then the gain comes back to the maximum */
    int t_back = 0;
    for (t_back = 0; t_back < 300 && a.gain < RF_AGC_MAX; ++t_back) run(&a, -90.0f, 1000, 0);
    printf("  carrier gone: back at maximum after %d s\n", t_back);
    CHECK(a.gain == RF_AGC_MAX && t_back <= 90, "carrier gone: gain %d after %d s", a.gain, t_back);
    /*    a retune (new band) forgets the carrier: 3 dB a second again */
    rf_agc_init(&a, RF_AGC_MAX);
    run(&a, -10.0f, 3000, 0);
    rf_agc_retune(&a);
    int g0 = a.gain;
    run(&a, -90.0f, 5000, 0);
    CHECK(a.gain >= g0 + 12, "after retune: gain %d -> %d in 5 s, want +12 or more", g0, a.gain);

    /* 4. a signal so strong that gain 0 still clips: gain stays at the minimum */
    rf_agc_init(&a, 30);
    run(&a, 6.0f, 5000, 0);
    CHECK(a.gain == RF_AGC_MIN, "overload: gain %d, want %d", a.gain, RF_AGC_MIN);

    /* 5. short bursts below the window (e.g. SSB pauses) do not raise the gain: the low
     *    time must be unbroken for RF_AGC_HOLD_MS */
    rf_agc_init(&a, 40);
    for (int k = 0; k < 40; ++k) { run(&a, -55.0f, 750, 0); run(&a, -52.0f, 250, 0); }   /* -15 / -12 dBFS at 40 */
    CHECK(a.gain == 40, "speech pauses: gain %d, want 40", a.gain);
    rf_agc_init(&a, 40);
    for (int k = 0; k < 40; ++k) { run(&a, -70.0f, 750, 0); run(&a, -52.0f, 250, 0); }    /* pause -30 dBFS, talk -12 */
    printf("  SSB-like (750 ms pauses): gain %d\n", a.gain);
    CHECK(a.gain == 40, "short pauses raised the gain to %d", a.gain);

    /* 6. bursts (e.g. AIS: 26 ms, here a 250 ms tick at +20 dBFS at gain 59 every 10 s)
     *    on a quiet channel: after the first bursts the gain stops creeping up between
     *    them, so later bursts do not clip */
    rf_agc_init(&a, RF_AGC_MAX);
    int clip_late = 0, gmin = 99, gmax = -1;
    for (int b = 0; b < 30; ++b) {
        run_t q = run(&a, -39.0f, RF_AGC_TICK_MS, 0);            /* the burst */
        if (b >= 5 && q.clipped_ticks) clip_late++;
        run(&a, -90.0f, 10000 - RF_AGC_TICK_MS, 0);              /* quiet gap */
        if (b >= 5) { if (a.gain < gmin) gmin = a.gain; if (a.gain > gmax) gmax = a.gain; }
    }
    printf("  bursts every 10 s: %d of the last 25 clipped, gain %d..%d\n", clip_late, gmin, gmax);
    CHECK(clip_late == 0, "bursts: %d of the last 25 clipped", clip_late);

    printf(g_fail ? "test_rf_agc: %d FAILED\n" : "test_rf_agc: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
