/* afsk_uart.h — AFSK over FM, asynchronous 8N1 bytes (main-loop side). Shared by
 * the iMet-4 (Bell 202: 1200 Bd, 1200 Hz = 1, 2200 Hz = 0) and Meteolabor SRS-C50
 * (2400 Bd, 3000 Hz = 1, 4800 Hz = 0) radiosonde decoders.
 *
 * Input: complex int16 baseband at 32 kHz (dsp/sonde_iq.c: the dial at 0 Hz,
 * passband +-10 kHz). Chain:
 *   FM discriminator (atan2 of z[n] z*[n-1]) -> audio in Hz
 *   -> DC removal (one-pole high-pass at 300 Hz: mistuning)
 *   -> two tone detectors: the audio mixed with the mark and space tones and
 *      summed over one bit (boxcar); decision value d = (|M|^2 - |S|^2) / (|M|^2 + |S|^2)
 *   -> UART: in idle (mark), a fall of d below 0 is a start-bit edge; the boxcar
 *      output crosses zero half a bit after the edge, so bit k is read at
 *      crossing + (k + 0.5) bits: start (must be 0), 8 data bits LSB first, stop
 *      (must be 1; else a framing error, and the search restarts). Each byte goes
 *      to the callback with the sample index of its start bit.
 *
 * Memory: one heap block (afsk_uart_state_size(), ~2 KB for 1200 Bd).
 * Portable C11, no platform headers. GPLv3.
 */
#ifndef AFSK_UART_H
#define AFSK_UART_H

#include <stdint.h>
#include <stddef.h>

typedef void (*afsk_byte_cb_t)(uint8_t byte, uint32_t sample, void *user);
typedef struct afsk_uart afsk_uart_t;

typedef struct {
    uint32_t bytes, framing_errors, samples;
} afsk_uart_stats_t;

/* fs: input rate (32000); baud; mark_hz = the tone for bit 1, space_hz for bit 0 */
afsk_uart_t *afsk_uart_create(float fs, float baud, float mark_hz, float space_hz, afsk_byte_cb_t cb, void *user);
void   afsk_uart_destroy(afsk_uart_t *u);
void   afsk_uart_reset(afsk_uart_t *u);
size_t afsk_uart_state_size(float fs, float baud);
void   afsk_uart_process(afsk_uart_t *u, const int16_t *iq, size_t n);
/* audio level: mean deviation of the carrier from the dial, Hz (the DC the high-pass removes) */
float  afsk_uart_freq_offset_hz(const afsk_uart_t *u);
void   afsk_uart_get_stats(const afsk_uart_t *u, afsk_uart_stats_t *st);

#endif
