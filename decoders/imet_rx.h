/* imet_rx.h — InterMet iMet-1-RS / iMet-4 radiosonde decoder (main-loop side).
 *
 * Modulation: FM, Bell 202 AFSK 1200 Bd (1200 Hz = 1, 2200 Hz = 0), 8N1 bytes
 * (decoders/afsk_uart.c, on the 32 kHz I/Q tap). Packets (little endian, each
 * closed by a CRC-16/CCITT, poly 0x1021, init 0x1D0F, sent big endian):
 *   01 01  PTU  (14 bytes): frame no. u16, P u24 /100 hPa, T s16 /100 C,
 *                           U u16 /100 %, Vbat u8 /10 V
 *   01 04  ePTU (20 bytes): as PTU + internal, pressure-sensor and humidity-sensor
 *                           temperatures (s16 /100 C)
 *   01 02  GPS  (18 bytes): lat f32, lon f32 (deg), alt u16 - 5000 m, sats u8,
 *                           time h m s
 *   01 05  eGPS (30 bytes): as GPS + velocity east, north, up f32 (m/s) before the time
 * The sonde sends no serial number (iMet-4 recording 2026-12: only GPS and ePTU
 * packets). A frame is reported for each GPS packet with the PTU of the same frame:
 * the iMet-1 sends PTU first, the iMet-4 GPS first, so a GPS packet without a PTU in
 * the 0.6 s before it waits up to 0.6 s for one (or for the next GPS packet). With no
 * satellites (sats 0) the sonde still sends GPS packets, with a position and altitude
 * that mean nothing (on the ground before lock: -45 125 at 10 km): fix is false then.
 * The climb rate is the vertical velocity of an eGPS packet, else the altitude change
 * since the previous fix.
 * Format reference: rs1729/RS imet/imet1rs_dft.c (GPL-3; no code copied).
 * Portable C11. GPLv3.
 */
#ifndef IMET_RX_H
#define IMET_RX_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef struct {
    uint16_t frame;                     /* PTU frame number (if have_ptu) */
    bool     have_ptu;
    double   lat, lon;
    float    alt_m;
    int      sats, hour, min, sec;
    bool     fix;                       /* sats > 0: lat, lon, alt_m and climb are valid */
    float    climb, vel_h, heading;     /* m/s, m/s, deg (vel_h/heading from eGPS only, else 0) */
    float    temp_c, rh, press_hpa, batt_v;
    float    freq_offset_hz;
} imet_frame_t;

typedef void (*imet_cb_t)(const imet_frame_t *f, void *user);
typedef struct imet_rx imet_rx_t;

typedef struct {
    uint32_t bytes, framing_errors;
    uint32_t ptu, gps, crc_fail;        /* packets with a good CRC; SOH+ID with a bad one */
} imet_stats_t;

imet_rx_t *imet_rx_create(float fs, imet_cb_t cb, void *user);
void   imet_rx_destroy(imet_rx_t *rx);
void   imet_rx_reset(imet_rx_t *rx);
size_t imet_rx_state_size(void);
void   imet_rx_process(imet_rx_t *rx, const int16_t *iq, size_t n);
void   imet_rx_get_stats(const imet_rx_t *rx, imet_stats_t *st);
/* exposed for tests */
uint16_t imet_crc16(const uint8_t *d, size_t n);
void     imet_rx_push_byte(imet_rx_t *rx, uint8_t b, uint32_t sample);

#endif
