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
- 🔶 Flash backup + restore test, first boot, Fs on PE4, IQ level, SSB audio, FT8

## M3 — display & input
- ⬜ ILI9488 on SPI3 (18-bit colour over SPI), DMA, partial updates
- ⬜ Capacitive touch on I2C3 (identify the controller from stock I2C3 code @0x08020334)
- ⬜ Encoders (PC0–3, EXTI), button, long-press grammar
- ⬜ Spectrum + waterfall (160 kHz span, 1×/2×/4× zoom), S-meter/SNR

## M4 — receiver feature parity (feature-parity doc §D)
- ⬜ NFM, WFM (mono → stereo → RDS), SAM, variable filters, notch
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
- ⬜ DFU entry, power hold (PC6), sleep/LCD timers

## M7 — UI parity
- ⬜ Six menus (HARD/CLOCK/VISUAL/AUDIO/BAND/MODE) and every indicator, stock grammar
