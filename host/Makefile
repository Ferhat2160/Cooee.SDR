# Host-side tests: build the firmware DSP/decoder sources natively and run them.
FT8 = ../third_party/ft8_lib
CC ?= cc
CFLAGS = -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -I../dsp -I../decoders -I$(FT8)
FT8_SRC = $(FT8)/ft8/constants.c $(FT8)/ft8/crc.c $(FT8)/ft8/decode.c $(FT8)/ft8/encode.c \
          $(FT8)/ft8/ldpc.c $(FT8)/ft8/message.c $(FT8)/ft8/text.c \
          $(FT8)/common/monitor.c $(FT8)/fft/kiss_fft.c $(FT8)/fft/kiss_fftr.c
FTX_SRC = ../decoders/ftx_rx.c ../decoders/ftx_dec.c ../decoders/ftx_bb.c
FW_SRC  = ../dsp/rx_chain.c $(FTX_SRC)

all: test

test_input: test_input.c ../drivers/encoder.c
	$(CC) $(CFLAGS) -I../drivers $^ -o $@

test_display: test_display.c ../drivers/ili9488.c ../drivers/ft6x36.c ../ui/gfx.c ../ui/fonts_gen.c ../ui/spectrum.c ../ui/screen_bench.c ../dsp/spec_fft.c
	$(CC) $(CFLAGS) -I../drivers -I../ui $^ $(FT8)/fft/kiss_fft.c -lm -o $@

test_console: test_console.c ../ui/console.c
	$(CC) $(CFLAGS) -I../ui $^ -o $@

test_frontend: test_frontend.c ../drivers/frontend.c
	$(CC) $(CFLAGS) -I../drivers $^ -o $@

test_msi001: test_msi001.c ../drivers/msi001.c
	$(CC) $(CFLAGS) -I../drivers $^ -o $@

test_timesync: test_timesync.c ../decoders/utc_clock.c ../decoders/ft8_timesync.c
	$(CC) $(CFLAGS) $^ -lm -o $@
test_ftx_chain: test_ftx_chain.c $(FW_SRC)
	$(CC) $(CFLAGS) $^ $(FT8_SRC) -lm -o $@
test_ftx_sens: test_ftx_sens.c ftx_rx_v0.c $(FTX_SRC)
	$(CC) $(CFLAGS) -DFTX_RX_PROFILE $^ $(FT8_SRC) -lm -o $@
test: test_console test_input test_display test_frontend test_msi001 test_ftx_chain test_ftx_sens test_timesync
	./test_console
	./test_input
	./test_display
	./test_frontend
	./test_msi001
	./test_timesync
	./test_ftx_chain 2>/dev/null | grep -vE 'Block size|Subblock|N_FFT'
	./test_ftx_sens 2>/dev/null | grep -vE 'Block size|Subblock|N_FFT'
# Cortex-M7 instruction counts of a decode (new vs old receiver) in Unicorn;
# needs arm-none-eabi-gcc and python unicorn. Not part of `make test`. Single-
# precision FPU (Unicorn has no FP64 VFP): the few double operations are
# counted as soft-float, slightly more than on the real fpv5-d16.
PYTHON ?= $(if $(wildcard $(HOME)/venv/bin/python),$(HOME)/venv/bin/python,python3)
M7FLAGS = -mcpu=cortex-m7 -mthumb -mfpu=fpv5-sp-d16 -mfloat-abi=hard -O2 -std=gnu11 -fsingle-precision-constant \
          -ffunction-sections -fdata-sections -I../decoders -I$(FT8)
m7bench/bench.elf: m7bench/bench.c m7bench/bench.ld ftx_rx_v0.c $(FTX_SRC)
	arm-none-eabi-gcc $(M7FLAGS) m7bench/bench.c ftx_rx_v0.c $(FTX_SRC) $(FT8_SRC) -T m7bench/bench.ld \
	  -nostartfiles --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -lm -o $@
	arm-none-eabi-objcopy -O binary -R .bss $@ m7bench/bench.bin
m7bench: m7bench/bench.elf test_ftx_sens
	./test_ftx_sens dump m7bench/ft8_crowd.f32 ft8 crowd > /dev/null
	./test_ftx_sens dump m7bench/ft4_crowd.f32 ft4 crowd > /dev/null
	$(PYTHON) m7bench/m7bench.py m7bench/bench.elf m7bench/bench.bin m7bench/ft8_crowd.f32 ft8
	$(PYTHON) m7bench/m7bench.py m7bench/bench.elf m7bench/bench.bin m7bench/ft4_crowd.f32 ft4
clean:
	rm -f m7bench/bench.elf m7bench/bench.bin m7bench/*.f32
	rm -f test_console test_input test_display bench_screen.ppm test_frontend test_ftx_chain test_ftx_sens test_timesync test_msi001
.PHONY: all test clean m7bench
