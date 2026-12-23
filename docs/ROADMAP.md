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
- ✅ Bench build: tunes 14.074 USB, speaker audio, FT8 log (bench 2026-12-11)

## M2 — bench bring-up (owner + assistant) → `docs/BENCH-BRINGUP.md`
- ✅ Flash backup over USB DFU (owner's radio, read twice, identical); restore not yet tested
- ✅ DFU entry as stock (volume-encoder button / PA1 at power-on → ROM bootloader), plus a
  `dfu` console command (`make dfu`); emulated boot checks all three paths
- ✅ USB serial log + console (TinyUSB CDC ACM on USB2_OTG_FS, stock pin/clock set-up);
  log buffered until a terminal opens the port
- ✅ First flash over DFU, USB port enumerates, DFU entry from the open firmware (`make dfu`, used for every flash since)
- ✅ First boot, I/Q level, SSB audio, FT8 decodes on 40 m and 20 m

## M3 — display & input
- ✅ ILI9488 driver: stock init sequence (golden test + emulated boot), SPI3 mode 3 @60 MHz,
  18 bpp, DMA1 S2 strips; frame-buffer-less gfx with anti-aliased DejaVu fonts
- ✅ Touch: FocalTech FT6236/FT6336U @0x38 identified from stock; init, rotation mapping,
  jitter filter as stock; bench: coordinates correct
- ✅ Backlight TIM4 CH3 62.5 kHz as stock; MENU > Display brightness min/max, dim/sleep timers
- ✅ Encoders + knob buttons (ADC ladder on PA1, bench-verified), encoder reverse from settings
- ✅ Power button: short = display off/on, hold = save settings + power off as stock: MCU Standby,
  woken by the button (bench 2026-12-14; releasing PC6 alone left the CPU running on the battery)
- 🔶 S-meter in dBm: gain-compensated passband level with a bench offset; **not calibrated
  against a generator** (stock's band-dependent LNA GR correction −24/−7/−4.5 dB is applied)

## M4 — receiver feature parity
- ✅ NFM, WFM mono/stereo + RDS (PS on the info strip), SAM/SAM-U/SAM-L, variable filters
  (FILTER screen + knobs), manual notch: host-tested (`host/test_rx_modes`), in the firmware;
  🔶 bench: WFM/NFM need an FM antenna (WFM stereo now reaches the speaker/headphones: L/R slot order unverified)
- ✅ AGC OFF/FAST/MEDIUM/SLOW/LONG, NB (IQ blanker), NR (spectral / CW LMS), squelch +
  adaptive SQL, EQ presets (WFM): host-tested (`host/test_audio_proc`), in the firmware.
  Value ranges and time constants are ours (stock's not recovered)
- ✅ Neural NR (2026-12-23): Cooee NR, our own voice network (`tools/nr_train`: 57 k
  parameters, trained on LibriSpeech and noise recorded on the radio, with HamNoise v3 as
  a teacher), +6.85 dB SI-SDR against +2.1 for HamNoise voice; 26.7 % of the CPU in
  slices over the audio interrupts; HamNoise for CW
- ✅ Back-ports from GALENA SDR (Selenium2106's fork, 2026-12-23): FT8 time sync steers on
  slots with 1-2 decodes (half the correction, locks after 2 agreeing slots), `__WFI()`
  idle sleep in the main loop (DSP load 29.5 → 27.7 %), RDS one-bit repair of C/D blocks
  with text confirmed twice, waterfall from the averaged level smoothed 1-2-1
- ✅ More from GALENA SDR (2026-12-23): DSP > Tone > Auto notch (NLMS, Light 1.7 % /
  Strong 6.2 % DSP load, 28-34 dB off a tone), MENU > Touch > Touch filter (40/60/80 ms),
  RDS clock time (4A) sets an unset clock, or only the date when the RTC has none
  (bench: Triple M 105.1 Melbourne). FT8: a slot with one decode corrects only beyond
  300 ms. Map paths to the QTH are white
- ✅ SAM-U / SAM-L (2026-12-23): MODE > SAM tapped again steps the sideband; the PLL lock is
  logged (`sam:`); bench: 774 kHz locked in all three
- ✅ Noise blanker fill at the dial (2026-12-23): configs 3-6 interpolate with the dial's 12 kHz
  offset turned out (strong carrier: 0.3 → 37.6 dB with config 4), cubic configs 5-6 from GALENA
  SDR; DSP > AGC > Manual gain -60..+60 dB (was a fixed +20)
- ✅ FT8/FT4 heap (2026-12-23): the NR voice network and the 208-row waterfall had left
  264 KB of heap, short of FT8's 328 KB, so FT8/FT4 did not start (c44ed0e to ab0eb7c).
  The neural NR state is now on the heap only while NR N is on, and CPU-only scratch is in
  ITCM: heap 361 KB
- ✅ USB audio rings on the heap only while USB audio is on (DL8LDN): heap 377 KB, FT8
  starts with 32 KB to spare (2026-12-24)
- ✅ USB audio fill control (DL8LDN): no more short packets before each SAI block (were
  15-17/s I/Q, 59-71/s audio); 0 under / 0 over on the bench (2026-12-24)
- ✅ MENU > Radio / System: LNA/MIX GR, RF gain, preamp, ATT, antenna, F-correct, encoder reverse, Vbat
- ✅ Overload protection (ours): IF gain backs off while the codec clips (bench: local AM)
- 🔶 ATT/preselector: protocol as stock; needs the optional HF board, not fitted on the owner's radio (untested). SW antenna (50 Ω / Hi-Z relay) not implemented: pins not found yet
- ✅ Stock's LO offset (tune struct +0x30) investigated: 0 at boot, no writer found, so stock
  tunes LO = dial. We keep a fixed 12 kHz shift (0 for WFM) to stay off the DC spike

## M5 — decoders
- ✅ FT8/FT4 on air (bench: 40 m and 20 m); RTC + DT time sync
- ✅ CW (auto speed, optional auto pitch), RTTY (45.45/50/75 Bd, all shifts, reverse; Auto finds tones,
  shift, baud, polarity and stop bits):
  host-tested; 🔶 on air
- ✅ WSPR-2 (wsprd port, 100 % to −29 dB on the host, 143 KB static RAM); decodes on air
- ✅ Balloon tracking: SONDE (Vaisala RS41, InterMet iMet-4 and Meteolabor SRS-C50 weather balloons, own 32 kHz I/Q tap) and HORUS (Horus Binary v1/v2 + UKHAS RTTY, horusdemodlib port), range/bearing/elevation from `qth`; 🔶 on air
- ✅ APRS (AFSK 1200, Mic-E/compressed/objects/messages), AIS (both channels, NMEA out) and
  SSTV (Robot/Martin/Scottie/PD, picture view): decode on air
- ✅ M17 phase 1 (receive): LSF callsigns/type/CAN, late join from the LICH, META text,
  SMS packets; host-tested (spec transmitter, AWGN, +-1 kHz, +-100 ppm). Phase 2:
  Codec 2 voice. Not yet heard on air
- ✅ ISM 433.92 MHz OOK (DL8LDN, issue #16): Nexus, Prologue, Acurite 609, Oregon v2.1, WH2,
  EV1527, and an analysis of unknown pulse trains; ±10 kHz from the 32 kHz I/Q, ±20 (default)
  or ±40 kHz from the 160 kHz I/Q. Nexus decodes on air (2026-12-24), the others host-tested
- ✅ POCSAG (512/1200/2400), WEFAX (120/576, picture view, BoM VMC/VMW in BAND memory page 4),
  Meshtastic LongFast receive (LoRa through the ~145 kHz I/Q band, ~2.5 dB penalty in
  simulation): decode on air (2026-12-16)
- ✅ NAVTEX (SITOR-B): host-tested, in the firmware; 🔶 on air
- ✅ FT8/FT4 sensitivity: fine demodulation from stored baseband, a-priori (CQ, MYCALL via
  console `mycall`), signal subtraction, 2 passes. Host: 50 % point FT8 −18 → −20 dB, FT4
  −13 → −16 dB; crowded band +30 % (FT8) / +80 % (FT4); 0 false decodes in 2000 noise slots.
  🔶 decode time on the radio (estimate 1.1–2.0 s per crowded FT8 slot; 1.5 s budget set)
- ✅ Decoder UI: DECODE screen (one button per decoder, SONDE > for the types and HORUS), Min SNR, tap clears

## M6 — USB, storage, system
- ✅ USB: console + TS-480 CAT (replies as stock) + UAC1 audio (16 kHz audio, 160 kHz I/Q;
  MENU > System or one-shot `usbaudio`), bench: both streams record cleanly. Stock's audio-OUT
  stream and RNDIS/ECM are not offered
- 🔶 Screen mirror: third CDC port + `web/index.html` (Web Serial) shows the screen on a PC
  and sends touch, knob turns and knob presses back. RLE RGB565 of every strip drawn, the
  waterfall scrolled on the PC (one new row per update, ~5 kB per spectrum update), whole
  screen resent for the PC only on connect or after a loss. `host/test_mirror` +
  `web/test_proto.js` check the decoded copy equals the panel. Bench 2026-12-14: port
  enumerates as if04, a 6 s capture decodes to the full screen (1119 frames, 0 errors);
  touch/knob input from the browser not yet tried
- ✅ Screen page audio: Listen plays the UAC1 audio input (voice processing off; from a file
  page, the default input), Mute radio speaker ('M' frame, PE1 off while the page is
  connected). Bench 2026-12-14: audio heard, mute on/off/close-unmutes in the log
- ✅ FRAM settings + 64 BAND memories (4 pages of 16; older records load unchanged) (bench: save/load across reboot)
- ✅ RTC on LSE (bench: keeps time across reboots); battery % (divider 1:2, confirmed by the schematic)
- ✅ Crash/hang recovery: fault capture to backup registers, IWDG ~8 s, reset cause in the log

## M7 — UI
- ✅ Own layout (2026-12-22, replaces the stock-style screens): navigation rail (BAND,
  MODE, FILTER, DSP, DECODE, MENU), knob rail, header with frequency, S-meter + SNR and
  chips; BAND with amateur/broadcast tabs and 64 memories, MODE with the tuning step,
  FILTER passband screen, two-pane DSP and MENU lists, decoder screen, keypad, clock,
  locator, HW status, credits (`host/test_ui` renders every screen to `host/ui_*.ppm`)
- ✅ Spot map views: world map with zoom, azimuth map with spot selection; on the radio
- ✅ Neural decoders out of the default build (`make NN=1` adds them); image 535 KB
- ✅ Tuning steps 12.5 kHz and 25 kHz (two rows on MODE); spectrum trace as a green
  line; Panorama share works over its whole range (waterfall history 208 rows)
