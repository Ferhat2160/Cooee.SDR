/* screen_bench.h — milestone-2 bench screen (not the final stock-look UI):
 *   y   0..41   frequency (big), mode, UTC clock + sync state
 *   y  42..141  spectrum (160 kHz, LO centre, red marker = dial)
 *   y 142..221  waterfall
 *   y 222..319  decoder text (5 lines); tap the text area to clear it */
#ifndef SCREEN_BENCH_H
#define SCREEN_BENCH_H
#include <stdint.h>
#include <stdbool.h>
#include "spectrum.h"

#define SCR_SPEC_Y   42
#define SCR_SPEC_H   100
#define SCR_WF_H     80
#define SCR_TEXT_Y   222

void screen_init(void);
void screen_freq(uint32_t hz, const char *mode);
void screen_clock(int64_t utc_ms, int sync_state);        /* 0 unsynced,1 acquiring,2 locked */
void screen_status(const char *s);
void screen_decode(const char *line);
void screen_clear_decodes(void);
void screen_spectrum(spec_t *s);
bool screen_hit_text_area(int x, int y);
void screen_touch_mark(int x, int y, bool down);
#endif
