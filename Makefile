# Malahit open firmware — target build (arm-none-eabi-gcc 13+).
#   make            -> build/malahit.elf / .bin / .hex
#   make test       -> host tests (DSP, decoders, drivers vs stock golden vectors)
#   make flash-swd  -> ST-Link on J2 (OpenOCD)      make flash-dfu -> BOOT0/JP1
TARGET  = malahit
# make smoke needs python unicorn: use ~/venv if present, else python3
PYTHON ?= $(if $(wildcard $(HOME)/venv/bin/python),$(HOME)/venv/bin/python,python3)
BUILD   = build
CROSS   = arm-none-eabi-
CC      = $(CROSS)gcc
OBJCOPY = $(CROSS)objcopy
SIZE    = $(CROSS)size
TP      = third_party
FT8     = $(TP)/ft8_lib

FPU    ?= fpv5-d16
MCU     = -mcpu=cortex-m7 -mthumb -mfpu=$(FPU) -mfloat-abi=hard
DEFS    = -DSTM32H743xx '-DGFX_DMA_SECTION=__attribute__((section(".d2_dma")))' '-DBULK_RAM_SECTION=__attribute__((section(".d2_ram")))' $(EXTRA_DEFS)
INC     = -Iapp -Ihal -Idrivers -Idsp -Idecoders -Iui -I$(FT8) \
          -I$(TP)/CMSIS_5/CMSIS/Core/Include -I$(TP)/cmsis_device_h7/Include
CFLAGS  = $(MCU) $(DEFS) $(INC) -std=gnu11 -O2 -g3 -Wall -Wextra -Wno-unused-parameter \
          -ffunction-sections -fdata-sections -fsingle-precision-constant -MMD -MP
LDFLAGS = $(MCU) -T linker/STM32H743VITx_FLASH.ld -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(TARGET).map \
          -specs=nano.specs -u _printf_float -Wl,--print-memory-usage

SRC = $(wildcard app/*.c hal/*.c drivers/*.c decoders/*.c ui/*.c) dsp/rx_chain.c dsp/audio_out.c dsp/spec_fft.c \
      $(FT8)/ft8/constants.c $(FT8)/ft8/crc.c $(FT8)/ft8/decode.c $(FT8)/ft8/encode.c \
      $(FT8)/ft8/ldpc.c $(FT8)/ft8/message.c $(FT8)/ft8/text.c \
      $(FT8)/common/monitor.c $(FT8)/fft/kiss_fft.c $(FT8)/fft/kiss_fftr.c \
      $(TP)/cmsis_device_h7/Source/Templates/system_stm32h7xx.c
ASM = $(TP)/cmsis_device_h7/Source/Templates/gcc/startup_stm32h743xx.s
OBJ = $(addprefix $(BUILD)/,$(SRC:.c=.o)) $(addprefix $(BUILD)/,$(ASM:.s=.o))

all: $(BUILD)/$(TARGET).bin $(BUILD)/$(TARGET).hex

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/%.o: %.s
	@mkdir -p $(dir $@)
	$(CC) $(MCU) -c $< -o $@
$(BUILD)/$(TARGET).elf: $(OBJ) linker/STM32H743VITx_FLASH.ld
	$(CC) $(LDFLAGS) $(OBJ) -lm -o $@
	$(SIZE) $@
$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@
$(BUILD)/$(TARGET).hex: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

test:
	$(MAKE) -C host test

# boot the firmware in Unicorn and compare its hardware setup with stock 1.10d
# (single-precision FPU variant: the emulator core lacks double-precision VFP)
smoke:
	$(MAKE) BUILD=build-smoke FPU=fpv5-sp-d16 all
	$(PYTHON) tools/fw_smoke.py build-smoke/$(TARGET).elf build-smoke/$(TARGET).bin

filters:
	python3 tools/design_filters.py > dsp/filters_gen.h

flash-swd: $(BUILD)/$(TARGET).elf
	openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "program $< verify reset exit"
flash-dfu: $(BUILD)/$(TARGET).bin
	dfu-util -a 0 -s 0x08000000:leave -D $<
rtt:
	openocd -f interface/stlink.cfg -f target/stm32h7x.cfg \
	  -c "init; rtt setup 0x20000000 0x20000 \"SEGGER RTT\"; rtt start; rtt server start 9090 0"

clean:
	rm -rf $(BUILD) build-smoke
	$(MAKE) -C host clean
-include $(OBJ:.o=.d)
.PHONY: all smoke test filters flash-swd flash-dfu rtt clean
