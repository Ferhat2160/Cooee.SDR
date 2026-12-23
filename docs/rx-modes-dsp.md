# Receive modes in the portable DSP (dsp/rx_chain, dsp/rds)

Status: host-tested only (`host/test_rx_modes`, synthetic IQ). Nothing here is
traced to the stock firmware's code: these are our own implementations of the
modes the manual lists (AM, SSB, NFM, WFM + stereo + RDS, SAM, variable filter,
notch). Bench checks are still to do.

## Signal paths (160 kHz complex IQ in, 16 kHz audio out)

| Mode | Path | Filter edges (-6 dB) |
|------|------|----------------------|
| USB / LSB / CW | /5 /2 -> 16 kHz, complex band-pass (Kaiser, <= 255 taps), Re{} | bw_lo..bw_hi (LSB mirrored) |
| AM | 16 kHz, complex low-pass, envelope, DC tracker | +-bw_hi; audio high-pass at bw_lo |
| SAM | 16 kHz, carrier PLL (2nd order, wn 25 Hz, 2-pole 200 Hz carrier filter, slow level normalisation = flywheel in carrier fades), Re{} after band-pass | SAM: +-bw_hi (+ high-pass at bw_lo); SAMU/SAML: bw_lo..bw_hi one side, gain x2 (the app holds bw_lo at >= 100 Hz there; MODE > SAM tapped again steps SAM / SAM-U / SAM-L, `sam_sb`) |
| NFM | /5 -> 32 kHz, channel low-pass, discriminator at 32 kHz, /2, 750 us de-emphasis, high-pass bw_lo, 3 kHz low-pass | channel +-bw_hi (2.5..8 kHz, default 6) |
| WFM | discriminator at 160 kHz -> MPX; 19 kHz pilot PLL; L-R x 2sin(2 theta); WFM1 /5, WFM2 /2; matrix; 50/75 us de-emphasis | audio 0..7 kHz (fixed) |

Why NFM runs at 32 kHz: +-5 kHz deviation plus 3 kHz audio needs about +-8 kHz
(Carson). The 16 kHz path is flat only to +-5 kHz and folds from 11 kHz.

WFM: the station fills the 160 kHz window, so tune it with shift 0. The 16 kHz
audio path limits audio to about 7 kHz (WFM2 passes 0..7 kHz, stops from 9 kHz,
which also removes the 19 kHz pilot after the first /5). The L-R gain is raised
by 1/sinc(38/160) = 1.097: the phase-difference discriminator integrates the
frequency over one sample. Separation in the tests is about 50 dB.
The DC/LO-leakage spike sits on the carrier in WFM; it is not removed (a DC
blocker would remove the carrier too). Unverified on the bench.

RDS: MPX x 57 kHz (exact 160-sample table) -> /10 -> 16 kHz complex ->
biphase correlator, early-late timing, half-bit slip detector, decision-directed
carrier loop per bit -> differential decoding -> syndrome check of the offset
words A/B/C/C'/D (no error correction yet) -> PI, PTY, PS (0A/0B), RT (2A/2B).
With 4 % injection it decoded PS and RT down to about 20 dB carrier-to-noise in
the 160 kHz window and failed at about 14 dB (2 % injection: about 26 dB);
error correction would extend that.

## API for the integrator

- Mode/bandwidth: `rx_design_mode()` outside the ISR, `rx_apply_mode()` in a short
  critical section (same mode: no gap; mode change: the demod state restarts).
  `rx_set_mode()` + `rx_copy_mode()` still work (staging needs a whole rx_t then).
- Stereo: `rx_process_stereo()`; `rx_stereo_pilot()` drives "WFM-ST" whatever
  the "WFM stereo" setting (`rx_set_stereo()`), as the manual says.
- RDS: `rx_rds()` -> `rds_ps()`, `rds_rt()`, `rds_pi()`, `->pty`, `->seq` (changes
  when anything shown changes).
- SAM: `rx_sam_locked()`, `rx_sam_offset_hz()`.
- Notch: `rx_set_notch(on, f, width)` (biquad, double-buffered, ISR-safe),
  `rx_set_autonotch(on)` (64-tap leaky NLMS, 24-sample delay). Not applied in WFM.
- S-meter: `rx_take_level_db()`; NFM/WFM measure before the discriminator.

## Cost (per 160 kHz input sample, multiply-adds, approximate)

| Mode | MAC / sample | host ns / sample |
|------|-------------:|-----------------:|
| USB/LSB/CW (255 taps) | ~87 | 20.6 |
| AM (139 complex taps) | ~92 | 17.2 |
| SAM / SAMU,SAML | ~68 / ~91 | 19.1 / 23.1 |
| NFM | ~75 | 31.5 |
| WFM stereo + RDS | ~115 | 35.2 |
| + auto notch | +19 | +3 |

`sizeof(rx_t)` = 13780 bytes (rds_t 2580).
