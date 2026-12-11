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

### Over USB
With the radio in DFU (knob held at power-on; later just `make dfu`):
```bash
make flash-dfu
```
The radio restarts into the open firmware and shows up as `1209:0001`
"Malahit-DSP (open firmware)" with one serial port. Open it with any terminal,
for example:
```bash
picocom /dev/serial/by-id/usb-Malahit_open_firmware_*-if00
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
Malahit open firmware (milestone 1) <git rev> - CPU 480 MHz, SAI Fs 160000 Hz
USB serial: started (log/console on the 'Malahit-DSP (open firmware)' port)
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
| Power button (SW3, PC13) | Only logged for now (`power button (PC13) level …`) |
| Volume-encoder button held while switching on | USB DFU bootloader (as stock) |

Things to report:
- **One knob click should move exactly one step.** If it moves 2 or ½ steps, the detent
  size differs: rebuild with `make EXTRA_DEFS=-DENC_COUNTS_PER_DETENT=2` (or 8).
- **Wrong tuning direction:** say which knob; it becomes the "EN reverse" setting.
- The two `power button` log lines (press and release) tell us its polarity.
- **Which knob's button is PA1?** Stock's DFU test reads PA1 and the manual calls it the
  volume-encoder button. If a short press of the *volume* knob cycles the tuning step,
  that confirms it; if neither knob's button reaches DFU, report it.

## 5. FT8
Tap the clock exactly when your phone shows hh:mm:00. When the band is busy you
should see WSJT-X-style lines on screen and in RTT:
```
123015 -12 +0.2 1234 ~ CQ K1ABC FN42
-- 9 decodes in 640 ms, time sync acquiring, correction -180 ms
```
Within about a minute the clock should turn green (locked). Send the RTT log back
either way: every line is diagnostic.
