# Host-side tests: build the firmware DSP/decoder sources natively and run them.
FT8 = ../third_party/ft8_lib
CC ?= cc
CFLAGS = -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -I../dsp -I../decoders -I$(FT8)
FT8_SRC = $(FT8)/ft8/constants.c $(FT8)/ft8/crc.c $(FT8)/ft8/decode.c $(FT8)/ft8/encode.c \
          $(FT8)/ft8/ldpc.c $(FT8)/ft8/message.c $(FT8)/ft8/text.c \
          $(FT8)/common/monitor.c $(FT8)/fft/kiss_fft.c $(FT8)/fft/kiss_fftr.c
FW_SRC  = ../dsp/rx_chain.c ../dsp/rds.c ../decoders/ftx_rx.c

all: test

test_input: test_input.c ../drivers/encoder.c
	$(CC) $(CFLAGS) -I../drivers $^ -o $@

test_display: test_display.c ../drivers/ili9488.c ../drivers/ft6x36.c ../ui/gfx.c ../ui/fonts_gen.c ../ui/spectrum.c ../ui/screen_bench.c ../dsp/spec_fft.c
	$(CC) $(CFLAGS) -I../drivers -I../ui $^ $(FT8)/fft/kiss_fft.c -lm -o $@

test_console: test_console.c ../ui/console.c
	$(CC) $(CFLAGS) -I../ui $^ -o $@

test_ui: test_ui.c ../ui/ui.c ../ui/gfx.c ../ui/fonts_gen.c ../ui/spectrum.c ../drivers/ili9488.c ../app/settings.c
	$(CC) $(CFLAGS) -I../drivers -I../ui -I../app $^ -lm -o $@

test_cat: test_cat.c ../app/cat.c
	$(CC) $(CFLAGS) -I../app $^ -o $@

test_settings: test_settings.c ../app/settings.c
	$(CC) $(CFLAGS) -I../app $^ -o $@

test_frontend: test_frontend.c ../drivers/frontend.c
	$(CC) $(CFLAGS) -I../drivers $^ -o $@

test_msi001: test_msi001.c ../drivers/msi001.c
	$(CC) $(CFLAGS) -I../drivers $^ -o $@

test_timesync: test_timesync.c ../decoders/utc_clock.c ../decoders/ft8_timesync.c
	$(CC) $(CFLAGS) $^ -lm -o $@
# ap_nr.c is #included by the test (gain hook for shadow filtering)
AP_SRC  = ../dsp/audio_proc.c ../dsp/noise_blanker.c $(FT8)/fft/kiss_fft.c $(FT8)/fft/kiss_fftr.c
test_audio_proc: test_audio_proc.c $(AP_SRC) ../dsp/ap_nr.c ../dsp/audio_proc.h ../dsp/noise_blanker.h
	$(CC) $(CFLAGS) test_audio_proc.c $(AP_SRC) -lm -o $@
test_ftx_chain: test_ftx_chain.c $(FW_SRC)
	$(CC) $(CFLAGS) $^ $(FT8_SRC) -lm -o $@
test_rx_modes: test_rx_modes.c ../dsp/rx_chain.c ../dsp/rds.c
	$(CC) $(CFLAGS) $^ -lm -o $@
test_cw_rx: test_cw_rx.c ../decoders/cw_rx.c
	$(CC) $(CFLAGS) $^ -lm -o $@
test_rtty_rx: test_rtty_rx.c ../decoders/rtty_rx.c
	$(CC) $(CFLAGS) $^ -lm -o $@
test: test_ui test_cat test_settings test_console test_input test_display test_frontend test_msi001 test_ftx_chain test_timesync test_audio_proc test_cw_rx test_rtty_rx test_rx_modes
	./test_cat
	./test_ui
	./test_settings
	./test_console
	./test_input
	./test_display
	./test_frontend
	./test_msi001
	./test_timesync
	./test_audio_proc
	./test_rx_modes
	./test_ftx_chain 2>/dev/null | grep -vE 'Block size|Subblock|N_FFT'
	./test_cw_rx
	./test_rtty_rx
clean:
	rm -f test_ui ui_*.ppm test_cat test_settings test_console test_input test_display bench_screen.ppm test_frontend test_ftx_chain test_timesync test_msi001 test_audio_proc test_cw_rx test_rtty_rx test_rx_modes
.PHONY: all test clean
