# Receiver audio processing (dsp/audio_proc, dsp/ap_nr, dsp/noise_blanker)

Portable C, host-tested (`host/test_audio_proc`), compiled into the firmware but
**not wired into `app/` yet**. Covers the stock AUDIO-menu features: AGC, noise
blanker, adaptive noise reduction, threshold + adaptive squelch, equalizer.

The stock manual (`reference/Instructions_Malahit-DSP_en.pdf`, sections 5.5 and
6.10-6.15) names the parameters but gives **no ranges or time constants**. All
numbers below are our choices and are **unverified against the stock image**.

## Signal flow

```
SAI int16 IQ (160 kHz) -> nb_process_iq16 (in place) -> rx_process -> 16 kHz audio
  -> audio_proc_run(ap, audio, n, level_db):
       squelch detectors (on the raw audio)
       -> NR (speech: spectral Wiener | CW: LMS line enhancer)
       -> AGC (look-ahead peak AGC, or MANUAL GAIN when OFF), limit at LIM
       -> EQ (WFM only: the caller sets AP_EQ_OFF in other modes)
       -> squelch gate (5 ms fade) -> clamp +-1
  -> audio_out
```

Integration (for the app owner):

```c
static nb_t nb; static audio_proc_t ap;      /* ~15.6 KB, e.g. in DTCM */
nb_init(&nb); audio_proc_init(&ap);           /* init returns -1 only if the FFT state does not fit */
/* in the SAI block handler, before rx_process(): */
nb_process_iq16(&nb, (int16_t *)iq, frames);
n = rx_process(&rx, iq, frames, audio, cap);
audio_proc_run(&ap, audio, n, rx_take_level_db(&rx));   /* or S-meter dBm */
/* settings: fill an ap_config_t, hand it to the ISR, apply there with audio_proc_config() */
```

`nb_process_iq16` writes the DMA RX buffer in place; `iq` is `const` in
`app_sai_block` today, so the call site needs a non-const pointer (the buffer is not
reused by DMA until the next half-transfer).

## Noise blanker (IQ, 160 kHz)

Why on the IQ: an impulse is a few samples long at 160 kHz (plus the codec
decimation-filter ringing). After DEC1/DEC2 and the demod filter it is spread over
milliseconds and mixed with the signal, so it cannot be cut out of the audio.

| Item | Value |
|---|---|
| Detect | `I^2+Q^2 > Threshold^2 * mean(I^2+Q^2)` (Threshold = amplitude ratio to RMS) |
| Mean | one-pole, tau 12.8 ms, input clipped to the trigger level (pulses do not raise it) |
| Threshold | 1.5 .. 50, default 6 (manual: do not go below 3) |
| Look-ahead | 32 samples (200 us) delay, so samples before the trigger are blanked |
| Config 1 | zero, 2 before / 6 after |
| Config 2 | zero, 4 before / 24 after (ringing pulses) |
| Config 3 | linear interpolation between the good neighbours, 2 / 6 |
| Config 4 | linear interpolation, 4 / 24 |

With NB off the samples still go through the delay line (no click on toggle).
Counters `pulses` / `blanked` are there for a bench log line.

## AGC

Peak detector (instant attack, hang, exponential decay) on the newest sample; the
gain envelope rises toward it with tau 1 ms; the gain is applied 64 samples (4 ms)
later (look-ahead). `gain = LIM / max(env, LIM / GAIN)`. A final limiter clamps at
LIM (residual overshoot measured 0.13 dB on a +30 dB step). The hang is at least
the look-ahead, so the gain cannot rise while the peak is still in the delay line.

| Mode | attack tau | hang | decay tau | 20 dB recovery |
|---|---|---|---|---|
| FAST | 1 ms | 4 ms (look-ahead) | 50 ms | ~120 ms |
| MEDIUM | 1 ms | 4 ms | 250 ms | ~580 ms |
| SLOW | 1 ms | 1000 ms | 500 ms | ~2.15 s |
| LONG | 1 ms | 2000 ms | 2000 ms | ~6.6 s |

Decay/hang follow the PowerSDR/WDSP convention. The manual calls MEDIUM "MIDDLE".

| Parameter | Range | Default |
|---|---|---|
| AGC LIM (output peak) | -40 .. 0 dBFS | -3 |
| AGC GAIN (max gain) | 0 .. 100 dB | 60 |
| MANUAL GAIN (AGC OFF) | -20 .. +80 dB | 20 |

`ap_agc_gain_db()` / `audio_proc_agc_db()` = the gain now (the "AGC level"
indicator). Manual: the AGC is not used in WFM; the caller selects OFF there.

## Noise reduction

The algorithm follows the bandwidth (manual 6.14): `bw_hz <= 1000` -> CW, else speech.

**Speech**: 256-point frames, hop 128, sqrt-Hann analysis/synthesis, kiss_fftr
(BSD-3-Clause, already linked for FT8; the state is placed in the struct, no malloc;
keep AP_NR_FFT a power of two so kiss_fft does not use its malloc'ing generic
butterfly). Per bin: noise power tracked over frames that look like noise
(P < 3 N, alpha 0.05), +2 dB/s forced rise otherwise; the estimate used is capped at
2.5x the lowest estimate within +-5 bins (+-312 Hz), so a steady carrier is not
learned as noise. Decision-directed a priori SNR (alpha 0.98), Wiener gain
`xi / (1 + xi)`, floored. Latency 256 samples (16 ms).

| NR Threshold | noise over-estimate | gain floor |
|---|---|---|
| 1 | x1.0 (0 dB) | -8 dB |
| 5 (default) | x2.2 (3.4 dB) | -16 dB |
| 10 | x3.7 (5.7 dB) | -26 dB |

**CW**: normalised-LMS adaptive line enhancer, 64 taps, delay 8, mu 0.004, leak
0.99995. Output = prediction (the periodic part). Threshold has no effect
(as stock). No added latency.

## Squelch

* Threshold squelch (SQL): `level_db` from the caller (same units as SQL
  Threshold, e.g. `rx_take_level_db()` dBFS or S-meter dBm). Open above Threshold,
  close below Threshold - 3 dB (`sql_hyst_db`).
* Adaptive squelch (no user threshold in stock; one button):
  * `AP_ASQ_SNR` (AM/SSB/CW): audio power (tau 20 ms) vs a floor that follows the
    power down at once and rises 0.5 dB/s. Open at +9 dB, close below +6 dB after a
    300 ms hold (speech pauses). A carrier held steady for many seconds is learned as
    the floor and will close it (CW keying and speech are fine).
  * `AP_ASQ_FM_NOISE` (NFM): share of the audio power above 4 kHz (4th-order
    high-pass). Discriminator noise is about -3 dB; a 20 dB CNR carrier about -18 dB.
    Open below -12 dB, close above -8 dB (300 ms hold). Assumes the NFM channel
    filter passes discriminator noise above 4 kHz.
* Gate: 5 ms linear fade in/out. Both enabled -> both must be open.

## Equalizer

Five RBJ biquads: low shelf 100 Hz, peaks 300 Hz / 1 kHz / 3 kHz (Q 1), high
shelf 6 kHz. Pre-gain = -(largest boost)/2. `ap_eq_design(eq, preset, fs)` takes the
rate, so WFM audio at another rate can use it. Gains (dB):

| Preset | 100 | 300 | 1k | 3k | 6k |
|---|---|---|---|---|---|
| SOFT | +2 | +1 | 0 | -2 | -4 |
| LIVE | -2 | 0 | +2 | +3 | +2 |
| CLUB | 0 | +3 | +4 | +3 | 0 |
| ROCK | +5 | -2 | -3 | +2 | +5 |
| BASS | +8 | +4 | 0 | 0 | 0 |
| JAZZ | +3 | +1 | -1 | +2 | +3 |
| POP | -1 | +2 | +4 | +2 | -1 |
| VOICE | -8 | -2 | +3 | +4 | -3 |

The stock curves are unknown (names only).

## Cost (Cortex-M7 480 MHz, estimates from the inner loops; host timing in the test)

| Block | per sample | % of 480 MHz |
|---|---|---|
| NB (per 160 kHz IQ frame) | ~35 cycles | ~1.2 % |
| NR speech (per hop 128: 2 x real FFT 256 ~13k, bins ~11k, window/OLA ~3k) | ~210 cycles | ~0.7 % |
| NR CW (LMS 64 taps, 3 MAC/tap) | ~450 cycles | ~1.5 % |
| AGC | ~25 cycles | 0.1 % |
| EQ (up to 5 sections) | ~40 cycles | 0.15 % |
| Squelch detectors + gate | ~30 cycles | 0.1 % |

Worst case (NB + CW NR + AGC + EQ + squelch) about 3 % on top of today's ~23 %.
RAM: `audio_proc_t` ~15.6 KB (NR 15 KB of it: buffers + two FFT states),
`nb_t` 368 B; no heap, small stack.
