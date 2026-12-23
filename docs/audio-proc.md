# Receiver audio processing (dsp/audio_proc, dsp/ap_nr, dsp/ap_hamnoise, dsp/noise_blanker)

Portable C, host-tested (`host/test_audio_proc`), compiled into the firmware but
**not wired into `app/` yet**. Covers the stock AUDIO-menu features: AGC, noise
blanker, adaptive noise reduction, threshold + adaptive squelch, equalizer.

The stock user manual (sections 5.5 and
6.10-6.15) names the parameters but gives **no ranges or time constants**. All
numbers below are our choices and are **unverified against the stock image**.

## Signal flow

```
SAI int16 IQ (160 kHz) -> nb_process_iq16 (in place) -> rx_process -> 16 kHz audio
  -> audio_proc_run(ap, audio, n, level_db):
       squelch detectors (on the raw audio)
       -> NR (Spectral: speech Wiener | CW LMS line enhancer;  Neural: Cooee NR voice | HamNoise CW)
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
| Config 5 | cubic (Hermite) interpolation: value and slope at both ends, 2 / 6 (GALENA SDR) |
| Config 6 | cubic, 4 / 24 |

Configs 3 to 6 fill the gap with the dial at 0 Hz (`nb_set_shift`, set with the taps' shift
in `siq_set_shifts`). The good samples either side are turned back by the dial's offset in
the I/Q (12 kHz on HF, 0 on WFM), the line or cubic is drawn between them, and the fill is
turned forward again. In the raw I/Q a 12 kHz signal turns through a cycle across a long gap
and no line or cubic follows it. The sign flips when exactly one of I/Q swap and Q invert is
on (either mirrors the spectrum). Host (`test_audio_proc`), strong carrier with sharp pulses:

| Carrier | Config | Raw I/Q fill | Fill at the dial |
|---|---|---:|---:|
| on the dial | 3 | 5.6 dB | 42.8 dB |
| on the dial | 4 | 0.3 dB | 37.6 dB |
| 2.8 kHz off | 3 | 4.4 dB | 26.6 dB |
| 2.8 kHz off | 5 | 4.8 dB | 35.4 dB |

The cubic follows a signal a few kHz off the dial (SSB audio) better than the line; on the
dial and with ringing pulses the line is better. Radio: DSP load 29.1 % with the blanker on at
configs 2, 4 and 6 alike (off 27.7 %): the fill runs only in the gaps.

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
| MANUAL GAIN (AGC OFF) | -60 .. +80 dB (menu: DSP > AGC > Manual gain, -60 .. +60) | 20 |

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

### Neural (MENU > DSP > Noise > NR type: Neural)

Two networks, picked like the spectral NR by the bandwidth: the HamNoise CW model
(`bw_hz <= 1000`) and the Cooee NR voice network (wider). `dsp/ap_hamnoise.c` wraps
both. It resamples, normalises the level, mixes the network's output with the dry
signal and keeps the delay. Each network has its own block, hop and delay.

**Memory.** The neural state (`ap_hn_t`, 47 KB) is not part of `audio_proc_t`. The
firmware allocates it from the heap while NR N is on and attaches it with
`audio_proc_attach_hn()` (the audio interrupt masked), and frees it when NR N goes off.
The voice network's scratch (22 KB) is in ITCM. The heap is the rest of AXI SRAM (about
361 KB), and FT8 takes 328 KB of it in one block, so NR N and FT8/FT4 cannot run
together. If NR N cannot get its memory, or FT8/FT4 needs it, NR goes off and the decode
panel says so. It goes off rather than to the spectral NR, so the rail box's cycle
(NR OFF, NR, NR N) still comes back round to NR OFF.

**Voice: Cooee NR** (`dsp/ap_cnr.c`; trained with `tools/nr_train`, see its README).

- **Signal processing:** a band-split RNN at 9.6 kHz.
  - Frames are 288-point sqrt-Hann, every 96 samples (10 ms).
  - Bins 0..120 (0–4 kHz) are cut into 12 bands. Higher bins take the top band's gain.
  - The frame power is normalised by a one-pole average with a time constant of 50
    frames. Each band's compressed complex spectrum (X / sqrt|X|) goes through a
    linear encoder and a layer norm, to 32 features.
- **Network:** 4 blocks. Each has:
  - a GRU (32) along time per band, with weights shared by the bands, then a linear
    layer, with a residual;
  - a convolution across the bands (3 bands, 32 → 32), with a residual.
- **Output:** a shared decoder (layer norm → linear → tanh), then a linear layer and a
  sigmoid per band, giving a gain per bin. Overlap-add follows.
- **Size:** 53,600 int8 weights with a scale per row, plus 3,609 floats (66 KB).
- **Training:**
  - Speech: LibriSpeech train-clean-100, through a simulated SSB channel (clipping,
    passband, ±60 Hz mistuning, Rician and two-path fading, the 2.8 kHz filter).
  - Noise: recorded on the radio on 7 bands.
  - It was then fine-tuned with HamNoise v3 (its WASM) as a teacher.
- **Execution:** the work of one hop is cut into 10 slices: analysis, 4 × (time,
  band), synthesis. The wrapper starts a hop at each 160-sample block. Its slices run
  in the next audio calls, finishing by 3/4 of the block, and the result plays at the
  next block. The SAI interrupt therefore never carries a whole hop.
- **Latency:** 719 samples (45 ms). That is the CW path's 559 plus one block, because
  the network's 192-sample frame delay replaces HamNoise's 144.
- **Level:** the network normalises its own input, so the wrapper's level normaliser is
  not used on this path (a fixed gain of 1).

**CW: HamNoise v2** ([e04/HamNoise](https://github.com/e04/HamNoise) at 4efe0c5, MIT,
`third_party/hamnoise`).

- **Signal processing:** per 144-sample hop at 9.6 kHz, a 256-point Hann STFT.
- **Network:** log1p magnitudes → layer norm → GRU 64 → layer norm → dense 64 (SiLU)
  → dense 129 → sigmoid × 1.2, giving a gain per bin. Overlap-add follows.
- **Size:** about 50 k weights, int8 with a scale per row (`tools/hamnoise_q8.py`).
- **Latency:** 559 samples (35 ms).

Only the CW model is in the build. HamNoise's voice model was dropped from
`ap_hamnoise_q8.h` (`tools/hamnoise_q8.py` writes the CW model alone), which saved 50 KB of
flash; a build with HamNoise but without the Cooee NR network (`COOEE_CNR=0`) stops with an
error. The float voice weights stay in `third_party/hamnoise` as HamNoise ships them.

**Wrapper:**

- **16 → 9.6 kHz and back:** polyphase 3/5 and 5/3, with one 238-tap Kaiser (beta 6)
  low-pass at 48 kHz, cut-off 4.2 kHz. Bypass (gains 1) gives the input back at 72 dB.
- **Level (CW):** the model is not gain-invariant. A slow normaliser (power time
  constant 1 s, gain time constant 50 ms) brings the audio to -46 dBFS RMS before it,
  and undoes the same per-sample gain after it.
- **NR level** sets a floor under the network's gain by mixing in the dry audio, which
  is delayed to match: out = (1 − w + w·g)·X.
  - Levels 1–9 are spaced in dB: level t gives a floor of −(3 + (t − 1) · 27 / 8) dB.
    That is −3 dB at level 1, −16.5 dB at level 5 and −30 dB at level 9.
  - Level 10 is the network alone.
  - `ap_hn_wet_for_level()` does this.
- **Stereo WFM:** runs on the mid; the output is mono (as with the CW NR).

**Scores.** Validation: 256 simulated SSB examples, held out from training. SI-SDR
gain through the whole firmware audio path (`tools/nr_train/fw_eval.py`, input
8.09 dB):

| NR | SI-SDR gain |
|---|---|
| Neural (Cooee NR), level 10 / 5 | +6.85 / +6.41 dB |
| Neural (HamNoise voice, before), level 10 / 5 | +2.08 / +2.17 dB |
| Spectral, level 5 | +1.62 dB |
| HamNoise v3 in the browser (2.3 M weights, for comparison) | +8.19 dB |

The C engine matches PyTorch on the same set: 15.51 dB for both, with the output
differing by a median of −53 dB. `test_cnr` checks the engine against a golden vector
from the export, and checks that sliced runs equal whole hops.

Host test (`test_audio_proc`, synthetic signals, waveform SNR against the clean signal):

| Signal (noise 3 kHz wide) | in | out |
|---|---|---|
| keyed CW 700 Hz, CW model | -5 / 0 / +5 dB | +7.3 / +12.5 / +15.8 dB |
| speech-like, voice network | 0 / 5 / 10 dB | 4.3 / 8.4 / 11.9 dB; noise between syllables -19 to -27 dB |
| speech-like, spectral NR (Threshold 5), same measure | 0 / 5 / 10 dB | 0.5 / 4.8 / 9.9 dB |

`make HN=0` leaves out both networks (543 KB instead of 731 KB). `NN=1` does that by
default, to stay under 1 MB.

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
| NR Neural, voice (Cooee NR; `nrbench` on the radio: 1.28 M cycles per 10 ms hop) | ~8000 cycles | 26.7 % |
| NR Neural, CW (HamNoise; `make -C host hn_m7`: Unicorn instruction count, 26 M/s) | ~1630 instructions | ~5.4 % at 1 IPC |
| AGC | ~25 cycles | 0.1 % |
| EQ (up to 5 sections) | ~40 cycles | 0.15 % |
| Squelch detectors + gate | ~30 cycles | 0.1 % |

Worst case (NB + CW NR + AGC + EQ + squelch) about 3 % on top of today's ~23 %.
Neural NR instead of spectral:

- **CW (HamNoise):** about 5 % more. It works in bursts: one 240-sample block per model
  hop, at most 0.39 M instructions in one I/Q interrupt (6.4 ms apart). The M7 output
  matches the host build's to 5e-6 (`hn_m7`, the bench output line).
- **Voice (Cooee NR):** 26.7 % more. On the radio the bench's DSP load goes from about
  29 % to 55.8 % with no underruns. The largest slice is 0.42 ms, in a 2.56 ms SAI
  block.

RAM: `audio_proc_t` is 66.5 KB (host build), in AXI SRAM on the radio:

- the spectral/LMS NR's buffers and two FFT states;
- 46.9 KB for the neural NR (`ap_hn_t`): the HamNoise stream (16 KB), the Cooee NR
  state (`ap_cnr_t`, 20.3 KB) and the resampler banks and buffers.

Cooee NR also has about 30 KB of scratch in AXI SRAM, and its tanh table and packed
activations in DTCM.
`nb_t` is 368 B. There is no heap, and the stack is small.
