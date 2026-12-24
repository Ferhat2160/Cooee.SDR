# Bench bring-up (milestone 1 build)

You need: a USB cable (`dfu-util` 0.9 or newer), a phone with an accurate clock, and
an HF antenna or a signal generator at 14.074 MHz. An ST-Link on **J2 (SWD)** with
OpenOCD 0.12+ is optional (debugging, RTT); USB alone is enough to flash and to read
the log.

## 0. Back up the stock flash first (do not skip)

### Over USB (DFU)
Enter DFU as the stock manual says: switch off, hold the **volume-encoder button**,
connect USB, press the power button, release the knob. `dfu-util -l` then shows
`0483:df11` with `@Internal Flash /0x08000000/16*128Kg`. Read the whole 2 MB, twice,
and compare:

```bash
dfu-util -a 0 -s 0x08000000:2097152 -U stock_full_2MB.bin
dfu-util -a 0 -s 0x08000000:2097152 -U check.bin && cmp stock_full_2MB.bin check.bin
```

Keep the file **outside the repository** (it is vendor firmware and may hold
per-device data). To leave DFU without writing anything:
`dfu-util -a 0 -s 0x08000000:1024:leave -U /tmp/leave.bin` (a "get_status" error at
the end is normal; the radio restarts after ~15 s). The power button alone does
not leave DFU.

To restore: `dfu-util -a 0 -s 0x08000000:leave -D stock_full_2MB.bin`.

If the open firmware ever fails to start far enough to see the button, DFU is
still reachable by fitting **JP1 and JP3** (BOOT0) with the power off.

### With an ST-Link
The vendor's 1.10d recovery `.hex` (not included in this repository) contains a RAM segment (0x30023de0) that
programmers may reject, and a per-device record at 0x080E0000. Your own readout
of the flash is the real backup:

```bash
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "init; reset halt; flash read_bank 0 stock_bank0.bin; flash read_bank 1 stock_bank1.bin; exit"
```

If the read fails with a protection error, the chip has read-out protection.
Stop there and report it: removing the protection erases the chip, so the .hex
would become the only fallback (its RAM segment must be stripped first).

Test restoring once **before** flashing anything new:

```bash
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "program stock_bank0.bin 0x08000000 verify; program stock_bank1.bin 0x08100000 verify; reset; exit"
```

## 1. Flash and watch the log

### Over USB
With the radio in DFU (knob held at power-on; later just `make dfu`):
```bash
make flash-dfu
```
The radio restarts into the open firmware and shows up as `1209:0001`
"Cooee SDR" with one serial port. Open it with any terminal,
for example:
```bash
picocom /dev/serial/by-id/usb-Cooee_SDR_*-if00
```
Everything logged since power-on is kept (8 KB) until a terminal opens the port,
so the boot lines are not lost. If text had to be dropped you see
`[log: N bytes dropped]`. Type `help` for the commands: `ver` (build), `dfu`
(restart into the bootloader, which is what `make dfu` sends).

Expected extra line: `USB serial: started (...)`. If the port never appears but
the screen works, report it; DFU still works with the knob.

### With an ST-Link
```bash
make flash-swd
```
In a second terminal:
```bash
make rtt
```
In a third:
```bash
nc localhost 9090
```

Expected first lines (on USB and RTT alike):
```
Cooee SDR <git rev> - CPU 480 MHz, SAI Fs 160000 Hz
USB serial: started (log/console on the 'Cooee SDR' port)
tune dial 14074000 Hz, LO 14062000 (realised 14061999), shift 12001 Hz
stat: SAI blocks 390 (expect 390), DSP load ~5%, IQ peak -xx dBFS, ...
```

## 2. What each observation means
| Observation | Meaning / next step |
|---|---|
| `SAI blocks 0` | SAI/DMA not running. Scope PE4 (FS, expect 160 kHz) and PE2 (MCLK, 40.96 MHz). If PE2 is flat, rebuild with `make EXTRA_DEFS=-DSAI_FORCE_MCKEN`. |
| `SAI blocks` ≈ 390 per 5 s | Sample rate is 160 kHz, as recovered from stock. |
| IQ peak around −90 dBFS or `-inf` | Codec ADC not delivering. Scope the codec bus on PB3/PB5/PB6. |
| IQ peak −40 … −10 dBFS with antenna | Front end, tuner and codec are working. |
| Hiss but no signals | Check tuning/band lines; ask for a broadcast-AM test build. |
| SSB voices sound garbled/inverted | Sideband orientation: set `s_rx.q_invert = 1` in `app/main.c`. |
| `audio underruns` rising | Report it (audio FIFO sizing). |

## 3. Display and touch
About 1.3 s after power-up (stock's reset timing) the screen should show a large
frequency `14.074.000`, `USB` in amber, a white UTC clock, a moving spectrum with a red dial marker, a waterfall, and an
empty text area at the bottom.

| Observation | Meaning / next step |
|---|---|
| Backlight on, screen white or black | Panel init not accepted. Check RTT for a hang; scope PC10/PC12 for the 60 MHz SPI clock. |
| Picture OK but red and blue swapped | Rebuild with `make EXTRA_DEFS=-DLCD_SWAP_RB`. |
| Picture mirrored or upside down | Report it (MADCTL is stock's 0x28; mounting may differ). |
| RTT says `touch controller: NOT FOUND` | Report the line; stock accepts only chip IDs 0x36/0x64. |
| `touch x,y` shows wrong axes | Report touches at the top-left and bottom-right corners. |

Tap the decoder text area to enlarge it (the waterfall keeps the top 20 %, the text gets 12
lines); tap it again for the normal layout. Hold it 0.8 s to clear it.

## 4. Controls (new UI, 2026-12-22)
Screen layout: navigation rail on the left (BAND / MODE / FILTER / DSP / DECODE / MENU),
knob rail on the right (UTC, battery, what each knob and its push do on the current
screen, the noise-reduction box, saved dot), and between them the frequency, S-meter with SNR, chips
(mode, filter, AGC, then only what is on: NB SQL NOTCH PRE HI-Z ATT), info line
(zoom and span, decoder, STEREO/RDS, SCOPE / MAP / AZIMUTH with FT8/FT4/WSPR),
spectrum, frequency scale, waterfall and the decoder lines (when a decoder is on).

| Control | Action |
|---|---|
| Tuning knob | Tune by the step; fast turns ×10. On a screen: as the knob rail says (MENU/DSP: the row; BAND: tabs and memory pages; FILTER: low edge) |
| Volume knob | Volume. On a screen: as the knob rail says (MENU/DSP: the selected row's value; FILTER: high edge; DECODE: steps the decoders) |
| Tuning-knob button short / long | Next tuning step (10, 100, 1k, 5k, 9k, 10k, 12.5k, 25k, 100k Hz) / AM → USB → LSB |
| Volume-knob button short / long | Output SPK → HP → BOTH / save settings now |
| Both knob buttons held | Reset all settings to defaults (manual §6.1) |
| Any knob button on a screen | Back to the main screen |
| Rail button tap | Open that screen; tap again for the main screen |
| DSP held 0.8 s | Noise reduction on/off |
| MENU held 0.8 s | Inverted colours on/off |
| Chip tap | Mode → MODE, filter → FILTER, AGC → next AGC mode; any other chip switches it off |
| S-meter tap | MENU > Radio |
| Frequency tap | Keypad: digits, ".", then MHz or kHz |
| NR box tap (rail, bottom right) | NR OFF → NR (spectral) → NR N (neural) → NR OFF; NR has no chip under the frequency since this box (2026-12-23). In a build without the neural NR: NR OFF ↔ NR |
| MENU > System > Audio output | Headphones / Speaker / Both (the volume-knob button steps it too) |
| Spectrum / waterfall tap | Tune to that spot, rounded to the nearest kHz |
| Spectrum / waterfall hold 2 s | Zoom 1× / 2× / 4× |
| Battery tap | Its voltage for 2 s |
| Decoder text tap | Enlarge it: waterfall on the top 20 % (no spectrum, no scale), 12 lines of text; a tap on the text puts the normal layout back (2026-12-24) |
| Decoder text hold 0.8 s | Clear it |
| AUDIO / RF (info strip, right) | The scope shows the receiver's audio (0-3 kHz, as FT8/FT4/WSPR) or the RF; names the view a tap shows. Choosing a decoder goes back to its own (audio for FT8/FT4/WSPR, RF for the rest). With RTTY, the audio view has dashed guides on the mark (orange, M) and space (blue, S) tones the decoder uses: fixed settings show them at once, Auto once it has locked |
| FILTER | Passband on an axis (low edge teal, high amber); knobs move the edges 50 Hz a detent (500 in WFM), a tap on the axis moves the nearer edge, presets per mode |
| MENU > System > Set clock | Set UTC by hand: arrows above/below hours, minutes, seconds (or the volume knob on the selected field, the tuning knob moves between fields), Set / Back |
| MENU > Decoders > My locator | Set the home Maidenhead locator (as `qth`): arrows above/below six characters, A-R A-R 0-9 0-9 a-x a-x, each wrapping (or the volume knob on the selected field); the subsquare's centre shows below. Set / Back. Set keeps an 8-character `qth` whose first six match |
| MENU > Radio > LNA gain red. | Off / On / Auto (console `lna on\|off\|auto`). Auto: on from 1.8 to 4.5 MHz only. Without the optional HF board, the whole MW band reaches the tuner below 12 MHz; at night strong MW stations mix into false AM "stations" on 80 m. Bench 2026-12-16 at 3.6 MHz LSB: with GR off the I/Q peaks hit full scale (rms 5200-8000) and the false stations show; Auto or Enable gives rms 330-1250 and removes them |
| MENU > Radio > RF gain at VHF | No VHF gain boost (a +20 dB boost from 30 MHz up was tried in a6a7759 and removed). Bench 2026-12-21, VHF antenna, 145.9 MHz NFM quiet channel, LNA/MIX1 GR on: I/Q noise rms 51 / 163 / 504 / 1662 at IF gain 20 / 30 / 40 / 50 (+10 dB per 10 dB), SNR 4-7 dB at every gain: the antenna and tuner noise is above the codec's from IF 20 up, so more IF gain adds no sensitivity. 59 clipped on the quiet channel; 104.3 MHz WFM (-65 dBm) backed off from 59 to 26 |
| Overload back-off | Manual RF GAIN: -3 dB on >40 clipped samples in 250 ms, or 5 or more in the last 2 s (sparse clipping, issue #7: 13-135 clips per 5 s at 17.650 MHz stayed at full scale under the 250 ms rule alone); +3 dB after 3 s with no clipping and the peak below -12 dBFS. Bench 2026-12-21: 104.3 MHz WFM from 59 to 26 in about 3 s, peak -1.2 dBFS, no clipping |
| MENU > Radio > RF gain AGC | RF gain one step past 59 (console `gain 60`). dsp/rf_agc.c every 250 ms on the I/Q peak: clipped -15 dB, peak > -3 dBFS -9 dB, > -9 dBFS -3 dB; +3 dB after 1 s with the held peak (decays 1 dB/s, cleared by a retune beyond 80 kHz) below -21 dBFS. Bench 2026-12-18: 162 MHz NFM (bursty) settles at 25-28 dB, no clipping in 75 s (it hunted 27-45 and clipped without the held peak); 14.074 MHz USB climbs 28 to 49 in 30 s, peak -16..-20 dBFS; 104.3 MHz WFM drops to 4 at once, settles at 10, no clipping (manual 30 clipped there). S-meter -65/-66 dBm at manual gains 10-40 on the same station |
| MENU > System > HW status | Opens a screen: firmware, MCU and revision, CPU clock, flash, SRAM, tuner, codec, display and touch chip, reference oscillator; DSP load (I/Q interrupt share of the CPU), heap and stack in use, firmware size against the 1 MB DFU limit, I/Q rate and blocks/s, audio underruns, battery, USB audio state, uptime; refreshed every second. A tap goes back to MENU. Bench 2026-12-17: DSP load 29.5 %, heap 1 of 345 KB, stack 4.7 of 16 KB, 77-78 blocks/s |
| MENU > System > Haptic | Off / Audio (a click) / Flash (screen inverts ~60 ms) / Both; feedback on any button tap. The click is 3 dB louder since 2026-12-22 |
| MENU > Spectrum > DC reject | On / Off (default On). The tuner's low-frequency noise makes a hump at the LO: bench 2026-12-17, 160 kHz I/Q at 50.125 MHz, 15 dB over the floor at 0 Hz, 7.5 dB at ±300 Hz, 3.5 dB at ±1 kHz, 1.5 dB at ±3 kHz, symmetric within 0.5 dB (the I/Q mean is already ~0: the codec's high-pass is on). On: the scope learns it over ~1.6 s within ±2.5 kHz and removes its excess (lower of each mirror pair, at most 20 dB), so a signal on one side still shows. Checked on the radio: spike gone, waterfall centre clean |
| MENU > Spectrum > Colours | The waterfall palette: Inferno / Turbo / Rainbow / Magma / Okabe-Ito (colour-blind safe) |
| MENU > Spectrum > Panorama share | 10-90 % (default 50): the spectrum's share of the height under the info strip; the waterfall takes the rest. It works over the whole range, with or without a decoder: the waterfall keeps 208 rows (202 needed at 10 % with no decoder). Before 3bbb6a2 it kept 128, and with no decoder every share below about 45 % looked the same |
| Spectrum trace | One green line, 2 px thick, no fill: each column draws from its level to its left neighbour's, so steep slopes stay joined (since 1da93e7) |
| MENU > DSP > Noise > NR type Neural | Voice (filter wider than 1 kHz): the Cooee NR network (docs/audio-proc.md), rail box "NR N". Bench 2026-12-23: DSP load 55.8 % with it on (about 29 % with NR off), no underruns over minutes of reception. Its 47 KB come from the heap while it is on: with FT8/FT4 running there is no room, and NR goes off with "NR N: no room next to this decoder (NR off)" on the decode panel |
| BAND | AMATEUR and BROADCAST tabs (a tap tunes there; with a decoder on, an amateur band goes to its usual frequency), MEMORIES: tap / long press a cell to recall / store (64 cells, 4 pages of 16) |
| Power button short / hold 1.5 s | Display off-on / save settings and power off |
| Volume-knob button held at power-on | USB DFU bootloader (as stock) |

Settings are saved to the FRAM 4 s after the last change (orange dot under the
output = unsaved, green flash = saved) and at power-off.

### Console commands (USB serial port if00, `make dfu`/`make settime` use it)
`help`, `ver`, `status` (boot report, last reset cause, stack use), `save`,
`tune kHz`, `mode am|usb|lsb|nfm|wfm|cw|sam`, `dec off|cw|rtty|ft8|ft4|wspr|…|ism`, `mycall CALL`,
`gain`, `lna`, `mixer`, `preamp`, `att`, `out`, `tone`, `spk`, `codec`, `presel`,
`utc MS [DAY]` (`make settime` sends both: ms since midnight, days since 1970), `fram ADDR`, `framscan` (read only), `usbaudio`
(one boot with USB audio), `dfu`.

The CAT port (if02) answers Kenwood TS-480 commands as stock (ID, FA, MD, IF, …).

### USB audio
MENU > System > USB audio on (takes effect at the next power-on), or console
`usbaudio` for one boot only. Two capture devices appear: "USB Audio" 16 kHz mono
(what the speaker plays) and "USB Audio #1" 160 kHz stereo I/Q (L = Q, R = I).
Bench 2026-12-12: both record without gaps (`arecord -D hw:N,0 -f S16_LE -r 16000`,
`arecord -D hw:N,1 -f S16_LE -r 160000 -c 2`). Bench 2026-12-22: at today's DSP load
(about 30 %) the I/Q came at only 113,500 frames/s (71 %), the radio's "over" counter
climbing: the USB interrupt (priority 5) that re-arms each 1 ms isochronous packet waited
behind the I/Q interrupt (3). With USB at priority 2: 160,002 frames/s, no overruns, no
audio underruns, DSP load 33.9 % while streaming. Check the rate, not only gaps: the
console's `usb audio:` line shows under / over.
Bench 2026-12-24: the `under` counts climbed while streaming, about 15-17 a second for I/Q
and 59-71 for audio (e725148 and f9ff2cb): the fill control aimed at 3.5-4.5 ms in the ring,
less than one 12.8 ms SAI block, so the ring ran empty before every block. With DL8LDN's fill
control (a block plus a margin before a stream starts, a low-passed fill, a proportional
correction; I/Q ring 5120 frames): 0 under and 0 over in a minute of both streams, no gaps
in the recordings; FT8 still starts with USB audio on (9 KB of heap to spare).

**Into the CooeeHF desktop simulator:** `tools/iq_to_cooeehf.sh` (reads the dial over CAT,
`tools/iq_bridge.c` resamples to 192 kHz with I first, `cooeehf_desktop --iq - --iq-freq`
at the I/Q centre, 12 kHz below the dial). 2026-12-22: live FT8 on 20 m decoded by
CooeeHF's firmware, 3-6 messages a slot, no I/Q blocks missing.

## 5. Decoders
- **FT8/FT4:** `make settime` after the first power-on (the RTC then keeps the time
  across power cycles: bench error 0.3 s, then FT8 DT sync locks it). Lines:
  `123015 -12 +0.2 1234 ~ CQ K1ABC FN42`. After each slot:
  `-- N decodes in M ms, time sync unsynced|acquiring|LOCKED, correction ±C ms`. No such
  line every 15 s means the decoder did not start: look for `decoder: start failed (heap)`
  (images c44ed0e to ab0eb7c: the heap was 264 KB, FT8 needs 328 KB in one block; fixed
  in a3a5169). A slot with 1-2 decodes steers at half the correction (GALENA SDR, 5545eee):
  on a quiet 20 m (2026-12-23, one station a slot) it wobbled about ±0.2 s and stayed
  "acquiring", so since 7d614e8 a slot with one decode corrects only beyond 300 ms. The RTC can drift by more than FT8 accepts: no decodes at all with signals
  on the waterfall was a clock off by over 2 s, fixed by `make settime`.
- **SAM:** after each `stat:` line in SAM, SAM-U or SAM-L: `sam: SAM-U, locked, carrier +5.3 Hz`
  (the carrier PLL; bench 2026-12-23, 774 kHz: locked in all three at +5 Hz, DSP load as SAM).
- **RDS clock time:** on WFM, a station that sends group 4A logs `clock set from RDS clock
  time` (clock unset), `date set from RDS clock time ... time of day kept` (clock dated
  before 2024: Set clock sets only the time of day, as make settime did before it sent the day; the bench RTC said 2001-01-11), or
  `RDS clock time (PI ...): our clock is ±N s from it` (over 2 s, once per station).
  Melbourne: Triple M 105.1 sends 4A once a minute; triple j, Nova and ABC Classic do not.
- **Touch filter:** a contact shorter than the filter logs `touch ignored: N ms`.
- **WSPR:** dial 1.5 kHz below the WSPR window (14.0956 MHz USB on 20 m); decodes
  after each even minute + 114 s.
- **CW / RTTY:** text streams into the decoder lines. RTTY: baud, shift and reverse
  in SELECT MODE (a tap steps each one; Auto is last and the default). With fixed
  values the tones sit at 2125/2295 Hz and USB reception inverts mark/space. With
  Auto (decoders/rtty_auto.c, 36 KB of heap while RTTY is on) the tones are found
  anywhere in the SSB passband (spectrum), then the baud (34-100, transition timing),
  then the polarity (the decoder's own framing test) and the stop bits; the main
  screen shows "RTTY search", then e.g. "RTTY 45/170 rev", and the log
  `RTTY: 45.45 Bd, shift 170 Hz, tones 2125 / 2295 Hz, mark lower`. A new station
  (a different pair or baud, seen twice) re-locks; losing the signal keeps the lock.
  Host test (`test_rtty_auto`): locks in 4-8 s on 45.45/50/75/100 Bd, 85-850 Hz,
  1/1.5/2 stop bits, both polarities, down to 3 dB SNR in 300 Hz; 90 s of noise and a
  carrier 10 dB over the signal do not fool it. At 100 Bd a 170 Hz shift may read
  200 Hz (it copies the same). Bench 2026-12-16: Auto shows "RTTY search" (no RTTY
  signal: the antenna input was ~30 dB down, the same on the previous build).
- **SONDE (weather balloons, Vaisala RS41, 400-406 MHz):** tune the sonde frequency
  (sondehub.org lists launch sites and frequencies; NFM to listen). The decoder has its
  own 32 kHz I/Q tap, ignores the demod mode, and follows +-8 kHz of drift. Screen:
  serial/frame (BK = burst-kill set), lat/lon/alt/climb, range/bearing/elevation and the
  frequency offset. Log: one `RS41 ...` line per frame, `sonde: LOCKED|searching ...`
  every 5 s. Host-tested only (synthetic frames, threshold Eb/N0 10 dB).
- **nrbench** (console, default build): times the Cooee NR voice network on 200 hops
  of noise with the cycle counter. It reports the cleanest hop, the mean, the largest
  slice, the cycles of each of the 10 slices and the parts of one time slice. Bench
  2026-12-23 (c32b4k12d): 1.28 M cycles per 10 ms hop (26.7 % of the CPU), mean 2.9 M
  (cache misses while the audio runs too), largest slice 0.42 ms. Slices in k cycles:
  81 200 74 200 74 200 74 200 74 99. Time-slice parts in k cycles: t_ih 60, t_hh 61,
  t_fc 24, GRU update 40, layer norm 9.
- **Neural decoders (CW-DEEP, RTTY-DEEP, nnbench):** only in a firmware built with
  `make NN=1`; the default build and the released images leave them out (535 KB
  instead of 957 KB). The host tests always build them.
- **CW-DEEP** (decoders/deepcw_*.c, DeepCW's narrow neural model with int8 weights, 242 KB
  of flash, 286 KB of heap while on; console `dec cwdeep` / `dec cw`): searches the passband (CW/USB/LSB,
  within 200-1500 Hz) for the tone, runs the model on up to 8 s of audio about once a
  second, and prints a word at a time 1.5-3 s behind (the last word of an over 2-4 s
  after it ends). Decoder label "CW-DEEP *" while a tone is tracked. Log every 5 s:
  `CW-DEEP: locked|searching <pitch> Hz, SNR, pending, runs, commits, CPU %`. Bench
  2026-12-16, locked on a broadcast carrier (8 s pending, the worst case): CPU 53-70 %.
  Host test: matches the ONNX graph with the int8 matrices (log-prob 2e-5; int8 moves it
  up to 0.38 from the original, no change of best class), 0 % CER 12-35 WPM to -8 dB SNR
  in 2500 Hz, and the same CER as float32 weights from -6 to -16 dB (`test_deepcw sweep`).
- **nnbench** (console): stops the decoder, times one 8 s run of each neural network on
  a fixed input with the cycle counter, per stage, then starts the decoder again. Bench
  2026-12-16: CW-DEEP 1089 ms (attention 601 ms), largest step 9.3 ms; RTTY-DEEP 980 ms
  (attention 476 ms), largest step 7.3 ms.
- **RTTY-DEEP** (decoders/rttynn_*.c, our model from tools/rtty_nn, 148 KB of flash,
  277 KB of heap while on; console `dec rttydeep` / `dec rtty`): 45.45 Bd / 170 Hz only
  (other fixed RTTY settings: classic RTTY with a log line); mark lower in LSB, as RTTY's
  reverse setting. With Auto, classic RTTY's detection runs alongside (its text off):
  the model starts when a 45.45 Bd / 170 Hz signal is found, on the found centre and
  polarity, restarts when either moves (centre by > 10 Hz), and hands back to classic
  RTTY when the signal is something else. Runs the model on the last 8 s every 4 s and prints the characters
  2-6 s behind. Decoder label "RTTY-DEEP *" while text comes. Log every 5 s:
  `RTTY-DEEP: text|quiet, runs, codes, unsure, overruns, noise, CPU %`. Bench
  2026-12-15 (80 m, no RTTY signal): CPU 22 % (one run in the 5 s) to 36 % (two), no
  overruns; band noise gave ~1 character a minute after the 0.5 confidence cut ("unsure"
  counts the dropped ones; 15-20 a minute without it). Host test: the C port matches
  Python (same text on 2960 clips), and a minute of text streams exactly at +10 dB.
- **Flash bank 2:** the ROM DFU bootloader hangs erasing 0x08100000 and up (2026-12-15,
  a 1.19 MB image: 70 min at 1 USB transfer/s, then stuck; `usbreset 0483:df11` frees
  the bootloader). Erasing only sector 8 hangs the same way. The bank itself is sound:
  option bytes protect nothing (`flashinfo`: RDP 0xAA, all nWRP set, no PCROP or secure
  area), the stock image left it blank, and a test command in the firmware (since
  removed) erased sector 8 in ~0.9 s and wrote and verified 1 KB without errors. The fault is the ROM bootloader's
  bank 2 erase. The linker script refuses an image over 1 MB until there is another loader.
- **SONDE, iMet-4 and SRS-C50:** the SONDE button on the decoder screen opens SELECT
  RADIOSONDE (RS41, iMet-4, C50; console `dec rs41|imet|c50`). Both are AFSK on FM,
  8N1 bytes (decoders/afsk_uart.c on the same 32 kHz tap): iMet-4 Bell 202 1200 Bd,
  C50 2400 Bd (3000/4800 Hz). Screen: frame/PTU (iMet) or serial/T/RH (C50),
  lat/lon/alt/climb, range/bearing. Log: one `IMET ...` or `C50 ...` line per fix and
  `sonde iMet|C50: bytes ...` every 5 s. Host test (synthetic frames through the
  radio's front end): all frames to 14 dB CNR in 12.5 kHz, ~97 % at 12 dB, ~55-60 % at
  10 dB; +-4 kHz mistuning. On the bench (2026-12-14, no sonde): both start, no ring
  overruns, no false frames.
  Recordings (2026-12-16, decoded on the host from 32 kHz I/Q made from them):
  - iMet-4 (I/Q, 405.95 MHz, 90 s, on the ground): all 89 GPS and 89 ePTU packets, CRC
    clean. GPS first, then ePTU in each burst (the decoder pairs either order). No serial
    number is sent: only these two packet types. For 80 s the GPS had no satellites and
    sent nonsense (-45 125, 10.5 km): shown as "no GPS fix yet". Then 4 satellites:
    -34.7207 138.6928, 84 m, 1001.8 hPa, 26.4 C, 40 %.
  - SRS-C50 (8-bit receiver audio, 68 s): serial 2468, 2019-07-18 11:10-11:12 UTC,
    47.169 N 9.110 E, 24.65 to 25.05 km, ~6 m/s up, -48 C; 68 frames, 61 with a
    position. Its start edges come about a fifth of a bit late, so afsk_uart reads each
    byte at the phase with the widest eye (+-0.4 bit); before that 34 of ~1100 packets
    passed the check, after it 1089.
- **Balloon QR code (SONDE types and HORUS):** with a position (RS41 GPS, iMet-4 with
  satellites, C50 lat/lon, HORUS not 0,0) the spectrum and waterfall give way to a QR code
  of `geo:lat,lon` (5 decimals; version 2, level M, 5 px modules, white quiet zone) with
  the decoder's lines beside it; each new position redraws it in place. Another decoder
  brings the panorama back. Scan it with a phone: the map app opens at the balloon (iOS
  camera may show the text only). ui/qrcode.c, host/test_qrcode (published RS and format
  values, symbols read back by an independent reader). Checked 2026-12-16: a phone
  scanned the host test's screen (host/ui_sonde_qr.ppm, geo:-37.81234,144.96321) and
  opened the map there. Not yet seen on the radio with a live balloon.
- **HORUS (Project Horus / amateur balloons):** Horus Binary v1/v2 (4FSK 100 Bd) and
  UKHAS RTTY (`$$CALL,...*CRC`), auto-detected. USB, dial ~1.5 kHz below the payload
  frequency (e.g. 434.1985 for 434.200 MHz). Log: `HORUS ...` per packet and the tones
  it sees every 5 s. Host-tested only (v2 threshold about -6 dB SNR in 3 kHz).
- **APRS:** choosing it tunes 145.175 MHz NFM. One line per packet (call, km/bearing,
  text); the log has the full `APRS SRC>DEST,PATH:info` line. Host-tested only.
- **AIS:** choosing it tunes 162.000 MHz; channels A (161.975) and B (162.025) are
  decoded at once. Line: channel, MMSI, name, km/bearing, speed/course. The log has the
  `!AIVDM` sentences (paste into OpenCPN) and `ais: A n msgs ...` every 5 s.
  Unverified: A/B labels could be swapped on the radio.
- **POCSAG:** tune the pager frequency (NFM to listen); 512/1200/2400 Bd found
  automatically. Text wraps over the decoder lines; log: `POCSAG1200 capcode/function ...`
  and `pocsag: SYNC|searching ...` every 5 s. Decodes on air (reported 2026-12-16).
- **M17:** tune the channel (NFM to listen; no voice decoding yet). Lines:
  `M17 SRC > DST voice [CAN n]` at the start (`(joined)` if the LSF was missed and
  rebuilt from the LICH), `M17 SRC: text` for META text, `M17 SRC end, 3.2 s`, and
  `M17 SRC > DST: text` for SMS packets. Log: the same lines with the offset and the
  share of bits the FEC corrected, and `m17: searching|RECEIVING ...` every 5 s. The
  decoder tile reads `M17 *` while a transmission is in. Not yet heard on air.
- **ISM:** choosing it tunes 433.920 MHz AM (a VHF/UHF antenna). OOK only: one line per
  decoded transmission, e.g. `Nexus-TH id 229 ch1 16.5 C 14 %`, `EV1527 id A5C3E key 8`;
  other pulse trains `OOK 469-531/969-2000 PPM 26b:E580A680` (pulse/gap widths in us, 10th-90th
  percentile; modulation; bit count and bits; `OOK 27p ... PCM?` with the pulse count when no
  bits can be read). On the
  screen each line starts with the UTC time (HHMM), and a sensor (model, id, channel) or a
  remote's key keeps one line: its new reading replaces the old one and moves to the bottom;
  analysed trains always add a line. The log has every line, without the time. MENU >
  Decoders > ISM channel: ±10 kHz (the 32 kHz I/Q), ±20 kHz (default) or ±40 kHz (the
  160 kHz I/Q, MESH's tap; cheap sensors are often tens of kHz off). The decoder tile reads
  `ISM *` while a pulse train is in. Bench 2026-12-24: a Nexus-TH sensor decoded on ±40 kHz
  about once a minute; nothing in a minute on ±10 kHz.
- **SSTV:** USB on HF (14.230), NFM for the ISS (145.800). The picture replaces the
  panorama; tap it for full size, tap again to return. Log: `SSTV start: <mode> ...`.
  Unverified on air: PD colour levels, Robot 36 red/blue order.
- **MESH (Meshtastic):** choosing it tunes 919.875 MHz (AU_915 LongFast) with the LO on
  the channel centre. LongFast is 250 kHz wide and the radio sees ~145 kHz: host
  simulation shows ~2.5 dB less sensitivity than a full receiver. Default channel key
  only. Log: `MESH ...` per packet, `mesh: detects/syncs/crc ...` every 5 s.
  Decodes on air (reported 2026-12-16).
- **NAVTEX:** USB, dial 1 kHz below the published frequency (BAND memory page 3: 489.0 for
  490, 517.0 for 518, ...). Text as it is decoded; `*` marks a character lost in both
  copies. Polarity and bit order are found from the signal (the phasing at the start of
  each message sets the bit order). No NAVTEX station in Australia: 518 kHz needs DX
  conditions; the HF MSI frequencies carry more. Host-tested only.
- **WEFAX:** USB, dial 1.9 kHz below the published frequency (BAND memory page 4: VMC, VMW).
  The chart replaces the panorama, scaled to 320 pixels wide at the chart's own aspect,
  and scrolls when it is longer than the picture. The start tone (or phasing) begins a
  new chart and lines it up; the stop tone keeps it until the next. Log: `WEFAX: new
  chart ...`, `WEFAX: stop tone after N lines`. Decodes on air (reported 2026-12-16).
- **`mem N HZ MODE`** (console) sets BAND memory N (1..64); `mem N off` clears it.
- **Choosing a decoder retunes** (not at power-on): FT8/FT4/WSPR/CW/RTTY/SSTV go to their
  usual frequency in the current band, else in the nearest amateur band, else on 20 m
  (else stay); APRS 145.175, AIS 162.000, MESH 919.875, HORUS 434.1985 USB, POCSAG
  148.3375 NFM, SONDE 401.5 NFM (stays if already in 400-406 MHz); NAVTEX and WEFAX to the
  nearest frequency of their list. Log: `decoder preset: <Hz> <mode>, <band>`. Table: app/band_plan.c.
- `qth LOCATOR` (console, saved) or MENU > Decoders > My locator sets home for range/bearing/elevation.
- **Fixed 2026-12-12:** the 32 kHz I/Q tap used by SONDE was never initialised in the
  firmware (silent output), so earlier SONDE tests could not decode. Retest SONDE.
- DECODE (rail) opens the decoder screen: one button each for Off, CW, RTTY, FT8, FT4,
  WSPR, SONDE >, APRS, AIS, POCSAG, SSTV, MESH, NAVTEX, WEFAX, M17, ISM; a tap chooses and
  returns to the main screen (the volume knob steps through them there); SONDE > opens
  a second screen: RS41, iMet-4, C50 and HORUS (amateur balloons; the SONDE button is
  lit for it too), and Back. In an `NN=1` build, a tap on CW while CW is the decoder
  switches between CW and CW-DEEP, and RTTY the same way between RTTY and RTTY-DEEP.
  MENU > Decoders > Min SNR filters FT8/FT4/WSPR lines. `status` shows heap use.
- **Spot map (FT8/FT4/WSPR):** the info line's SCOPE / MAP / AZIMUTH switches (a long
  press on the scope gives MAP, on a map the scope). AZIMUTH: 284 px azimuthal
  equidistant disc around the home locator, rings every 5000 km, its own title line
  (decoder, frequency: tap for the keypad; SCOPE / MAP) and a panel (the selected spot:
  call, locator, SNR, km, bearing, time heard; spot count, home). Land cached 1 bit a
  pixel in D2 SRAM. Bench 2026-12-22: a tap on a spot (VK2PW, 751 km, bearing 47)
  selects it; a printf `%lld` in the panel (not in newlib-nano) had restarted the radio
  on that tap, fixed in f4bfd81.

## 6. Morning checklist (2026-12-12 overnight build)
1. **The radio hung at about 02:45 local** (no USB task, no CAT answer) while
   decoding FT8 on 40 m. Power-cycle it. The build that was running had no fault
   capture, so the cause is not known.
2. Flash the current build: hold the volume-knob button while switching on (DFU),
   then `make flash-dfu`. From now on a fault or hang resets the radio (watchdog
   ~8 s) and `status` / the boot log say why: `last reset: FAULT ... at PC ...`.
   **Please send that line if it ever appears.**
3. `make settime`, `status` (FRAM loaded, clock from RTC, stack use).
4. Listen: AM on 774 kHz (overload protection takes the IF gain down to ~6 dB on
   that station; the log shows `overload: IF gain ...`), SSB on 40 m, NFM and WFM
   (WFM needs an FM antenna; the HF antenna gave only S -85 dBm on 104.3).
5. Touch through the menus; check that the screens look like stock and that each
   setting does what its label says (ranges are ours where stock's are unknown).
