/* spec_fft.h — panorama FFT: 1024 complex IQ frames @160 kHz -> 480 columns (dB),
 * LO at the centre column, 333 Hz per column, peak-hold within a column. */
#ifndef SPEC_FFT_H
#define SPEC_FFT_H
#include <stdint.h>
#define SPEC_FFT_N    1024
#define SPEC_COLS     480
void  spec_fft_init(void);
/* iq: SPEC_FFT_N stereo int16 frames as delivered by the SAI (L=Q, R=I). */
void  spec_fft_columns(const int16_t *iq, int iq_swap, int q_invert, float *col_db);
float spec_fft_hz_per_col(void);
#endif
