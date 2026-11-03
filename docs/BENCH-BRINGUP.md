# Bench bring-up (milestone 1 build)

You need: an ST-Link on **J2 (SWD)**, OpenOCD 0.12 or newer, a phone with an
accurate clock, and an HF antenna or a signal generator at 14.074 MHz.

## 0. Back up the stock flash first (do not skip)
The recovery `.hex` in `reference/` contains a RAM segment (0x30023de0) that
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

Expected first lines:
```
Malahit open firmware (milestone 1) - CPU 480 MHz, SAI Fs 160000 Hz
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
frequency `14.074.000`, `USB` in amber, a clock (red = unsynced, amber = acquiring,
green = locked), a moving spectrum with a red dial marker, a waterfall, and an
empty text area at the bottom.

| Observation | Meaning / next step |
|---|---|
| Backlight on, screen white or black | Panel init not accepted. Check RTT for a hang; scope PC10/PC12 for the 60 MHz SPI clock. |
| Picture OK but red and blue swapped | Rebuild with `make EXTRA_DEFS=-DLCD_SWAP_RB`. |
| Picture mirrored or upside down | Report it (MADCTL is stock's 0x28; mounting may differ). |
| RTT says `touch controller: NOT FOUND` | Report the line; stock accepts only chip IDs 0x36/0x64. |
| `touch x,y` shows wrong axes | Report touches at the top-left and bottom-right corners. |

Tap the decoder text area to clear it.

## 4. Controls (bench build)
| Control | Action |
|---|---|
| Tuning knob (ENC1, PC0/PC1) | Tune by the current step; turn fast for ×10 |
| Encoder button short press | Cycle tuning step 10 / 100 / 1k / 10k / 100k Hz (shown next to the mode) |
| Encoder button long press (1 s) | Toggle USB ↔ LSB |
| Volume knob (ENC2, PC2/PC3) | Volume (shown on the status line) |
| Tap the clock | Set it to the top of the current minute |
| Tap the S-meter | Clear the decoder text (stock grammar) |
| Tap spectrum or waterfall | Zoom 1× / 2× / 4× (stock grammar) |
| Power button (SW3, PC13) | Only logged to RTT for now (`power button (PC13) level …`) |

Things to report:
- **One knob click should move exactly one step.** If it moves 2 or ½ steps, the detent
  size differs: rebuild with `make EXTRA_DEFS=-DENC_COUNTS_PER_DETENT=2` (or 8).
- **Wrong tuning direction:** say which knob; it becomes the "EN reverse" setting.
- The two `power button` log lines (press and release) tell us its polarity.

## 5. FT8
Tap the clock exactly when your phone shows hh:mm:00. When the band is busy you
should see WSJT-X-style lines on screen and in RTT:
```
123015 -12 +0.2 1234 ~ CQ K1ABC FN42
-- 9 decodes in 640 ms, time sync acquiring, correction -180 ms
```
Within about a minute the clock should turn green (locked). Send the RTT log back
either way: every line is diagnostic.
