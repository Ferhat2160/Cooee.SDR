/* spec_fft.h — panorama FFT: 2048 complex IQ frames @160 kHz (78 Hz/bin) -> 480
 * columns (dB), peak-hold within a column. Column 240 = LO + centre_hz. The firmware
 * passes 0 at x1 (the whole I/Q band fills the screen, the dial marker sits off centre
 * by the IF shift) and dial - LO at x2/x4 (the tuned frequency in the middle).
 * Zoom 1/2/4 = 160/80/40 kHz span (stock "spectrum magnification 1x/2x/4x").
 * Columns outside the +-80 kHz I/Q band read SPEC_NO_DATA_DB. */
#ifndef SPEC_FFT_H
#define SPEC_FFT_H
#include <stdint.h>
#define SPEC_FFT_N    2048
#define SPEC_COLS     480
#define SPEC_NO_DATA_DB (-140.0f)
void  spec_fft_init(void);
/* iq: SPEC_FFT_N stereo int16 frames as delivered by the SAI (L=Q, R=I). */
void  spec_fft_columns(const int16_t *iq, int iq_swap, int q_invert, int zoom, float centre_hz, float *col_db);
float spec_fft_hz_per_col(int zoom);
/* DC reject (display only): the tuner's low-frequency noise makes a hump around the
 * LO, ~15 dB at 0 Hz, 3.5 dB at +-1 kHz (bench 2026-12-17). On: the scope learns the
 * hump (slow average, ~1.6 s at 10 frames/s) within +-SPEC_DC_BINS of the LO and
 * removes its excess over the floor at 2.6-4.4 kHz, at most SPEC_DC_MAX_DB, so the
 * floor is level. The hump is symmetric, so each offset takes the lower of the two
 * mirror bins: a signal on one side is not learned as hump and still shows. Off: raw. */
#define SPEC_DC_BINS   32                 /* +-2.5 kHz */
#define SPEC_DC_MAX_DB 20.0f
void  spec_fft_dc_reject(int on);
#endif
