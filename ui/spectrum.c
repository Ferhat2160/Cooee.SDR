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
    for (int i = 0; i < SPEC_W; ++i) {
        s->avg_db[i] += s->avg_k * (col_db[i] - s->avg_db[i]);
        s->wf[s->wf_head][i] = level(s, col_db[i] + s->wf_gain_db);
    }
}

static int s_pal_id;
gfx_color_t spec_palette(uint8_t v)
{
    /* 0: black -> blue -> cyan -> yellow -> red -> white (default)
     * 1: green phosphor, 2: grey scale, 3: blue -> white */
    static const uint8_t P[4][6][3] = {
        { {0,0,0}, {0,0,200}, {0,200,220}, {240,230,0}, {240,30,0}, {255,255,255} },
        { {0,0,0}, {0,40,0}, {0,110,20}, {40,200,40}, {160,255,120}, {255,255,255} },
        { {0,0,0}, {40,40,40}, {90,90,90}, {150,150,150}, {210,210,210}, {255,255,255} },
        { {0,0,0}, {0,0,90}, {20,60,180}, {80,140,255}, {180,210,255}, {255,255,255} },
    };
    const uint8_t (*K)[3] = P[s_pal_id & 3];
    int seg = v * 5 / 256, f = (v * 5) % 256;
    const uint8_t *a = K[seg], *b = K[seg + 1 > 5 ? 5 : seg + 1];
    return RGB(a[0] + (b[0] - a[0]) * f / 255, a[1] + (b[1] - a[1]) * f / 255, a[2] + (b[2] - a[2]) * f / 255);
}

typedef struct { const spec_t *s; int h; uint8_t top[SPEC_W]; } trace_ctx;

static void row_trace(int row, uint8_t *p, int w, void *vctx)
{
    trace_ctx *t = vctx;
    const int from_bottom = t->h - 1 - row;
    const int grid = (row % (t->h / 4) == 0);
    for (int x = 0; x < w; ++x, p += 3) {
        gfx_color_t c = RGB(0, 0, 24);
        if (grid || x % 60 == 0) c = RGB(24, 32, 64);
        if (x >= t->s->band_x0 && x <= t->s->band_x1) c = RGB(20, 70, 100);
        if (from_bottom <= t->top[x]) c = (from_bottom == t->top[x]) ? RGB(255, 255, 160) : RGB(30, 90, 160);
        if (x == t->s->marker_x) c = RGB(255, 40, 40);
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
    static trace_ctx t;
    t.s = s; t.h = h_spec;
    for (int i = 0; i < SPEC_W; ++i) t.top[i] = (uint8_t)(level(s, s->avg_db[i]) * (h_spec - 1) / 255);
    gfx_rows(x, y, SPEC_W, h_spec, row_trace, &t);
    static wf_ctx w; static int pal_ready;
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
