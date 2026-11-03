/* codec_nau88c22.h — NAU88C22 I/Q digitiser + audio DAC, init = stock 1.10d.
 * Control: 16-bit words reg<<9 | data (board transport, bit-banged PB3/5/6).
 * Clocking: codec is I2S slave; MCLK = 256*Fs from SAI1 (Fs = 160 kHz in stock).
 * Call codec_init() AFTER the SAI is running (stock order: DMA, SAI, codec). */
#ifndef CODEC_NAU88C22_H
#define CODEC_NAU88C22_H
#include <stdint.h>
#include <stdbool.h>

void codec_write(uint8_t reg, uint16_t data);       /* board transport */
void codec_delay_ms(uint32_t ms);                   /* board */

void codec_init(void);
/* 0..63: speaker/headphone volume (0x3f = +6 dB, 0x39 = 0 dB, 0 = -57 dB) */
void codec_set_volume(uint8_t vol);
/* IQ input PGA 0..63 (0x10 = 0 dB, 0 = -12 dB stock default) */
void codec_set_iq_gain(uint8_t pga);
void codec_mute(bool on);
#endif
