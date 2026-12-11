# Roadmap to full stock parity + new decoders

Legend: ✅ done & verified on host/emulator · 🔶 written, needs bench · ⬜ to do

## M1 — foundation (done)
- ✅ Stock facts recovered: Fs 160 kHz, SAI/DMA, clocks, codec init, MSI001 tuning,
  band lines, LF preselector, attenuator (`docs/stock-1.10d-verified-findings.md`)
- ✅ Drivers bit-exact to stock (host golden tests): msi001, frontend; codec sequence
  checked in the boot emulation
- ✅ Clock/SAI/DMA/MPU HAL; firmware boots to the main loop in Unicorn with stock
  register values (`make smoke`)
- ✅ RX chain 160 kHz IQ → 16 kHz, USB/LSB/CW/AM demod; sideband rejection tested
- ✅ FT8 / FT4 decoding end-to-end from simulated stock-format IQ
  (FT8 100 % to −17 dB, ~50 % at −18/−19 dB; FT4 100 % to −13 dB), DT ±0.04 s, SNR ±1 dB
- ✅ FT8-DT time sync: 1.35 s error → ±25 ms in 4 slots, clock never runs backwards
- 🔶 Bench build: tunes 14.074 USB, speaker audio, FT8 log over RTT

## M2 — bench bring-up (owner + assistant) → `docs/BENCH-BRINGUP.md`
- ✅ Flash backup over USB DFU (owner's radio, read twice, identical); restore not yet tested
- ✅ DFU entry as stock (volume-encoder button / PA1 at power-on → ROM bootloader), plus a
  `dfu` console command (`make dfu`); emulated boot checks all three paths
- ✅ USB serial log + console (TinyUSB CDC ACM on USB2_OTG_FS, stock pin/clock set-up);
  log buffered until a terminal opens the port
- 🔶 First flash over DFU, USB port enumerates, DFU entry from the open firmware
- 🔶 First boot, Fs on PE4, IQ level, SSB audio, FT8

## M3 — display & input
- ✅ ILI9488 driver: stock init sequence (golden test + emulated boot), SPI3 mode 3 @60 MHz,
  18 bpp, DMA1 S2 strips; frame-buffer-less gfx with anti-aliased DejaVu fonts
- ✅ Touch: FocalTech FT6236/FT6336U @0x38 identified from stock; init, rotation mapping,
  jitter filter as stock (host tests); I2C3 with timeouts (boots fine with no touch chip)
- ✅ Backlight TIM4 CH3 62.5 kHz as stock
- ✅ Bench screen: frequency, mode, UTC + sync colour, 160 kHz spectrum + waterfall, FT8 lines
- 🔶 All of the above on the real panel (colour order, orientation, touch axes)
- ✅ Encoders: stock quadrature table + EXTI setup (host test, emulated boot); tuning
  with acceleration, volume; debounced button with short/long press
- ✅ Stock tap grammar: S-meter tap clears decodes, spectrum tap cycles zoom 1×/2×/4×
- ✅ Spectrum 2048-pt FFT (78 Hz/bin), zoom verified; S-meter bar (relative dBFS)
- 🔶 Encoder detent size and direction, power-button polarity (bench)
- ⬜ S-meter calibration to dBm/S-units; stock VISUAL settings (FFT ave/scale/colour, WTF speed/gain)
- ⬜ Power button: settings save + power-off via PC6 (stock saves FRAM settings on PC13)

## M4 — receiver feature parity (feature-parity doc §D)
- 🔶 NFM, WFM (mono → stereo → RDS), SAM, variable filters, notch: portable DSP done and
  host-tested (`dsp/rx_chain`, `dsp/rds`, `host/test_rx_modes`, notes in `docs/rx-modes-dsp.md`);
  UI, stereo audio out and bench checks pending
- ⬜ AGC modes (OFF/FAST/MIDDLE/SLOW/LONG), NB, adaptive NR, squelch + adaptive SQL, EQ
- ⬜ S-meter calibration (stock per-band offsets −24/−24/−24/−7/−4.5 dB, stock 0x08008668)
- ⬜ MSI001 gain menu (LNA/MIX GR, RF gain), preamp, ATT 0–30 dB, antenna select, F-correct
- ⬜ Match stock's LO-offset strategy (tune struct +0x30) so the DC spike stays off-signal

## M5 — decoders
- ⬜ CW (match stock behaviour), RTTY (45.45/50 Bd, shift setting)
- ⬜ WSPR (2-min slots; port of the wsprd Fano decoder, memory-bounded)
- ⬜ FT8 sensitivity: a-priori decoding and signal subtraction (close the 2–3 dB gap to WSJT-X)
- ⬜ Decoder UI per feature-parity §E (Decoder-button cycle, MIN SNR, S-meter tap clears)

## M6 — USB, storage, system
- ⬜ USB composite: CAT (Kenwood TS-480), IQ stream, audio (stock also has RNDIS/ECM)
- ⬜ FRAM (SPI2) settings + BAND memories; battery monitor (PA0); RTC + VBAT clock
- ⬜ Power off via PC6, sleep/LCD timers (DFU entry done in M2)

## M7 — UI parity
- ⬜ Six menus (HARD/CLOCK/VISUAL/AUDIO/BAND/MODE) and every indicator, stock grammar
