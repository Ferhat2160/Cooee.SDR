# Cooee SDR: Open firmware for the Malahit DSP1

Open replacement firmware for the **Malahit-DSP1** software-defined receiver.

The Malahit-DSP1 receiver and its original firmware were created by Georgy, RX9CIM
([malahiteam.com](https://malahiteam.com)). This project would not be possible without
his excellent design. Cooee SDR is an independent project by VK3TR: it is not
affiliated with or endorsed by him.

The goal is to be feature complete relative to the stock firmware, with a touch
interface of its own, and to add new digital-mode decoders. All of the code is new: the DSP chain, the user interface and the decoders.
The codec start-up settings, which make the codec the receiver's I/Q converter, were
taken from the original firmware.

This firmware has no activation or licence mechanism.

**User guide:** the [wiki](https://github.com/VK3TR/Cooee.SDR/wiki) explains how to
install the firmware, use the radio and each decoder, and connect it to a computer,
with screenshots.

## Status

The firmware runs on the owner's Malahit DSP1 radio. "On the bench" below means verified
on that radio. "Host-tested" means verified on a PC with synthetic signals, but not yet
on air. `docs/ROADMAP.md` has the full status.

## Features

### Receiver
- 160 kHz I/Q sample rate, as stock, which gives a 160 kHz span and WFM stereo.
- Modes: AM, SAM (synchronous AM), LSB, USB, CW, NFM, WFM mono/stereo with RDS
  (station name on screen).
- Variable filters. The FILTER screen draws the passband: the knobs set the low and high
  edges (50 Hz a step), a tap on the axis moves the nearer edge, and presets set a
  common width.
- AGC (off, fast, medium, slow, long), noise blanker on the I/Q, noise reduction
  (spectral, or neural: the Cooee NR voice network and the HamNoise CW model), squelch and adaptive
  squelch, EQ presets, manual notch.
- Gain controls: RF/IF gain, LNA and mixer gain reduction, preamplifier, attenuator,
  frequency correction. LNA/MIX1 GR has an **Auto** setting: on from 1.8 to 4.5 MHz
  (160 and 80 m). Without the optional HF board's band filters, strong medium-wave
  stations mix in the tuner at night into false AM "stations" on 80 m; the gain
  reduction removes them. On the bench.
- Overload protection: if the codec clips on strong signals (for example a local AM
  broadcast station), the IF gain backs off by itself and recovers when the signal
  allows. On the bench.

### Display and controls
- Screen layout of its own: buttons for the screens on the left (BAND, MODE, FILTER,
  DSP, DECODE, MENU), what each knob and its push do now on the right (with the UTC
  clock, battery and a noise-reduction box: a tap steps NR OFF, NR, NR N), and between them the frequency (orange, the step
  digit underlined), an S-meter to S9+60 with SNR, chips for the mode, filter, AGC and
  whatever else is on, the spectrum (a green line) with frequency scale, the waterfall and
  the decoder lines. Text is white for legibility.
- Screens: BAND (amateur and broadcast bands, and 64 memories on 4 pages of 16; pages
  3 and 4 preset for NAVTEX and radiofax), MODE with the tuning step (10 Hz to 100 kHz,
  including 9, 12.5 and 25 kHz), FILTER, DSP and MENU (categories on the left, their
  settings on the right), DECODE, a keypad for direct frequency entry, Set clock (arrows to set UTC), My locator (arrows to set your
  6-character Maidenhead locator), HW status (the hardware, with DSP load, memory,
  battery and uptime, updated every second) and Credits. MENU > Radio > RF gain one
  step past 59 is **AGC**: the tuner's IF gain then follows the signals, high on a
  quiet band and down at once when a strong signal would clip (console `gain 60`).
- MENU > Spectrum > DC reject (on by default) removes the tuner's noise hump at the
  centre of the scope at 1x (the LO); a signal there still shows. The scope only: the
  audio is unaffected.
- MENU > Display > Font: Default (DejaVu Sans Mono) or Cooee (Cooee Mono Regular and
  Bold, Cooee Display Black on the splash; fonts by VK3TR, in tools/fonts). Both use
  the same character cells, so the layout does not change.
- FT8, FT4 and WSPR start on the audio scope: the scope and waterfall show the
  receiver's audio from 0 to 3 kHz (6.25 Hz per pixel, one FT8 tone spacing), as
  WSJT-X's wide graph does, with the receive filter shaded (its noise floor, measured inside
  the filter, sits near the bottom, so a narrow CW filter stays on scale). Two more views, chosen on
  the info line (or a long press on the scope):
  - **MAP:** a world map centred on the Pacific, the countries in seven colours with
    their borders, your locator as a square, and each station heard with a locator in
    the last hour as a dot with its great-circle path to you. Tap to zoom to the
    2-character Maidenhead field there (20 × 10°) with the stations' call signs; drag to
    move the zoomed view (the strip names the square at its centre); tap again for the
    world.
  - **AZIMUTH:** an azimuthal equidistant map around your locator, north up, with
    rings every 5000 km and straight beam lines, so each station is at its true
    bearing and distance. Tap a station: a panel shows its call, locator, SNR,
    distance, bearing and when it was heard.
  Up to 1024 spots are kept for the last hour and the newest 64 drawn. Countries: Natural
  Earth 1:110m admin-0 (public domain). On the radio: 20 m FT8 stations placed, zoom, azimuth
  and spot selection work.
- Touch: tap the frequency for the keypad, the S-meter for MENU > Radio, a chip to open
  or switch it; tap the spectrum or waterfall to tune there (to the nearest kHz), and
  hold it for 2 s to step the zoom 1× / 2× / 4×. Hold DSP (0.8 s) to switch noise
  reduction, hold MENU to invert the screen's colours. Hold both knob buttons to reset
  the settings. With a decoder on, the band buttons go to its usual frequency in the
  band.
- Haptic feedback (MENU > System): an audio click, a screen flash, or both, for each
  tap.
- Backlight brightness, dimming and sleep timers. Battery percentage; tap the battery
  to see the voltage for 2 s.
- Power button: a short press turns the display off and on; hold it to save the
  settings and power off.

### Decoders
Select a decoder with **DECODE** on the left: it opens a screen with one button per
decoder (and **Off**); tap one to choose it. Decoded text and
positions appear on the screen and in the USB log.

| Decoder | What it receives | Status |
|---|---|---|
| FT8 / FT4 | Weak-signal digital modes, with a-priori decoding of your call (`mycall`), signal subtraction and DT time sync (it steers from as little as one decode a slot; one decode corrects only beyond 0.3 s) | Decodes on air (40 m, 20 m) |
| WSPR | WSPR-2 beacons (port of wsprd) | Decodes on air; host-tested to −29 dB |
| CW | Morse, with automatic speed and optional automatic pitch | Host-tested |
| RTTY | Baudot RTTY: 45.45/50/75 Bd, all common shifts, normal or reversed. Auto (the default) finds the tones anywhere in the passband, the shift, the baud (34–100), the polarity and the stop bits from the signal; the main screen shows what it found ("RTTY 45/170 rev") | Host-tested: locks in 4–8 s on 45.45–100 Bd, 85–850 Hz, down to 3 dB SNR in 300 Hz; ignores noise and a strong carrier |
| SONDE | Radiosondes on weather balloons; choose the type (or HORUS) on the SONDE screen. With a position fix, a QR code of it (`geo:lat,lon`, for a phone's map) shows in place of the spectrum and waterfall, and follows each new fix. Vaisala RS41 (400–406 MHz): serial, position, altitude, climb rate, burst-kill state. InterMet iMet-4 (AFSK 1200 Bd): position, altitude, climb, temperature, humidity, pressure. Meteolabor SRS-C50 (AFSK 2400 Bd): serial, position, altitude, climb, temperature, humidity | Host-tested |
| HORUS | Amateur high-altitude balloons: Horus Binary v1/v2 (4FSK) and UKHAS RTTY. On the SONDE screen; position QR code as SONDE | Host-tested |
| APRS | AFSK 1200 packet (145.175 MHz in Australia): positions (plain, compressed, Mic-E), objects, messages, status | Decodes on air |
| AIS | Ship positions and names on both marine AIS channels (161.975 and 162.025 MHz) at once; NMEA `!AIVDM` in the log | Decodes on air |
| POCSAG | Pagers at 512, 1200 and 2400 Bd (found automatically): numeric, alphanumeric and tone-only | Decodes on air |
| SSTV | Slow-scan TV pictures: Robot 36/72, Martin, Scottie, PD 50–290 (ISS); picture on screen, tap for full size | Decodes on air |
| MESH | Meshtastic LoRa, receive only: LongFast (919.875 MHz AU), default channel key; text, positions, node names, telemetry | Decodes on air |
| NAVTEX | Marine safety messages (SITOR-B, 100 Bd FSK): NAVTEX on 490/518/4209.5 kHz and the HF MSI broadcasts. USB with the dial 1 kHz below the published frequency; finds the tone polarity and bit order itself, AFC ±150 Hz | Host-tested to 2 dB SNR (500 Hz); not yet heard on air (Australia has no NAVTEX station) |
| WEFAX | HF weather fax (120 lpm, IOC 576), e.g. the Bureau of Meteorology's VMC and VMW. USB with the dial 1.9 kHz below the published frequency; start/stop tones and phasing found automatically; the chart scrolls in the picture view, tap for full size | Decodes on air |
| M17 | M17 digital voice/data (4FSK 4800 Bd), receive only, no voice yet: callsigns, type and CAN of each stream (also when joined mid-stream), its META text, length; SMS packets. Tune the channel in NFM | Host-tested to 6 dB CNR; not yet heard on air |
| ISM | 433.92 MHz OOK sensors and remotes (by DL8LDN): Nexus, Prologue, Acurite 609, Oregon Scientific v2.1 and Fine Offset WH2 temperature/humidity sensors, EV1527/PT2262 remotes; any other pulse train gets a one-line analysis (pulse widths, PPM or PWM, the first bits). Tunes 433.920 MHz AM; MENU > Decoders > ISM channel ±10, ±20 (default) or ±40 kHz | Nexus decodes on air; the others host-tested |

For the balloon, APRS, AIS and MESH decoders, set your Maidenhead locator with
MENU > Decoders > My locator or the `qth` console command. The screen then shows the distance and
bearing from you.
Choosing a decoder sets its mode and tunes to its usual frequency (`app/band_plan.c`):
in the band you are on, else the nearest amateur band, else 20 m. APRS, AIS, MESH and
HORUS go to their channel, POCSAG to 148.3375 MHz, SONDE to 401.5 MHz (or stays
if already in 400–406 MHz). NAVTEX and WEFAX go to the nearest frequency in their list.

BAND memory pages 3 and 4 hold the NAVTEX and radiofax frequencies (defaults, and the
`mem` console command): page 3 is NAVTEX 490, 518 and 4209.5 kHz, then HF MSI 4210,
6314, 8416.5, 12579, 16806.5, 19680.5 and 22376 kHz. Page 4 is VMC Charleville 2628,
5100, 11030, 13920 and 20469 kHz, then VMW Wiluna 5755, 7535, 10555, 15615 and
18060 kHz. The memories hold the USB dial frequency, so they read 1 kHz (NAVTEX) or
1.9 kHz (WEFAX) below the published frequency. The radiofax frequencies are from NOAA's
worldwide radiofax schedule (Australian entries dated 2020): check them against the
Bureau of Meteorology's current schedule.

### USB
- **Console:** the serial port shows a log, and you can type commands such as
  `status`, `tune`, `mode`, `dec`, `mem`, `mycall`, `qth`, `save` and `dfu`. Type `help` for
  the full list.
- **CAT control:** a second serial port emulates a Kenwood TS-480 and replies as stock
  does. It works with logging and digital-mode programs.
- **USB audio (UAC1):** two streams, 16 kHz receiver audio and 160 kHz stereo I/Q, for
  SDR programs on the PC. Turn it on in MENU > System, or for one boot with the
  `usbaudio` command.
- **Screen on a PC:** a third serial port shows the radio's screen in a web browser,
  where you can also operate the radio. See [Screen on a PC](#screen-on-a-pc) below.
- **Firmware update:** `make dfu` puts the running radio into the ROM DFU bootloader,
  and `make flash-dfu` writes the new firmware. No buttons needed. Without a toolchain or
  `dfu-util`, the browser page https://vk3tr.github.io/Cooee.SDR/flash.html does the same
  in Chrome or Edge (see `firmware/Install.md`).

### Screen on a PC
The radio sends a live copy of its screen over USB to `web/index.html`, a single-file page that runs
in **Chrome or Edge** on a desktop computer (it uses Web Serial; Firefox and Safari do not
have it). Nothing needs to be installed. The radio's own screen keeps working as usual,
and the mirror costs nothing while no page is connected.

1. Connect the radio with USB.
2. Open https://vk3tr.github.io/Cooee.SDR/ in Chrome or Edge. To use it offline, open
   `web/index.html` instead: double-click it, drag it onto the browser, or use Ctrl+O. It
   is one self-contained file, so you can copy it anywhere; no server is needed.
3. Press **Connect** and choose the radio's **screen** port. The radio has three ports
   with the same name: on Linux the screen port is the one ending in `-if04`
   (`/dev/serial/by-id/usb-Cooee_SDR_<serial>-if04`, usually `ttyACM2`). On Windows it is
   usually the highest of the three COM numbers. If you choose the wrong port, the page
   says so. If the browser remembers the port, the page reconnects to it by itself next time.

Controls:
- Click or drag on the screen copy to touch the screen.
- Mouse wheel: tuning knob. Over a digit of the frequency, the wheel steps that digit
  (for example the 1 kHz digit by 1 kHz a notch). Shift + mouse wheel: volume knob.
- Keys: left/right arrows turn the tuning knob, down/up arrows the volume knob. Enter
  presses the tuning knob and Space the volume knob; hold either for 1 s for a long press.
- The buttons under the screen do the same, and **Reset settings** is the same as holding
  both knobs (it asks first). **Screenshot** saves the screen as a PNG.

Audio:
- **Listen** plays the radio's audio on the computer. Turn on **USB audio** in the radio's
  MENU > System first (it takes effect at the next power-on), and allow the microphone when
  Chrome asks: that is how a page gets any audio input. The audio is taken before the
  radio's volume control, so use the page's volume slider. Expect a short delay behind
  the screen.
- On Linux the radio's input is named after its USB ID: "pid.codes Test PID" (GNOME:
  "Analog Input - pid.codes Test PID"). A page opened from a file is not told the input
  names, so it plays the computer's **default** input: make the radio the default input
  in the sound settings. Opened from `localhost`, the page finds the radio by name and
  lists the inputs to choose from.
- **Mute radio speaker** switches the radio's own speaker off while the page is
  connected. It comes back on when the page disconnects or closes.

On Linux, Chrome needs permission to open the port: if it cannot, add yourself to the
`dialout` group and log in again. With USB audio on, the screen port moves to `-if07`.
On the bench: the screen copy arrives complete and without errors, Listen plays the radio's
audio, and the speaker mute works. Touch and knob input from the browser is host-tested only.

### Storage and reliability
- Settings and 64 memory channels are kept in the FRAM. They save 4 s after a change
  and at power-off. The firmware uses its own area of the FRAM and never overwrites
  data that is not its own.
- The real-time clock runs on the 32 kHz crystal and keeps the time across reboots.
  Set it once with `make settime`.
- Crash recovery: on a fault, the firmware records where it happened and restarts. A
  watchdog restarts the radio after about 8 s if it hangs. After a crash or hang, the
  next boot starts with the decoder off, and the console shows the reset cause.
- Clock start-up has timeouts. If the TCXO does not start, the CPU runs from its
  internal oscillator instead of hanging. The tuner shares the TCXO, so nothing is
  received, but the display, USB console and DFU still work. The boot log and `status`
  show the `oscillator:` line.

## Known limitations
- The S-meter is not calibrated against a signal generator.
- The attenuator, LF preselector and SW antenna select need the optional HF board
  (manual §6.4/§6.6), which the owner's radio does not have. The firmware drives the
  board like stock: its power (PD9), the shift register, and the SW antenna relay
  (50 Ohm / Hi-Z, Hi-Z only at or below 50 MHz). A tester with the board confirmed
  reception (issue #7); the attenuator, preselector and Hi-Z path are not checked yet.
- WFM stereo output to the headphones is new and not yet checked by ear (left and right
  could be swapped).
- Stock's USB audio output (PC to radio) and USB network functions are not provided.
- The screen on a PC needs Chrome or Edge (Web Serial). Colours are sent at 16 bits per
  pixel, so the copy can differ very slightly from the radio's 18-bit panel.
- The USB ID `1209:0001` is a test ID.

## Build and flash

To install without building, download the image from the latest GitHub Release (or use
the one in `firmware/`) and follow `firmware/Install.md`. CI builds and tests every
push; pushing a `v*` tag publishes a Release with the images.

You need `arm-none-eabi-gcc` 13, GNU make, `dfu-util` 0.9 or newer, and a C compiler
for the host tests.

```bash
make              # firmware: build/malahit.{elf,bin,hex}
make test         # host tests: drivers vs stock golden vectors, DSP, every decoder
make smoke        # boot the firmware in Unicorn and compare its hardware set-up with stock
make dfu          # ask the running open firmware to enter DFU
make flash-dfu    # write build/malahit.bin over USB DFU
make settime      # set the radio's clock and date from the PC
```

**First flash from stock:** switch the radio off. Hold the volume-knob button, connect
USB, press the power button, then release the knob. Then run `make flash-dfu`.
**Back up your stock flash first:** `docs/BENCH-BRINGUP.md` gives the steps. If the
firmware ever fails to start, DFU is still available with the volume-knob button, or
with jumpers JP1 and JP3 (BOOT0) fitted.

## Repository layout

```
app/        main loop, radio control, settings (FRAM), CAT, USB descriptors
hal/        STM32 clocks, GPIO, SAI/DMA, MPU, USB (TinyUSB CDC + UAC1), DFU, FRAM, RTC,
            fault capture and watchdog
drivers/    portable chip drivers: MSI001, NAU88C22, front end, ILI9488, FT6x36, encoders
dsp/        portable DSP: RX chain (all modes), RDS, AGC/NR/EQ/squelch, noise blanker,
            spectrum FFT, 32 kHz and 160 kHz I/Q taps for the decoders
ui/         graphics, fonts, spectrum/waterfall, screens and menus, console,
            screen mirror for the PC
decoders/   FT8/FT4, WSPR, CW, RTTY, NAVTEX, WEFAX, RS41, iMet-4, SRS-C50, Horus, APRS, AIS, POCSAG, SSTV, M17,
            ISM (433.92 MHz OOK), LoRa/Meshtastic, time sync, geometry
host/       PC tests (make test)
web/        browser pages: screen mirror (index.html) and firmware update (flash.html), with their tests
tools/      filter design, font generation, Unicorn boot test
third_party/  pinned copies: ft8_lib, TinyUSB, CMSIS (see third_party/VERSIONS.txt)
docs/       verified stock findings, roadmap, bench bring-up guide
```

## Documentation
- [Wiki](https://github.com/VK3TR/Cooee.SDR/wiki): the user guide (installing, using
  the radio, decoders, USB connections, building).
- `docs/BENCH-BRINGUP.md`: back up, flash, controls, console commands, decoders.
- `docs/ROADMAP.md`: feature status.
- `docs/stock-1.10d-verified-findings.md`: hardware facts recovered from the stock
  firmware. Where older documents disagree with it, this document is correct.

## Licence

GPL v3 (see `LICENSE`).

## Credits

- **Malahit-DSP1:** receiver and original firmware by Georgy, RX9CIM
  ([malahiteam.com](https://malahiteam.com)). This project would not be possible without
  his excellent design. The codec start-up settings come from his firmware.
- **Open-source code:**
  - ft8_lib (MIT), with KISS FFT (BSD)
  - TinyUSB (MIT)
  - CMSIS and the STM32H7 device headers (Apache-2.0)
  - wsprd, from WSJT-X (GPL v3): ported into the WSPR decoder
  - horusdemodlib (LGPL-2.1, used under GPL v3): ported into the Horus decoder
  - DeepCW (MIT): neural Morse model weights, repacked (third_party/deepcw)
  - HamNoise (MIT): neural noise reduction, its v2 C code and models (third_party/hamnoise);
    the radio runs its CW model, the weights as int8; HamNoise v3 (its WASM) was a teacher for the Cooee NR voice network
  - LibriSpeech (CC BY 4.0, V. Panayotov et al.): the speech the Cooee NR voice network
    was trained on (`tools/nr_train`)
  - GALENA SDR (GPL v3, by Selenium2106, a fork of Cooee SDR): the FT8 time sync on slots
    with 1-2 decodes, the idle sleep in the main loop, the RDS one-bit repair, the smoothed
    waterfall, the auto notch, the touch filter, the RDS clock time and the cubic noise-blanker fill are
    ported from it
  - DL8LDN's patches (GPL v3, issue #16): the ISM decoder (protocol layouts after rtl_433,
    GPL-2.0-or-later), USB audio buffers on the heap only while USB audio is on, the USB audio
    fill control, the audio scope's noise floor inside the filter, and the `__ror` fix for
    older toolchains
  - DejaVu fonts (Bitstream Vera licence, `ui/FONTS-LICENSE.txt`)
  - Natural Earth map data (public domain)

Versions and sources: `third_party/VERSIONS.txt`.
