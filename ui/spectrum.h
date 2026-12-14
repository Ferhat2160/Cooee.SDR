/* spectrum.h — 160 kHz panorama: averaged spectrum trace + scrolling waterfall.
 * Input: one row of LCD_W column magnitudes in dB (from dsp/spec_fft). */
#ifndef SPECTRUM_H
#define SPECTRUM_H
#include <stdint.h>
#include "gfx.h"

#define SPEC_W     480
#define WF_ROWS    128

typedef struct {
    float   avg_db[SPEC_W];
    uint8_t wf[WF_ROWS][SPEC_W];      /* palette indices, ring */
    int     wf_head;
    uint32_t wf_seq;                  /* rows pushed so far (the screen mirror scrolls by the difference) */
    float   ref_db, range_db;         /* top of scale and span (stock "FFT scale"); the firmware feeds dBm */
    int     marker_x;                 /* tuned-frequency marker column, -1 none */
    float   avg_k;                    /* averaging factor (stock "FFT ave") */
    int     band_x0, band_x1;         /* receive passband shading (stock cyan band), -1 none */
    int     pal_id;                   /* waterfall palette (stock "FFT color") */
    float   wf_gain_db;               /* waterfall brightness offset (stock "WTF Gain") */
} spec_t;

void spec_init(spec_t *s);
void spec_push(spec_t *s, const float *col_db);
void spec_draw(spec_t *s, int x, int y, int h_spec, int h_wf);
void spec_draw_at(spec_t *s, int x, int y, int h_spec, int y_wf, int h_wf);
#define SPEC_NPAL 5                   /* Rainbow, Turbo, Inferno, Magma, Okabe-Ito */
gfx_color_t spec_palette(uint8_t v);
#endif
