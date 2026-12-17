# Malahit open-firmware package — review & corrections

Independent review of `malahit-project.tar.gz` (prior session's work), checked against the
vendor's stock recovery image `Malahit_FW_1_10d_STOCK_recovery.hex` (not included; Capstone disassembly + Unicorn
emulation of stock init routines), the published schematic text, the real UHSDR source
(github.com/df8oe/UHSDR @ dcbebe5, Nov 2021) and a real arm-none-eabi-gcc 13.2 build.
Licence/activation code was not examined (out of scope, as in the original package).

## 1. What checks out

| Claim | Result |
|---|---|
| Vector table SP `0x20020000`, reset `0x0800e99d`, `main` `0x0800e2f8` | Confirmed |
| HSE 22 MHz (`22000000` present once, `24000000` absent) | Confirmed |
| SPI1/SPI6 never referenced; SPI2 = FRAM, SPI3 = LCD | Confirmed |
| Codec control bit-banged on PB3 (SCLK) / PB5 (SDIO) / PB6 (CSB), 16-bit `reg<<9 \| data`, MSB first | Confirmed (`0x0800a100`) |
| MSI001 bit-banged on PA4/PA5/PA7, 24-bit MSB first | Confirmed (`0x0800a1b0`) |
| SAI1 config at `0x08009d2c`: 16-bit, 2 slots, 32-bit frame, FSOFF, CKSTR | Confirmed |
| Audio-out buffers `0x30023de0` / `0x30025de0`, NDTR 4096 | Confirmed |
| `make linkcheck` passes | Confirmed |

## 2. The "one unmeasured fact" is resolved: Fs = 160 kHz

- `D2CCIP1R.SAI1SEL = 001` → SAI1 kernel clock = **PLL2P** (`0x08007b06`).
- SAI1_A `MCKDIV=0, NODIV=0, OSR=0` → **Fs = PLL2P / 256**.
- PLL2 routine `0x0800786c(rate)`: DIVM2 = 11 (2 MHz ref), then per rate:

| rate | DIVN2 | DIVP2 | PLL2P | Fs |
|---|---|---|---|---|
| 100000 | 256 | 20 | 25.60 MHz | 100.000 kHz |
| 110000 | 352 | 25 | 28.16 MHz | 110.000 kHz |
| 120000 | 384 | 25 | 30.72 MHz | 120.000 kHz |
| 130000 | 416 | 25 | 33.28 MHz | 130.000 kHz |
| 140000 | 448 | 25 | 35.84 MHz | 140.000 kHz |
| 150000 | 384 | 20 | 38.40 MHz | 150.000 kHz |
| **160000** | **512** | **25** | **40.96 MHz** | **160.000 kHz** |
| other | 256 | 40 | 12.80 MHz | 50.000 kHz |

- The only caller (`0x08007e1e`) passes **`0x27100` = 160000**, and nothing else writes PLL2.
  So 1.10d runs **Fs = 160 kHz, MCLK = 40.96 MHz, BCLK = 5.12 MHz** (one scope check on PE4
  is still a good idea). Stock VCO2 is 1024 MHz, above the RM's 960 MHz limit.
- The codec runs with R7 SMPLR = 48 kHz code at this rate (see §4).

## 3. PD serial bus: the optional HF board

The 2020 main-board schematic marks PD10–PD15 **RESERVED**, but 1.10d drives an 8-bit
serial shift-register bus on **PD10 = latch/CS (active low), PD12 = data, PD13 = clock**
(`0x0800a05c`, rising-edge, MSB first), every main-loop pass (`0x0800e84e`). The bus goes
to the **optional HF board**, not to a later main board. Source: the 2019 schematics in
the radiohound/Malahit-SDR mirror (main board `Malahit_schematics_15012020.pdf`, optional
board `Optional_board/Receiver20_Optional_PCB.pdf`) and the manual (§6.4, §6.6).

**Main-board connector J7 "OPTIONAL"** (10 pins): 1 = BAT through jumper JP4 OPT_PWR;
2–9 = PD15, PD14, PD13, PD12, PD11, PD10, PD9, PD8; 10 = GND.

**Optional board:**
- 74HC595 shift register (595DIN, 595CLK, 595LE). Outputs: QA = BPFE21, QB = BPFE22
  (V1, V2 of output switch D6); QC = BPFE11, QD = BPFE12 (V1, V2 of input switch D5);
  QE = ATT_LE, QF = ATT_CLK, QG = ATT_DATA; QH not connected.
- Two PE42641 switches select one of four LF filters. PE42641 truth table (V2,V1):
  00 → RF1, 10 → RF2, 01 → RF3, 11 → RF4.
  D5 (input): RF1 = 1.5–4.5 MHz, RF2 = 0.5–1.5 MHz, RF3 = HPF 4.5 MHz, RF4 = LPF 500 kHz.
  D6 (output): RF1 = HPF 4.5 MHz, RF2 = LPF 500 kHz, RF3 = 1.5–4.5 MHz, RF4 = 0.5–1.5 MHz.
- PE4312 step attenuator: 6 bits, 0.5 dB steps, serial mode (P/S tied high), LE/CLK/DATA
  from the 595. So word = dB × 2 is right; the manual's 0–30 dB in 1 dB steps fits.
- Latching relay K1 (HFD2/003-S-L2), set and reset coils on REL_S_ON and REL_R_ON:
  direct 50 Ω antenna path or a Hi-Z buffer (2SK544 JFET follower, TC4-1+ transformer).
  This is the manual's "SW antenna: 50 Ohm / Hi-Z" (below 50 MHz only).
- LD3985 3.3 V regulator, enabled by Vext_ON.

**Bit offset:** stock byte bit n lands on 595 output n−1 (bit 1 = QA … bit 7 = QG).
With that offset all four LF preselector codes select the matching filter on both
D5 and D6, set from the tuned frequency (`0x080076f0`, field mask `0x1e`):

| Tuned frequency | Byte | Filter |
|---|---|---|
| ≤ 540 kHz | `0x1c` | LPF 500 kHz |
| 540 kHz – 1.5 MHz | `0x16` | 0.5–1.5 MHz |
| 1.5 – 4.5 MHz | `0x02` | 1.5–4.5 MHz |
| > 4.5 MHz | `0x08` | HPF 4.5 MHz |

(Stock 1.10b moved the LPF switch point from 500 to 540 kHz.) Bits 5/6/7 bit-bang the
6-bit attenuator word (`0x0800776c`): bit 5 = LE (idles high, stock `0x20`), bit 6 = CLK,
bit 7 = DATA. The open firmware copies stock byte for byte, so it needs no change.

**The owner's radio most likely has no optional board**, which explains why the
attenuator and LF preselector have no effect (§14.y).

**Vext_ON, REL_S_ON, REL_R_ON (found 2026-12-18).** Known: PD10 = 595LE,
PD12 = 595DIN, PD13 = 595CLK; from the 1.10c changelog, PD15 = input selecting one-press
or three-press power-on (open = one, grounded = three) and PD14 = switched output for
user equipment (stock drives it from a settings byte at `0x08007958`). The other three:
- `0x08009308` makes PD8, PD9 and PD11 outputs, all low; `0x0800937a` then sets
  **PD9 high and leaves it: Vext_ON**.
- `0x080093a8` (Hi-Z): PD11 high, PD8 low, 10 ms, PD11 low. `0x080093dc` (50 Ω):
  PD8 high, PD11 low, 10 ms, PD8 low. So **PD11 = Hi-Z coil, PD8 = 50 Ω coil**.
  `0x08009410` keeps the last state at `0x20001adc` and pulses only on a change; that
  word starts at 0xFFFF (.data), so the first call always pulses.
- Main loop `0x0800e746`: `relay(freq <= 50 MHz ? settings[12] : 0)`. Settings byte 12
  is "SW antenna" (the menu at `0x0801ac86` shows "Hi-Z" when it is 1). Above 50 MHz the
  relay is always on 50 Ω.

The open firmware copies all three (`hal/board.c`, `fe_set_antenna()` in
`drivers/frontend.c`). Before this the relay was never driven; a radio with the HF board was deaf on every band
(issue #7). Confirmed 2026-12-17: with the relay driven (41299fd) the tester's radio
receives (WFM stereo with RDS at 91 MHz).

## 4. Stock codec init (recovered by emulating `0x080091e0`)

Order in stock: DMA → SAI enabled (MCLK running) → codec init → 300 ms.

```
R0 =1FF reset          R49=006 SPKBOOST|TSEN    R1 =10D (+DCBUFEN)
R2 =1BF ADC+PGA+BST+HP R3 =06F                  R4 =010 I2S 16-bit
R6 =000 slave/MCLK     R7 =000 (48k code)       R10=000
R14=108                R43=010 speaker BTL invert
R9 =050  R13=0DE  jack-detect speaker/headphone switching
R50=001  R51=001       R44=033
R45=180  R46=180  PGA gain 0 = -12 dB, ZC, update
R65=114  (vendor reg)
R52/53/55/54 = 180 (min) ... later 1BF
R11=1FF R12=1FF (DAC 0 dB)  R15=1FF R16=1FF (ADC 0 dB)
R47/R48 not written (reset default)
```

### Bugs in `drivers/codec_nau88c22.c` (same file in both trees)

1. **R2 = 0x1B3 leaves both input PGAs powered off** (bits 2/3); the I/Q has no path.
   Stock 0x1BF. *Critical.*
2. **R45/R46 = 0x13F = +35.25 dB PGA** (comment says ~0 dB); stock is −12 dB, so this is
   47 dB hotter. **R47/R48 = 0x100 adds +20 dB boost** (comment says 0 dB); stock leaves
   the reset default.
3. Missing **R43 = 0x010** (BTL speaker invert); a mono speaker on LSPK/RSPK may be near
   silent. Missing R49, R9/R13 (jack detect), R65, R1 bit 8, and R11/R12/R15/R16.
4. The scaffold calls `codec_init()` before the SAI is running; stock starts MCLK first.

**Fix:** replace the hand-written init with the stock table above.

## 5. SAI / DMA: scaffold vs stock

| Item | Stock | Scaffold | |
|---|---|---|---|
| Block B mode | `MODE=11` slave RX, **`SYNCEN=01`** (sync to A) | `MODE=01` master RX, no sync | **bug:** B must be a synchronous slave |
| TX DMA | DMA2 **Stream1**, DMAMUX ch9 = 87, DBM, no IRQ | Stream1 but **ch8 = 87** | **bug** |
| RX DMA | DMA2 **Stream5**, DMAMUX ch13 = 88, DBM, TC IRQ only | Stream0, **ch9 = 88** | **bug:** mux channels swapped vs streams (Stream0 = ch8, Stream1 = ch9) |
| RX buffers | **`0x30027de0` / `0x30029de0`** (double) | — | the doc lists only one |
| HT IRQ | off | HTIE on, ISR treats HT as buffer done | **bug:** processes or overwrites the live half |
| TCXO | HSEON, then HSEBYP written after HSERDY (no effect) | HSEON | leave as is; stock effectively uses oscillator mode |

## 6. Clock (`src/system_clock.c`)

Stock PLL1: **DIVM1 = 11, DIVN1 = 480, DIVP1 = 2** (VCO 960 MHz), Q = 8, R = 2, wide VCO,
RGE = 2–4 MHz. The scaffold uses DIVN1 = 240 / DIVP1 = 1; DIVP1 = 1 is not a permitted
PLL1 P divider on H743. Copy stock. Add PLL2 (M = 11, N = 512, P = 25) and SAI1SEL = PLL2P.
Stock USB uses HSI48 (`D2CCIP2R.USBSEL = 11`).

**Rev Y silicon:** stock 1.0f runs rev Y at 465 MHz. The open firmware uses 400 MHz,
ST's limit for rev Y, and 480 MHz on rev V.

**TCXO:** X1 is a 22 MHz TCXO (22 / 11 = 2 MHz PLL reference). Its output drives both
PH0 (HSE) and REF_CLK_MSI001, the tuner's reference. Its EN pin is not connected (always
on); it is powered from 3.3 V through ferrite L27. So if the TCXO fails, the tuner has no
reference and nothing is received: the HSI fallback in `hal/clock.c` keeps only the CPU,
display, USB and console running (DFU and diagnostics).

## 7. Band filters (`PE10–PE15`) are encoded, not one-hot (confirmed by the schematic)

Stock `0x08007eb4` (exact thresholds by emulated sweep; bits shown PE15..PE10):

| f | PE15..PE10 |
|---|---|
| < 12 MHz | `010100` |
| 12 – 27 MHz | `001100` |
| 27 – 60 MHz | `110000` |
| 60 – 120 MHz | `001000` |
| 120 – 250 MHz | `001011` |
| 250 MHz – 1 GHz | `001001` |
| ≥ 1 GHz | `001010` |

**Schematic check** (2019 main board): PE10 = BPF1 … PE15 = BPF6 drive three PE42641
switches (truth table in §3).
- D3 takes RF_IN; V2 = BPF3, V1 = BPF4: RF1 = 30–60 MHz, RF2 = 0–12 MHz, RF3 = VHF,
  RF4 = 12–30 MHz.
- D6 takes VHF; V2 = BPF1, V1 = BPF2: RF1 = VHF1 (50–120 MHz), RF2 = B45 (250–1000 MHz),
  RF3 = LBAND (> 1 GHz), RF4 = VHF2 (120–250 MHz).
- D4 feeds HF to the MSI001 SW input; V2 = BPF5, V1 = BPF6: RF1 = 12–30 MHz,
  RF2 = 0–12 MHz, RF4 = 30–60 MHz.

All seven rows of the table select the right filter. Front end: ANT → PE4259 → BGA614
preamp or bypass → PE4259 → RF_IN; both PE4259 switches follow the PREAMP net (PE0),
which also switches 5V_PREAMP through Q3/Q7.
`board_set_band_filter()` ("exactly one high") and the `osc_msi001.c` edges
(12/30/60/120/250) are wrong. Use this table. PE0 (preamp) is set from the tune struct.

## 8. MSI001 driver vs stock

The "0 Hz error" test only round-trips the driver's own math, so it isn't validation.
Stock differs:

- Init: stock writes `063000, 014001, 201982, 000003, 000004, 000205, 1F4286, 023E10,
  014001`. The driver writes `0x0E, 0x03` (Linux values). Stock **reg6 = 0x1F4286** vs
  Linux 0x3FFFF6.
- **IF bandwidth code 0 (200 kHz)** in stock; the driver hard-codes 600 kHz. With Fs = 160 kHz,
  200 kHz is the right choice.
- Stock first band edge is **< 60 MHz** with div 16 and a **132 MHz (6 × F_REF)** constant.
  The driver uses ≤ 50 MHz and f_if1 = 5 × F_REF = 110 MHz. Verify which is right on a
  signal generator.
- Stock reg0 sets bits 17/18 differently from Linux's `2<<17`.
- Stock latch idles **low** and pulses high after 24 bits. The driver idles high; it's
  probably equivalent but differs from stock.
- Stale comments in `msi001.h` ("not yet pinned", 24 MHz) and `msi001.c` ("96 MHz with
  24 MHz ref").

## 9. UHSDR port: blocking issues

1. **UHSDR hard-codes `IQ_SAMPLE_RATE 48000` / `AUDIO_SAMPLE_RATE 48000`** ("for now:
   These are fixed") and `IQ_INTERRUPT_FREQ 1500`. The Malahit runs 160 kHz. Options:
   - run the SAI at 48 kHz: PLL2 with FRACN for 12.288 MHz. This loses the stock ~160 kHz
     span, which conflicts with "keep every stock feature";
   - or do a substantial DSP rework of a dormant codebase (last commit Nov 2021).
   The roadmap's "days–2 weeks" estimate doesn't account for this.
2. **No usable LCD driver.** UHSDR has ILI9486 *parallel* only; its SPI drivers are
   ILI932x (HY28) and RPi-SPI. ILI9488 over SPI needs 18-bit (RGB666) pixels, so a new
   driver is required.
3. Config macros **`CODEC_AUDIO_FREQ`, `IQ_SWAP_DEFAULT`, `RX_ONLY`, `USE_TX`,
   `CODEC_SAI`, `POWER_HOLD` don't exist in UHSDR**; those lines do nothing.
4. `osc_msi001.c` won't link as shipped: `uhsdr-port/drivers/` has no `msi001_write24`
   / `msi001_gpio_init` (the transport file exists only in the scaffold), and it includes
   the scaffold's `board.h`.
5. The `OscillatorInterface_t` and `Codec_*` signatures match UHSDR. The `Osc_Init()`
   patch point is correct.
6. Neither the PD-bus preselector/attenuator (§3) nor the encoded BPF table (§7) is
   handled.

## 10. Scaffold build / DSP issues (verified with arm-none-eabi-gcc 13.2 + ST CMSIS)

- **Doesn't link:** `drivers/msi001_transport_example.c` is missing from `Makefile` `SRC`.
  `dsp/ft8_rx.c` fails to compile because `DECIM_BLOCK` is defined only in `decimate.c`.
  With those two fixed (and the decimator stubbed), everything links (5.3 KB text).
- `RCC_AHB1ENR_USB1OTGHSEN`: the PA11/PA12 port is **USB2 OTG_FS** (`USB2OTGFSEN`).
- **`utc_clock.c`: `SLEW_STEP_MS = 2` per 1 ms tick.** While slewing, the clock runs at 3×,
  or **backwards** for negative corrections (t + 1 − 2). Backwards phase trips
  `phase < s_last_phase` in `ft8_rx_poll()` and fakes a new window. Use about 1 ms per
  N ticks. Also: non-atomic `+=` from main, and torn 64-bit reads.
- **`DECIM_M = CODEC_FS/12000`** becomes 13 at 160 kHz (silently wrong). Decimate
  160 kHz → 16 kHz (÷10) and run ft8_lib at `sample_rate = 16000`, or resample.
  The tap ring holds 0.1 s at 160 kHz, not 0.34 s.
- **The scaffold taps the RX IQ buffer's left channel (= Q only) into FT8.** Without
  complex demod to USB, the sidebands fold. Tap demodulated audio, or mix I/Q first.
- FT8 DT: current ft8_lib candidates use `time_offset` (symbols) + `time_sub`. WSJT-X DT
  is relative to the nominal 0.5 s start. As written, the median would push the clock
  about 0.5 s off.

## 11. Recovery image caveats

`Malahit_FW_1_10d_STOCK_recovery.hex` has, besides code (`0x08000000–0x080b1fa4`):
- a **32 KB zero segment at `0x30023de0`** (RAM DMA buffers emitted into the hex), which
  DFU/ST-Link programming may reject;
- a **12-byte record at `0x080E0000`** (separate flash sector), probably device-specific.

Before any flash: **read out the whole 2 MB flash with ST-Link on J2** as the real backup,
and test restoring from it. Don't rely on the .hex as-is.

## Suggested next steps (revised)

1. Decide the base. UHSDR's fixed 48 kHz and missing ILI9488/cap-touch support make it
   much less of a shortcut than the roadmap says. Compare with HFTRX (also H7) or the
   scaffold.
2. Apply the codec table (§4), SAI/DMA corrections (§5), clocks (§6), BPF + PD-bus
   front-end (§3, §7) and MSI001 stock values (§8). These come straight from stock.
3. Back up full flash via SWD, then bench: Fs on PE4 (expect 160 kHz), then tune a
   known carrier.

## 12. Display, touch, input (added with the display milestone)

All recovered from stock 1.10d and enforced by host tests and `make smoke`.

- **LCD ILI9488** (init 0x0801cbf8): reset 520 ms settle, RST high 5 ms / low 20 ms / high 150 ms;
  16-command sequence (gamma E0/E1, `0E 0E`, C0 17 15, C1 41, C5 00 12 80, **36 28**, **3A 66**,
  B0 81, B1 A0 1F, B4 02, B6 02 02, E9 00, F7 A9 51 2C 82, 11 +120 ms, 29 +120 ms).
  18 bpp (3 bytes/pixel). Stock keeps a 480×320×3 = 450 KB frame buffer in AXI-SRAM.
- **SPI3** (0x0801cb0a): CFG1 0x8007 (8-bit, TXDMAEN, MBR /2), CFG2 0x17400000 (master, mode 3,
  SSM, SSIOP); SPI123SEL = pll1_q (120 MHz) by default -> 60 MHz SCK (per_ck optional).
  Cmd/data via PD0 (DC), PA15 (CS). Pixels: DMA1 Stream2, DMAMUX1 ch2 = 62 (SPI3_TX).
- **Backlight** (0x08009880): TIM4 CH3 on PB8 (AF2), PSC 2, ARR 1279 (62.5 kHz), CCR3 639 at
  power-on; brightness = percent × 1279 / 100.
- **Touch: FocalTech FT6236 / FT6336U**, I2C3 7-bit address 0x38 (PA8 SCL, PC9 SDA, AF4),
  TIMINGR 0x40912732; RST PC7 (high, low 20 ms, high, 300 ms); INT PC8 input with pull-up.
  Chip ID register 0xA3 must be 0x36 or 0x64. Init writes 86=01 87=02 89=1E 88=04 A5=01 A4=00.
  Poll (0x08020488): INT high -> no touch; reg 02 = points (1..2); screen x = panel Y (regs 05/06),
  screen y = 320 − panel X (regs 03/04); a coordinate only moves if it changes by > 5 px;
  valid if 1 ≤ x ≤ 478 and 1 ≤ y ≤ 318.
- **Encoders** (0x0800f778, handlers 0x08010470/0x080104a4/0x0800f990/0x0800f9c0):
  ENC1 PC0/PC1 (EXTI0/1), ENC2 PC2/PC3 (EXTI2/3), pull-ups, both edges, SYSCFG port C.
  Decode `count += TABLE[prev*4+new]`, TABLE (0x0803ef24) = 0,-1,1,0, 1,0,0,-1, -1,0,0,1,
  0,1,-1,0; sign flipped by the reverse flags at 0x2001f034 (bit0 ENC1, bit1 ENC2).
  A periodic consumer (0x0800f9f0) adds 2×count to the position and keeps a 4-slot sum of
  |count| (speed, for acceleration).
- **Buttons:** ENC_BUT = PA1 (read low at boot: 0x08007a34). **PC13 = WAKEUP net from SW3
  (power button)**, not in the original pin map; stock runs its FRAM settings save
  (0x080113c8) when it reads high, and checks PA1 + PC13 together (both-buttons reset).

## 13. Stock USB, seen from the host (live radio on stock firmware, 2026-12-11)
Observed on the owner's radio over USB (`lsusb -v` and read-only CAT queries), not yet
traced to stock addresses. Unverified against the image until then.
- **Device:** VID:PID `ffff:0737`, bcdDevice 1.06, manufacturer "MicroGenSF", product
  "Malahit reciever" (stock spelling). The serial-number string is not printable text.
- **10 interfaces:** two CDC ACM ports (IF0/1, IF2/3) + three USB Audio class 1 functions.
- **CDC port 1 (IF0/1, Linux `ttyACM0`) = Kenwood TS-480 CAT.** Silent until queried.
  `ID;` -> `ID020;` (TS-480). `FA;` -> `FA00145825000;`. `MD;` -> `MD4;` (FM).
  `IF;` -> `IF00145825000     +00000000004000000 ;` (38 chars, exact TS-480 IF layout).
- **CDC port 2 (IF2/3, `ttyACM1`):** no unsolicited data in 2 s, and no answer to
  `ID; FA; IF; MD;` at 115200. Purpose unknown.
- **Audio (Radio Receiver terminal 0x0710 -> USB Streaming):**
  | IF | Direction | EP | Channels | Rate | Likely use |
  |---|---|---|---|---|---|
  | 5 | IN  | 0x81 | 1 | 40 kHz  | demodulated audio |
  | 7 | IN  | 0x82 | 2 | 160 kHz | raw I/Q (matches Fs = 160 kHz, §2) |
  | 9 | OUT | 0x01 | 1 | 40 kHz  | audio to the radio (purpose unknown) |
  All 16-bit (2-byte subframes), one fixed rate each, alt setting 1 = streaming.

## 14. USB DFU entry and USB pins (disassembly of 1.10d)
- **Boot-time DFU test, before the clock set-up:** `0x080092fc` makes PC6 and PE1
  outputs (literals GPIOC `0x58020800`, GPIOE `0x58021000`); `0x080093a0` sets PC6
  (3V3_ON power hold) and PD9 high, then waits ~250 ms (`0x08002cfc`, argument 250);
  `0x080093c8` sets PE1 (Vspk_ON, speaker amplifier) high; `0x08007a34` makes PA1
  (GPIOA `0x58020000`) an input, no pull configured, and reads it once. **Low -> `0x0800e2ac`**: cpsid, SysTick CTRL = 0, RCC de-init
  (`0x08001830`), NVIC ICER/ICPR[0..4] = 0xffffffff, cpsie, MSP = *(0x1FF09800), jump to
  *(0x1FF09804): the STM32H7 ROM bootloader (USB DFU on PA11/PA12, `0483:df11`).
  The manual's gesture is "hold the volume encoder while switching on", so the PA1
  switch is (per the manual) the volume encoder's. Bench: confirm.
- PD9 is `RESERVED_PD9` on the main-board schematic: pin 8 of the optional-board
  connector J7 (§3). Possibly Vext_ON (the optional board's regulator enable); not
  checked. The open firmware sets it high at boot too, as stock does (from 2026-12-17;
  before that it left PD9 alone, and a user with the board reported a deaf radio).
- **USB device hardware** (MSP init `0x0800c78c`, pins `0x0800a87c`): PWR_CR3.USB33DEN,
  RCC_AHB1ENR.USB2OTGFSEN (bit 27), PA11/PA12 alternate function 10, very-high speed;
  OTG_FS IRQ 101 at NVIC priority 1. A second branch handles USB1_OTG_HS
  (`0x40040000`, AHB1ENR bits 25/26), not used by the board's single connector.
- **Owner's radio (2026-12-11):** DFU entry by the knob works; the ROM bootloader lists
  `@Internal Flash /0x08000000/16*128Kg` and `@Option Bytes /0x5200201C`, and the
  flash reads back over DFU (no read-out protection). The radio runs a different
  (reseller-modified, probably 1.10c-based) build, not this 1.10d image: same strings
  and USB layout, code at shifted addresses. Addresses in this document are 1.10d's.
- **PE1 (Vspk_ON):** high at boot (`0x080093c8`), cleared at `0x08009a4e`, set again
  at `0x08009854` followed by a 100 ms wait: high = amplifier on, as the open
  firmware drives it. Callers of the last two not traced yet.

### 14.x Knob buttons and audio output (bench 2026-12-12)
- Knob buttons are a resistor ladder on PA1 read by ADC1 channel 17 (stock init
  0x080095b0, read 0x08009700, decode 0x08009748: 20000..23000 -> 2,
  37000..41000 -> 1, 10000..19000 -> 3). Measured on the owner's radio: idle ~790,
  tuning knob 39199 (code 1), volume knob 20887 (code 2), both 17134 (code 3).
  Reproduced with stock's ADC settings (CFGR2 0x004000C1, SMP 7, CKMODE 3, BOOST 01).
- Audio output: stock's selector 0x08008ffc writes codec R13 = n<<4|n (0x011
  headphones, 0x022 speaker, 0x033 both) after init (R13 = 0x0DE, R9 = 0x050).
  On the owner's radio the codec jack-sense input never changes, so the init value
  left the speaker silent; the selector alone gives correct output (bench-verified).

### 14.y Tuner gain flags, preamp and attenuator (emulation + bench 2026-12-12)
Stock tune 0x08008430, emulated with each tune-struct byte set (vectors in
host/test_msi001.c):
- byte 15 = IF gain -> reg1 = 1 | (59 - g) << 4.
- byte 8 "LNA/MIX1 GR": f <= 59.999999 MHz -> reg1 |= 0xC00 (bits 10-11, first mixer of
  the AM/up-conversion path, S-meter -24 dB); above -> reg1 |= 0x2000 (LNA). The open
  driver had used bit 13 at all frequencies, which did nothing on MW/HF.
- S-meter correction for byte 8 depends on the tuned frequency (0x08008668..0x0800871e,
  range checks on tune-struct +0 against literals 59999999 / 129999999 / 749999999 /
  1000000000): -24 dB below 250 MHz (three checks: <60, 60-120, 120-250 MHz),
  -7 dB 250 MHz-1 GHz, -4.5 dB 1-2 GHz. The open firmware applies the same values.
- LO = dial + tune-struct +0x30 (u32, Hz), then the F-correct term (0x0800860c: `ldr r3,
  [r4, #48]; adds r3, r5, r3`; tune struct at 0x2000013c, its only caller 0x0800e8f0).
  +0x30 is 0 in stock's initialised data (copied by the C start-up at 0x0800e9a8). A
  static search found no other writer (no store at #48 through the struct literal, no
  #364 through 0x20000000; the two #364 stores use 0x200030f0), and a Unicorn boot into
  the main loop leaves it at 0. So stock most likely tunes the LO to the dial frequency
  (signal at 0 Hz in the I/Q). Not checked: indirect writes (e.g. a settings copy). The
  open firmware keeps its fixed 12 kHz shift (0 for WFM), which keeps the wanted signal
  off the DC spike.
- byte 9 "MIX/MIX2 GR": reg1 |= 0x1000 (S-meter -19 dB). byte 11: reg1 |= 0x14000
  (purpose unknown, not used).
- byte 14 -> PE0 (GPIOE ODR bit 0): the "PREAMP" / "built-in UHF" switch (Russian УВЧ =
  RF amplifier).
- The PD shift-register byte is touched only by the LF preselector (0x080076f0) and the
  attenuator (0x0800776c); no antenna-select bit was found there. The manual says the
  attenuator and the SW antenna select need the optional HF board.

Bench, 14.074 MHz, owner's HF antenna, IF gain 30, 90 s (6 FT8 cycles) per setting:

| Setting | I/Q rms | Clipped samples | FT8 decodes | Median SNR |
|---|---|---|---|---|
| Baseline | 4402 | 0 | 37 | -7 |
| LNA/MIX1 GR on | 302 (-23 dB) | 0 | 43 | -7 |
| Preamp on, IF gain 18 | 9354 | 11748 | 37 | -7 |
| Baseline again | 5250 | 50 | 43 | -10 |

Attenuator 0/10/20 dB: no change at 774 kHz or 14 MHz. The attenuator, LF preselector
and SW antenna select are on the optional HF board (§3), which the owner's radio most
likely does not have.

## 15. FRAM, RTC, battery (bench 2026-12-12, open firmware on the owner's radio)
- **FRAM = FM25W256 (32 KB):** addresses wrap at 0x8000 (0x8000 reads as 0x0000).
  It does not answer RDID (0x9F reads `ffffffff`), as expected for this part.
- **SPI2 set-up:** stock's CFG2 has SSM | SSIOP. With SSIOP (SS active high), CR1.SSI
  must stay **0**. SSI = 1 asserts the internal SS on a master, which raises a mode
  fault and clears SPE. That was our first bench result: "FRAM not answering".
- **Stock's use of the FRAM** (console `framscan` after years of stock use, only
  checking whether each block is blank; the contents were not analysed):
  data in 0x0000–0x0C7F and 0x7000–0x7FFF, and 0x1000–0x6FFF all 0xFF. The open
  firmware keeps its own 1 KB record at **0x4000** (magic "MLH1" + CRC32) and never
  writes while that area holds anything that is not its own.
- **RTC:** the LSE crystal is fitted and runs. The time survives a reboot (error
  0.3 s, from the seconds resolution) and power cycles (backup battery).
- **Battery (PA0, ADC1 ch16):** the divider is 1:2, confirmed by the schematic: PA0
  (ADC_IN) is at the junction of R36 (10 kΩ from BAT) and R34 (10 kΩ to GND), with C78
  = 100 nF. Raw ~42300 of 65535 with the charger connected = 4.26 V, a charged Li-ion.
- **Local AM overload:** 774 kHz (a 50 kW station near the owner) drives the codec
  to full scale at IF gain 30 even with LNA/MIX1 GR on. IF gain 6–10 dB is clean.
