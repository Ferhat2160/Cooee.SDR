/* spectrum.h — 160 kHz panorama: averaged spectrum trace + scrolling waterfall.
 * Input: one row of LCD_W column magnitudes in dB (from dsp/spec_fft). */
#ifndef SPECTRUM_H
#define SPECTRUM_H
#include <stdint.h>
#include "gfx.h"

#define SPEC_W     480
#define WF_ROWS    80

typedef struct {
    float   avg_db[SPEC_W];
    uint8_t wf[WF_ROWS][SPEC_W];      /* palette indices, ring */
    int     wf_head;
    float   ref_db, range_db;         /* top of scale and span (stock "FFT scale") */
    int     marker_x;                 /* tuned-frequency marker column, -1 none */
    float   avg_k;                    /* averaging factor (stock "FFT ave") */
} spec_t;

void spec_init(spec_t *s);
void spec_push(spec_t *s, const float *col_db);
void spec_draw(spec_t *s, int x, int y, int h_spec, int h_wf);
gfx_color_t spec_palette(uint8_t v);
#endif
