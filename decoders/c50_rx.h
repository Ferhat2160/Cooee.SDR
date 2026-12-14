/* c50_rx.h — Meteolabor SRS-C50 radiosonde decoder (main-loop side).
 *
 * Modulation: FM, AFSK 2400 Bd (3000 Hz = 1, 4800 Hz = 0), 8N1 bytes
 * (decoders/afsk_uart.c, on the 32 kHz I/Q tap). Each value is a 9-byte packet:
 *   00 FF  id  v3 v2 v1 v0 (u32, big endian)  ck1 ck2
 * ck = Fletcher-16 over id + value: sum1 = sum of the bytes, sum2 = 1's complement
 * of sum((5 - i) * byte[i]), each mod 256; sent sum1, sum2.
 * Ids: 0x14 date DDMMYY, 0x15 time hhmmss (UTC), 0x16 latitude and 0x17
 *   longitude as NMEA (D)DDMM.mmmmm x 1e5, 0x18 altitude (dm, MSL),
 *   0x64 serial number, 0x03 temperature and 0x10 humidity (float32, C and %).
 * A frame is reported at each altitude packet, with the values of the same frame
 * (heard in the last 0.6 s); the climb rate is the altitude change since the previous fix.
 * Format reference: rs1729/RS c34/c50dft.c and c50.txt (GPL-3; no code copied).
 * Portable C11. GPLv3.
 */
#ifndef C50_RX_H
#define C50_RX_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef struct {
    uint32_t serial; bool have_serial;
    bool     have_pos;                  /* lat and lon heard with this altitude */
    double   lat, lon;
    float    alt_m, climb;
    bool     have_time, have_date;
    int      hour, min, sec, day, month, year;
    bool     have_temp, have_rh;
    float    temp_c, rh;
    float    freq_offset_hz;
} c50_frame_t;

typedef void (*c50_cb_t)(const c50_frame_t *f, void *user);
typedef struct c50_rx c50_rx_t;

typedef struct {
    uint32_t bytes, framing_errors, packets, check_fail;
} c50_stats_t;

c50_rx_t *c50_rx_create(float fs, c50_cb_t cb, void *user);
void   c50_rx_destroy(c50_rx_t *rx);
void   c50_rx_reset(c50_rx_t *rx);
size_t c50_rx_state_size(void);
void   c50_rx_process(c50_rx_t *rx, const int16_t *iq, size_t n);
void   c50_rx_get_stats(const c50_rx_t *rx, c50_stats_t *st);
/* exposed for tests */
uint16_t c50_check(const uint8_t *d5);
void     c50_rx_push_byte(c50_rx_t *rx, uint8_t b, uint32_t sample);

#endif
