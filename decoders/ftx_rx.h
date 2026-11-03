/* ftx_rx.h — FT8 / FT4 receive engine on top of ft8_lib (kgoba, MIT).
 *
 * Feed 16 kHz demodulated USB audio with the UTC time of each block's first
 * sample. The engine aligns to the 15 s (FT8) / 7.5 s (FT4) slot grid, fills
 * the ft8_lib waterfall, and marks a decode as pending once enough of the slot
 * is captured. Call ftx_rx_decode() from the main loop (it is the slow part).
 *
 * Memory: the waterfall + FFT buffers come from malloc (put the heap in
 * AXI-SRAM on target). FT8 @16 kHz, 200..3000 Hz ~ 0.26 MB.
 */
#ifndef FTX_RX_H
#define FTX_RX_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef enum { FTX_RX_FT8 = 0, FTX_RX_FT4 = 1 } ftx_rx_proto_t;

typedef struct {
    char    text[40];      /* e.g. "CQ K1ABC FN42" */
    float   snr_db;        /* WSJT-X style, 2500 Hz reference bandwidth */
    float   dt_s;          /* time offset vs nominal 0.5 s start (WSJT-X DT) */
    float   freq_hz;       /* audio frequency of the lowest tone */
    int64_t slot_start_ms; /* UTC ms of the slot this came from */
} ftx_decode_t;

typedef void (*ftx_rx_cb)(const ftx_decode_t *d, void *user);

bool ftx_rx_start(ftx_rx_proto_t proto, int sample_rate, float f_min, float f_max);
void ftx_rx_stop(void);

/* Push audio. t0_ms = UTC milliseconds of x[0]. Cheap per sample; runs one
 * STFT block per symbol period. Returns true if a decode became pending. */
bool ftx_rx_push(const float *x, size_t n, int64_t t0_ms);

bool ftx_rx_decode_pending(void);
/* Run the decode for the captured slot; calls cb for each unique message.
 * Returns number of messages. min_snr_db filters weak decodes (MIN SNR knob). */
int  ftx_rx_decode(ftx_rx_cb cb, void *user, float min_snr_db);

#endif
