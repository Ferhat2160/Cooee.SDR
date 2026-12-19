/* gfx.c — see gfx.h */
#include "gfx.h"
#include "ili9488.h"
#include <string.h>

#ifndef GFX_DMA_SECTION
#define GFX_DMA_SECTION                        /* target: __attribute__((section(".d2_dma"))) */
#endif
#define STRIP_PIXELS (LCD_W * 12)
GFX_DMA_SECTION static uint8_t s_strip[2][STRIP_PIXELS * 3] __attribute__((aligned(32)));

gfx_tap_fn gfx_tap;
static bool s_tap_only;

void gfx_init(void) {}
void gfx_mirror_only(bool on) { s_tap_only = on; }

void gfx_rows(int x, int y, int w, int h, gfx_row_fn fn, void *ctx)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0) return;
    const gfx_tap_fn tap = gfx_tap;
    if (s_tap_only) {                                  /* the PC only: nothing to the panel */
        if (!tap) return;
        const int rows_per = STRIP_PIXELS / w;
        for (int r = 0; r < h; ) {
            int n = (h - r < rows_per) ? h - r : rows_per;
            for (int k = 0; k < n; ++k) fn(r + k, s_strip[0] + (size_t)k * w * 3, w, ctx);
            tap(x, y + r, w, n, s_strip[0]);
            r += n;
        }
        return;
    }
    ili9488_window((uint16_t)x, (uint16_t)y, (uint16_t)(x + w - 1), (uint16_t)(y + h - 1));
    lcd_bus_pixels_begin();
    const int rows_per = STRIP_PIXELS / w;
    int b = 0;
    for (int r = 0; r < h; ) {
        int n = (h - r < rows_per) ? h - r : rows_per;
        uint8_t *buf = s_strip[b];
        for (int k = 0; k < n; ++k) fn(r + k, buf + (size_t)k * w * 3, w, ctx);
        lcd_bus_pixels(buf, (size_t)n * w * 3);        /* returns while DMA runs */
        if (tap) tap(x, y + r, w, n, buf);             /* reads the strip while DMA also reads it */
        b ^= 1; r += n;
    }
    lcd_bus_pixels_end();
}

static void row_fill(int row, uint8_t *p, int w, void *ctx)
{
    (void)row;
    gfx_color_t c = *(gfx_color_t *)ctx;
    uint8_t px[3]; gfx_put(px, c);
    for (int i = 0; i < w; ++i) { p[0] = px[0]; p[1] = px[1]; p[2] = px[2]; p += 3; }
}

void gfx_fill(int x, int y, int w, int h, gfx_color_t c) { gfx_rows(x, y, w, h, row_fill, &c); }

void gfx_rect(int x, int y, int w, int h, gfx_color_t c)
{
    gfx_fill(x, y, w, 1, c); gfx_fill(x, y + h - 1, w, 1, c);
    gfx_fill(x, y, 1, h, c); gfx_fill(x + w - 1, y, 1, h, c);
}

extern const gfx_font_t font_tiny_cooee, font_small_cooee, font_med_cooee, font_big_cooee,
                         font_title_cooee, font_sub_cooee;
static int s_font_set;
void gfx_font_set(int set) { s_font_set = (set > 0 && set < GFX_FONT_COUNT) ? set : GFX_FONT_DEFAULT; }
int  gfx_font_get(void) { return s_font_set; }
const gfx_font_t *gfx_font(const gfx_font_t *f)
{
    static const gfx_font_t *const alt[][2] = {
        { &font_tiny, &font_tiny_cooee }, { &font_small, &font_small_cooee }, { &font_med, &font_med_cooee },
        { &font_big, &font_big_cooee }, { &font_title, &font_title_cooee }, { &font_sub, &font_sub_cooee } };
    if (s_font_set == GFX_FONT_COOEE)
        for (unsigned i = 0; i < sizeof alt / sizeof alt[0]; ++i) if (alt[i][0] == f) return alt[i][1];
    return f;
}

typedef struct { const gfx_font_t *f; const char *s; int n; gfx_color_t fg, bg; uint8_t lut[16][3]; } text_ctx;

static const uint8_t *glyph(const gfx_font_t *f, char c)
{
    const char *p = strchr(f->chars, c);
    if (!p || c == '\0') p = f->chars;                    /* unknown -> first glyph (space) */
    return f->data + f->offs[p - f->chars];
}

static void row_text(int row, uint8_t *p, int w, void *vctx)
{
    text_ctx *t = vctx;
    const int gw = t->f->w;
    int x = 0;
    for (int i = 0; i < t->n && x < w; ++i) {
        const uint8_t *g = glyph(t->f, t->s[i]);
        for (int cx = 0; cx < gw && x < w; ++cx, ++x) {
            int idx = row * gw + cx;
            uint8_t a = (g[idx >> 1] >> ((idx & 1) * 4)) & 0x0f;
            memcpy(p + x * 3, t->lut[a], 3);
        }
    }
    for (; x < w; ++x) memcpy(p + x * 3, t->lut[0], 3);
}

int gfx_text_width(const gfx_font_t *f, const char *s) { return (int)strlen(s) * f->w; }

int gfx_text_field(int x, int y, const gfx_font_t *f, const char *s, int cells, gfx_color_t fg, gfx_color_t bg)
{
    text_ctx t = { gfx_font(f), s, (int)strlen(s), fg, bg, {{0}} };
    if (cells > 0 && t.n > cells) t.n = cells;
    for (int a = 0; a < 16; ++a) {                        /* alpha blend LUT fg over bg */
        int r = (((fg >> 16) & 255) * a + ((bg >> 16) & 255) * (15 - a)) / 15;
        int g = (((fg >> 8) & 255) * a + ((bg >> 8) & 255) * (15 - a)) / 15;
        int b = ((fg & 255) * a + (bg & 255) * (15 - a)) / 15;
        gfx_put(t.lut[a], RGB(r, g, b));
    }
    int w = (cells > 0 ? cells : t.n) * f->w;
    gfx_rows(x, y, w, f->h, row_text, &t);
    return w;
}

int gfx_text(int x, int y, const gfx_font_t *f, const char *s, gfx_color_t fg, gfx_color_t bg)
{
    return gfx_text_field(x, y, f, s, 0, fg, bg);
}
