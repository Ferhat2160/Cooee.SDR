/* spec_fft.h — panorama FFT: 2048 complex IQ frames @160 kHz (78 Hz/bin) -> 480
 * columns (dB), LO at the centre column, peak-hold within a column.
 * Zoom 1/2/4 = 160/80/40 kHz span (stock "spectrum magnification 1x/2x/4x"). */
#ifndef SPEC_FFT_H
#define SPEC_FFT_H
#include <stdint.h>
#define SPEC_FFT_N    2048
#define SPEC_COLS     480
void  spec_fft_init(void);
/* iq: SPEC_FFT_N stereo int16 frames as delivered by the SAI (L=Q, R=I). */
void  spec_fft_columns(const int16_t *iq, int iq_swap, int q_invert, int zoom, float *col_db);
float spec_fft_hz_per_col(int zoom);
#endif
