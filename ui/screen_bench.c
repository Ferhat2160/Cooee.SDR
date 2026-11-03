/* screen_bench.c — see screen_bench.h */
#include "screen_bench.h"
#include "gfx.h"
#include <stdio.h>
#include <string.h>

#define BG      RGB(0, 0, 0)
#define FG      RGB(230, 230, 230)
#define DIM     RGB(120, 120, 120)
#define ACCENT  RGB(255, 200, 40)
#define LINES   5

static char s_lines[LINES][54];
static int  s_nlines;

void screen_init(void)
{
    gfx_fill(0, 0, 480, 320, BG);
    gfx_fill(0, SCR_TEXT_Y - 1, 480, 1, RGB(60, 60, 80));
    s_nlines = 0;
}

void screen_freq(uint32_t hz, const char *mode)
{
    char b[16];
    unsigned mhz = hz / 1000000u, khz = (hz / 1000u) % 1000u, h = hz % 1000u;
    snprintf(b, sizeof b, "%4u.%03u.%03u", mhz, khz, h);
    gfx_text_field(0, 0, &font_big, b, 12, FG, BG);
    gfx_text_field(244, 2, &font_med, mode, 4, ACCENT, BG);
}

void screen_clock(int64_t utc_ms, int st)
{
    char b[16];
    int64_t t = utc_ms / 1000;
    snprintf(b, sizeof b, "%02d:%02d:%02d", (int)((t / 3600) % 24), (int)((t / 60) % 60), (int)(t % 60));
    gfx_color_t c = st == 2 ? RGB(80, 230, 80) : st == 1 ? RGB(230, 200, 60) : RGB(230, 70, 70);
    gfx_text_field(384, 2, &font_med, b, 8, c, BG);
}

void screen_status(const char *s) { gfx_text_field(244, 24, &font_small, s, 26, DIM, BG); }

static void redraw_lines(void)
{
    for (int i = 0; i < LINES; ++i)
        gfx_text_field(2, SCR_TEXT_Y + 2 + i * 19, &font_small, i < s_nlines ? s_lines[i] : "", 53, FG, BG);
}

void screen_decode(const char *line)
{
    if (s_nlines == LINES) { memmove(s_lines[0], s_lines[1], sizeof s_lines[0] * (LINES - 1)); s_nlines--; }
    snprintf(s_lines[s_nlines++], sizeof s_lines[0], "%s", line);
    redraw_lines();
}

void screen_clear_decodes(void) { s_nlines = 0; redraw_lines(); }

void screen_spectrum(spec_t *s) { spec_draw(s, 0, SCR_SPEC_Y, SCR_SPEC_H, SCR_WF_H); }

bool screen_hit_text_area(int x, int y) { (void)x; return y >= SCR_TEXT_Y; }

void screen_touch_mark(int x, int y, bool down)
{
    char b[24];
    if (down) snprintf(b, sizeof b, "touch %3d,%3d", x, y); else snprintf(b, sizeof b, "touch -");
    gfx_text_field(244, 24 + 0, &font_small, b, 26, DIM, BG);
}
