# CW and RTTY text decoders (decoders/cw_rx, decoders/rtty_rx)

Portable C, no allocation, host-tested (`host/test_cw_rx`, `host/test_rtty_rx`,
both run by `make test`). Both read the demodulated 16 kHz mono audio that
`dsp/rx_chain` produces (the same tap the FT8 engine uses) and emit text through a
callback, one character (or CW prosign such as `<AR>`) per call. The decoder state is a
caller-owned struct: `cw_rx_t` is about 2 KB and `rtty_rx_t` about 7.4 KB. Neither is
wired into `app/` yet.

## UI mapping
- The Decoder button cycles OFF, CW, RTTY and the other decoders. Call
  `cw_rx_init()` / `rtty_rx_init()` when the decoder is selected, then call
  `*_push()` with each audio block.
- **Min SNR** (ENC_VOL) maps to `cw_rx_set_min_snr()` / `rtty_rx_set_min_snr()`.
  The value is a detector SNR in dB. No text is emitted below it.
- The **decoder activity indicator** comes from `*_get_status()`. For CW, use
  `key` (true while the tone is present and the gate is open). For RTTY, use
  `mark` && `gate_open`. `snr_db` gives a level bar if one is wanted.
- **RTTY setup**: `baud` (45.45, 50 or 75), `shift_hz` (85, 170, 425, 450 or 850),
  `center_hz` and `reverse`. The default tones are mark 2125 Hz and space 2295 Hz.
  This is LSB orientation. On USB, set `reverse` or `auto_reverse`.
  `status.reverse_hint` shows when the signal looks inverted.

## Auto (decoders/rtty_auto)
`rtty_auto_t` (about 36 KB) wraps `rtty_rx` and sets it up from the signal; baud
and shift can each be fixed or auto, polarity fixed or auto. See `rtty_auto.h`.
- **Tones**: a 1024-point FFT at 8 kHz (7.8 Hz bins) every 64 ms, averaged over about
  1 s. The strongest pair of peaks within 9 dB of each other, 70-1000 Hz apart and
  5 dB over the median floor. The shift snaps to the nearest of 85/170/200/340/425/
  450/850 within 12 %.
- **Baud**: the two tones filtered about 1/shift long; transitions with hysteresis
  give intervals D. Each rate 34-100 Bd (bit T) scores mean cos(2 pi D/T) + mean
  cos(4 pi D/T) over 0.5T < D < 8.5T and needs 10 % of its intervals within 30 % of
  one bit (this rejects double and half rates). Snaps to 45.45/50/75/100 within 3 %.
- **Lock**: a result must repeat 0.5 s later, and a different one twice, to change
  the lock (measured shifts are compared, so a value between two standards cannot
  flap). Polarity: `rtty_rx`'s auto-reverse; stop bits: `rtty_rx`'s count of
  back-to-back character spacing (7, 7.5 or 8 bits), `status.stop_bits`.
- **Host test** `host/test_rtty_auto`: 24 checks. Locks in 3.6-7.7 s, CER under 2 %
  at 6-15 dB, about 5 % at 3 dB.

## Min SNR calibration (host measurements; the stock scale is UNVERIFIED)
Stock calls Min SNR the "trigger threshold". The manual (section 6.26) does not
give its range or units, and the stock code has not been recovered.

| decoder | noise only | signal | default |
|---|---|---|---|
| CW | 4 to 10 dB (max about 13 in 10 min) | 10 dB in 500 Hz: about 19 dB at 50 WPM, about 24 dB at 12 WPM | 14 dB |
| RTTY | 3 to 8 dB (max about 10 in 10 min) | 5 dB in 300 Hz: about 13 dB; 10 dB: about 18 dB | 10 dB |

## Measured on the host (synthetic signals, fixed seeds)
- **CW** (±10 % timing jitter, 5 ms raised-cosine edges):
  - Copy is error-free at 10 dB SNR in 500 Hz at 5, 12, 20, 30, 40 and 50 WPM
    (three seeds each).
  - Copy is also error-free at 6 dB.
  - Auto-pitch finds tones at 523 and 850 Hz to within 1 Hz.
  - When the speed changes 12 → 30 → 12 WPM, the decoder makes 5 character
    errors in 62 characters while it adapts (two or three characters after each change).
  - 60 s of noise alone emits no characters at the default Min SNR.
- **RTTY**:
  - At 5 dB SNR in 300 Hz, CER is 0.4 to 0.7 % at 45.45 Bd and 0.9 to 1.1 % at
    50 Bd (target: < 2 %).
  - At 75 Bd, CER is 1.0 % at 7 dB and 0.1 % at 10 dB.
  - Every shift, 1, 1.5 and 2 stop bits, and a +10 Hz mistune at 8 dB copy cleanly.
  - A reversed signal gets `reverse_hint`. With `auto_reverse`, the decoder flips
    after a few characters.

## CPU (estimate for the Cortex-M7 at 480 MHz)
On the host, CW takes about 2 ns per sample (about 7 with auto-pitch) and RTTY
about 4. On the M7, the estimate is about 12 cycles per sample for CW, about
200 with auto-pitch (a 46-bin Goertzel bank), and about 25 for RTTY plus a small
search for each character. That is below 1 % of the CPU (about 0.7 % for CW
with auto-pitch).

## Open points
- The stock CW pitch, speed range and Min SNR units are not recovered. Compare on
  the bench against the stock decoder with the same signal.
- RTTY has no AFC: `decoders/rtty_auto` (below) finds the tones once and re-locks
  when they move by more than 8 Hz (or 8 % of the shift). Mistuning is tested only to
  +10 Hz (the bit-long matched filter loses about 1 dB there).
- CW auto-pitch locks to the strongest steady tone in 300 to 1200 Hz. A carrier
  in the passband will capture it.
