/* ism_rx.h — OOK decoder for the 433.92 MHz ISM band (main-loop side).
 *
 * Input: complex int16 baseband at 32 kHz (dsp/sonde_iq.c: the dial frequency at 0 Hz,
 * passband +-10 kHz). Chain:
 *   envelope |z| (max + min / 2), low-passed ->
 *   adaptive slicer (noise floor from the gaps, peak from the pulses, two thresholds)
 *   -> pulse train (mark / space widths in samples, 31 us at 32 kHz) ->
 *   packet = a train ended by a gap of 15 ms ->
 *   protocol decoders on the rows of the train (split at the protocol's gap):
 *     Nexus / FreeTec NC-7345 / TFA 30.3209 (PPM, 36 bit, 3 equal rows; temp + humidity)
 *     Prologue / FreeTec NC-7104 / ThermoPro TX-2 (PPM, 36 bit, 3 equal rows)
 *     Acurite 609TXC (PPM, 40 bit, checksum, 2 equal rows)
 *     Oregon Scientific v2.1: THN132N, THR228N, THGR122N/228N, THGR968 (Manchester, checksum)
 *     Fine Offset WH2 / Telldus (PWM, 48 bit, CRC-8)
 *     EV1527 / PT2262 remotes and switches (PWM, 24 bit, two equal frames)
 *   else, if it looks like a pulse train: a one-line analysis (pulses, widths, modulation,
 *   the first bits in hex).
 * Only OOK (envelope) signals: FSK sensors (WH24, WH25, ...) are not decoded.
 *
 * Each result is a text line (no newline) passed to the callback. */
#ifndef ISM_RX_H
#define ISM_RX_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct ism_rx ism_rx_t;
typedef void (*ism_cb_t)(const char *line, void *user);

typedef struct { uint32_t packets, decoded, analysed; float noise, peak; } ism_stats_t;

ism_rx_t *ism_rx_create(float fs, ism_cb_t cb, void *user);
void ism_rx_destroy(ism_rx_t *rx);
void ism_rx_reset(ism_rx_t *rx);
void ism_rx_process(ism_rx_t *rx, const int16_t *iq, size_t n);   /* n complex samples (re, im) */
void ism_rx_process_wide(ism_rx_t *rx, const int16_t *iq, size_t n);   /* the same from 160 kHz I/Q, channel width set below */
void ism_rx_set_bandwidth(ism_rx_t *rx, float hz);                    /* wide path: -3 dB width (one-pole), e.g. 20000 */
bool ism_rx_busy(const ism_rx_t *rx);                              /* a pulse train is in progress */
void ism_rx_get_stats(const ism_rx_t *rx, ism_stats_t *st);

/* The sender in a decoded line: model, id, and the channel or the remote's key, with the space after
 * it ("Nexus-TH id 229 ch1 ", "WH2 id 123 ", "EV1527 id A5C3E key 8 "), for showing one line per
 * sender. Returns its length, or 0 (an analysed pulse train has no sender, or key[] is too small). */
size_t ism_line_key(const char *line, char *key, size_t n);

/* the CRC-8 of the Fine Offset / Nexus families (MSB first), exposed for the tests */
uint8_t ism_crc8(const uint8_t *m, unsigned n, uint8_t poly, uint8_t init);

#endif
