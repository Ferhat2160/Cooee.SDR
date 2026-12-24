/* spectrum.c — see spectrum.h */
#include "spectrum.h"
#include "mirror.h"
#include <string.h>

void spec_init(spec_t *s)
{
    memset(s, 0, sizeof *s);
    for (int i = 0; i < SPEC_W; ++i) s->avg_db[i] = -140.0f;
    s->ref_db = -20.0f; s->range_db = 90.0f; s->marker_x = -1; s->avg_k = 0.35f;
    s->band_x0 = s->band_x1 = -1;
    s->guide_x[0] = s->guide_x[1] = -1;
}

static uint8_t level(const spec_t *s, float db)
{
    float v = (db - (s->ref_db - s->range_db)) / s->range_db;
    if (v < 0) v = 0; else if (v > 1) v = 1;
    return (uint8_t)(v * 255.0f);
}

void spec_push(spec_t *s, const float *col_db)
{
    s->wf_head = (s->wf_head + WF_ROWS - 1) % WF_ROWS;    /* newest row on top */
    s->wf_seq++;
    for (int i = 0; i < SPEC_W; ++i) s->avg_db[i] += s->avg_k * (col_db[i] - s->avg_db[i]);
    /* waterfall: the time-averaged level (FFT ave sets how much), softened 1-2-1 across the frequency. The raw FFT of
     * noise swings by several dB from bin to bin and frame to frame, and drawn as it is the picture looks like
     * sandpaper. (From GALENA SDR by Selenium2106.) */
    for (int i = 0; i < SPEC_W; ++i) {
        const float l = s->avg_db[i > 0 ? i - 1 : i], c = s->avg_db[i], r = s->avg_db[i < SPEC_W - 1 ? i + 1 : i];
        s->wf[s->wf_head][i] = level(s, 0.25f * l + 0.5f * c + 0.25f * r + s->wf_gain_db);
    }
}

static int s_pal_id;
/* Waterfall palettes (VISUAL > FFT color), weakest to strongest, as colour stops
 * spaced evenly and interpolated linearly:
 *   0 Inferno, 1 Turbo, 3 Magma: every 16th entry of matplotlib's 256-entry maps
 *   2 Rainbow: black -> blue -> cyan -> yellow -> red -> white (the first palette)
 *   4 Okabe-Ito: the colour-blind-safe set (Okabe & Ito 2008), ordered dark to light
 *     from black: blue, sky blue, bluish green, yellow, orange, vermillion */
static const uint8_t PAL_RAINBOW[][3] = { {0,0,0}, {0,0,200}, {0,200,220}, {240,230,0}, {240,30,0}, {255,255,255} };
static const uint8_t PAL_TURBO[][3]   = { {48,18,59}, {64,64,162}, {70,107,227}, {66,148,255}, {40,188,235}, {24,221,194}, {50,242,152}, {109,254,98}, {164,252,60}, {205,236,52}, {238,207,58}, {253,172,52}, {251,126,33}, {235,80,14}, {208,47,5}, {169,22,1}, {122,4,3} };
static const uint8_t PAL_INFERNO[][3] = { {0,0,4}, {11,7,36}, {33,12,74}, {61,9,101}, {87,16,110}, {113,25,110}, {138,34,106}, {163,44,97}, {188,55,84}, {210,70,68}, {228,90,49}, {241,115,29}, {249,142,9}, {252,172,17}, {249,203,53}, {242,234,105}, {252,255,164} };
static const uint8_t PAL_MAGMA[][3]   = { {0,0,4}, {10,8,34}, {29,17,71}, {54,16,107}, {81,18,124}, {106,28,129}, {131,38,129}, {156,46,127}, {183,55,121}, {208,65,111}, {231,82,99}, {245,107,92}, {252,137,97}, {254,167,114}, {254,196,136}, {253,226,163}, {252,253,191} };
static const uint8_t PAL_OKABE[][3]   = { {0,0,0}, {0,114,178}, {86,180,233}, {0,158,115}, {240,228,66}, {230,159,0}, {213,94,0} };
#define PAL(p) { p, (int)(sizeof p / sizeof p[0]) }
static const struct { const uint8_t (*k)[3]; int n; } PALS[SPEC_NPAL] = {
    PAL(PAL_INFERNO), PAL(PAL_TURBO), PAL(PAL_RAINBOW), PAL(PAL_MAGMA), PAL(PAL_OKABE),
};

gfx_color_t spec_palette(uint8_t v)
{
    int id = s_pal_id >= 0 && s_pal_id < SPEC_NPAL ? s_pal_id : 0;
    const uint8_t (*K)[3] = PALS[id].k;
    int segs = PALS[id].n - 1;
    int pos = v * segs * 256 / 255;                  /* 8.8 fixed point along the stops */
    int seg = pos >> 8, f = pos & 255;
    if (seg >= segs) { seg = segs - 1; f = 255; }
    const uint8_t *a = K[seg], *b = K[seg + 1];
    return RGB(a[0] + (b[0] - a[0]) * f / 255, a[1] + (b[1] - a[1]) * f / 255, a[2] + (b[2] - a[2]) * f / 255);
}

/* The trace: one solid green line, 2 px thick. Each column draws from its own level to
 * its left neighbour's, so steep slopes stay joined (no fill under it). */
typedef struct { const spec_t *s; int h; uint8_t top[SPEC_W], lo[SPEC_W], hi[SPEC_W]; } trace_ctx;

/* the draw contexts (1.9 KB, written in full before each use) in AXI SRAM on the radio:
 * DTCM is nearly full */
#if defined(__arm__)
#define SPEC_RAM __attribute__((section(".axisram")))
#else
#define SPEC_RAM
#endif

static void row_trace(int row, uint8_t *p, int w, void *vctx)
{
    trace_ctx *t = vctx;
    const int from_bottom = t->h - 1 - row;
    const int grid = (row % (t->h / 4) == 0);
    for (int x = 0; x < w; ++x, p += 3) {
        gfx_color_t c = RGB(12, 18, 26);                           /* the Cooee look (ui/ui.c) */
        if (grid || x % 76 == 0) c = RGB(24, 33, 43);
        if (x >= t->s->band_x0 && x <= t->s->band_x1) c = RGB(16, 38, 44);
        if ((row & 4) == 0) {                                      /* dashed, under the trace: the tones stay visible */
            if (x == t->s->guide_x[0]) c = SPEC_GUIDE_MARK;
            else if (x == t->s->guide_x[1]) c = SPEC_GUIDE_SPACE;
        }
        if (from_bottom >= t->lo[x] && from_bottom <= t->hi[x]) c = RGB(64, 224, 96);
        if (x == t->s->marker_x) c = RGB(53, 214, 192);
        gfx_put(p, c);
    }
}

typedef struct { const spec_t *s; uint8_t pal[256][3]; } wf_ctx;

static void row_wf(int row, uint8_t *p, int w, void *vctx)
{
    wf_ctx *c = vctx;
    const uint8_t *src = c->s->wf[(c->s->wf_head + row) % WF_ROWS];
    for (int x = 0; x < w; ++x, p += 3) {
        const uint8_t *q = c->pal[src[x]];
        p[0] = q[0]; p[1] = q[1]; p[2] = q[2];
    }
}

void spec_draw(spec_t *s, int x, int y, int h_spec, int h_wf) { spec_draw_at(s, x, y, h_spec, y + h_spec, h_wf); }

void spec_draw_at(spec_t *s, int x, int y, int h_spec, int y_wf, int h_wf)
{
    SPEC_RAM static trace_ctx t;
    t.s = s; t.h = h_spec;
    if (h_spec > 0) {                                         /* no spectrum when the decoder text is enlarged */
    for (int i = 0; i < SPEC_W; ++i) t.top[i] = (uint8_t)(level(s, s->avg_db[i]) * (h_spec - 1) / 255);
    for (int i = 0; i < SPEC_W; ++i) {
        int a = t.top[i], b = i ? t.top[i - 1] : a;
        int lo = a < b ? a : b, hi = a < b ? b : a;
        if (hi == lo) lo = lo > 0 ? lo - 1 : 0;              /* flat: 2 px thick */
        t.lo[i] = (uint8_t)lo; t.hi[i] = (uint8_t)hi;
    }
    gfx_rows(x, y, SPEC_W, h_spec, row_trace, &t);
    }
    SPEC_RAM static wf_ctx w; static int pal_ready;     /* pal_ready (zeroed .bss): w.pal is filled before first use */
    w.s = s;
    if (!pal_ready || s_pal_id != s->pal_id) {
        s_pal_id = s->pal_id;
        for (int i = 0; i < 256; ++i) gfx_put(w.pal[i], spec_palette((uint8_t)i));
        pal_ready = 1;
    }
    const int hw = h_wf < WF_ROWS ? h_wf : WF_ROWS;
    if (!mirror_active()) { gfx_rows(x, y_wf, SPEC_W, hw, row_wf, &w); return; }
    /* Screen mirror: the PC scrolls its copy and gets only the new rows, not the
     * whole waterfall (USB full speed cannot carry 10 of those a second). */
    static uint32_t m_seq; static int m_pal;
    const uint32_t k = s->wf_seq - m_seq;
    const bool keep = mirror_region_valid(x, y_wf, SPEC_W, hw) && m_pal == s->pal_id;
    mirror_pause(true);
    gfx_rows(x, y_wf, SPEC_W, hw, row_wf, &w);
    mirror_pause(false);
    if (!keep || k >= (uint32_t)hw) mirror_rows(x, y_wf, SPEC_W, hw, row_wf, &w);
    else if (k) { mirror_scroll(x, y_wf, SPEC_W, hw, (int)k); mirror_rows(x, y_wf, SPEC_W, (int)k, row_wf, &w); }
    m_seq = s->wf_seq; m_pal = s->pal_id;
    mirror_region_set(x, y_wf, SPEC_W, hw);
}
