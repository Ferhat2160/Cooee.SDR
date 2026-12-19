/* wspr_map.c — see wspr_map.h */
#include "wspr_map.h"
#include "world_map.h"
#include "gfx.h"
#include "geo.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define DEG (M_PI / 180.0)

typedef struct {
    char    call[12], loc[7];
    float   lat, lon, snr;
    int64_t t_ms;
} spot_t;

/* D3 SRAM on the target: DTCM is full and the decoders' heap is the rest of AXI SRAM.
 * NOLOAD, so everything is set before use. The map is rendered in strips of STRIP rows
 * (every layer clipped to the strip), so it needs no whole-screen buffer. */
#define MAP_RAM __attribute__((section(".d3_ram")))
#define STRIP 16
MAP_RAM static uint8_t s_fb[STRIP][WM_W];
MAP_RAM static spot_t  s_spot[WM_MAX_SPOTS];
static int s_y0, s_rows;                        /* the strip being rendered: map rows */
static uint8_t *row(int y) { return y >= s_y0 && y < s_y0 + s_rows ? s_fb[y - s_y0] : NULL; }
static int  s_n;
static bool s_home_ok, s_zoom;
static float s_home_lat, s_home_lon;
static char s_home_loc[10], s_mycall[12];
static int  s_fi, s_fj;                         /* zoomed field: lon index 0..17 (A..R), lat 0..17 */
static char s_field[3];

static const uint32_t PAL[WMC_N] = {
    [WMC_SEA] = 0x0a1630, [WMC_LAND] = 0x2c5a34, [WMC_GRID] = 0x2a3a5c, [WMC_LABEL] = 0x6a7898,
    [WMC_PATH] = 0xffaa28, [WMC_SPOT] = 0x50e6ff, [WMC_HOME] = 0xff3c3c, [WMC_TEXT] = 0xf0f0f0,
    [WMC_EDGE] = 0x000000, [WMC_STRIP] = 0x0a0a12, [WMC_DIM] = 0x9098a8,
};
uint32_t wm_color(int idx) { return idx >= 0 && idx < WMC_N ? PAL[idx] : 0; }
bool wm_zoomed(void) { return s_zoom; }
const char *wm_field(void) { return s_zoom ? s_field : ""; }
int  wm_spots(void) { return s_n; }
void wm_clear(void) { s_n = 0; }

/* ------------------------------------------------------------------ spots */
static bool valid_loc(const char *s)
{
    size_t n = strlen(s);
    if (n != 4 && n != 6) return false;
    for (int i = 0; i < 2; ++i) if (s[i] < 'A' || s[i] > 'R') return false;
    for (int i = 2; i < 4; ++i) if (s[i] < '0' || s[i] > '9') return false;
    for (size_t i = 4; i < n; ++i) if ((s[i] | 0x20) < 'a' || (s[i] | 0x20) > 'x') return false;
    return true;
}

#define MAX_TOK 6
static int split(const char *text, char tok[MAX_TOK][16])
{
    int nt = 0;
    for (const char *p = text; *p && nt < MAX_TOK;) {
        while (*p == ' ') ++p;
        if (!*p) break;
        int k = 0;
        while (*p && *p != ' ') { if (k < 15) tok[nt][k++] = *p; ++p; }
        tok[nt++][k] = 0;
    }
    return nt;
}

/* a call sign token: <hashed> brackets removed; "<...>" (unknown hash) and words
 * without both a letter and a digit (CQ, DX, QRZ, POTA) are not calls */
static bool call_of(const char *c, char out[12])
{
    size_t cl = strlen(c);
    if (c[0] == '<' && cl >= 2 && c[cl - 1] == '>') { c++; cl -= 2; }
    if (cl < 3 || cl >= 12 || !strncmp(c, "...", 3)) return false;
    bool letter = false, digit = false;
    for (size_t i = 0; i < cl; ++i) {
        if (c[i] >= '0' && c[i] <= '9') digit = true;
        else if (c[i] >= 'A' && c[i] <= 'Z') letter = true;
        else if (c[i] != '/') return false;
    }
    if (!letter || !digit) return false;
    memcpy(out, c, cl); out[cl] = 0;
    return true;
}

static bool add_spot(const char *call, const char *loc, float snr_db, int64_t t_ms);

bool wm_add_wspr(const char *text, float snr_db, int64_t t_ms)
{
    char tok[MAX_TOK][16], call[12];
    int nt = split(text, tok);
    if (nt < 2 || !call_of(tok[0], call)) return false;
    return add_spot(call, nt == 3 && valid_loc(tok[1]) ? tok[1] : NULL, snr_db, t_ms);
}

/* FT8/FT4: "CQ K1ABC FN42", "CQ DX K1ABC FN42", "K1ABC W9XYZ EN52", "K1ABC W9XYZ R EN52":
 * the locator is the last word (RR73 is a sign-off, not a square) and the call before
 * it sent it. Without a locator ("K1ABC W9XYZ -11") the second call is the sender: a
 * call already on the map is kept fresh. */
bool wm_add_ft8(const char *text, float snr_db, int64_t t_ms)
{
    char tok[MAX_TOK][16], call[12];
    int nt = split(text, tok);
    if (nt < 2) return false;
    const char *last = tok[nt - 1];
    if (nt >= 3 && strlen(last) == 4 && valid_loc(last) && strcmp(last, "RR73")) {
        int k = nt - 2;
        if (k > 0 && !strcmp(tok[k], "R")) --k;
        return call_of(tok[k], call) && add_spot(call, last, snr_db, t_ms);
    }
    return call_of(tok[1], call) && add_spot(call, NULL, snr_db, t_ms);
}

static bool add_spot(const char *call, const char *loc, float snr_db, int64_t t_ms)
{
    double lat = 0, lon = 0;
    if (loc && !geo_locator_to_latlon(loc, &lat, &lon)) loc = NULL;
    int i = 0;
    bool added = false;
    while (i < s_n && strcmp(s_spot[i].call, call)) ++i;
    if (i == s_n) {
        if (!loc) return false;                         /* a call not yet placed, no locator */
        if (s_n < WM_MAX_SPOTS) i = s_n++;
        else { i = 0; for (int k = 1; k < s_n; ++k) if (s_spot[k].t_ms < s_spot[i].t_ms) i = k; }   /* the oldest goes */
        memset(&s_spot[i], 0, sizeof s_spot[i]);
        snprintf(s_spot[i].call, sizeof s_spot[i].call, "%s", call);
        added = true;
    }
    spot_t *s = &s_spot[i];
    bool moved = false;
    if (loc && strcmp(s->loc, loc)) {
        snprintf(s->loc, sizeof s->loc, "%s", loc);
        s->lat = (float)lat; s->lon = (float)lon; moved = true;
    }
    s->snr = snr_db; s->t_ms = t_ms;
    return added || moved;
}

bool wm_expire(int64_t now_ms)
{
    int k = 0;
    for (int i = 0; i < s_n; ++i) if (now_ms - s_spot[i].t_ms <= WM_KEEP_MS) s_spot[k++] = s_spot[i];
    bool changed = k != s_n;
    s_n = k;
    return changed;
}

bool wm_set_home(const char *locator, const char *mycall)
{
    if (!mycall) mycall = "";
    bool call_changed = strncmp(mycall, s_mycall, sizeof s_mycall - 1) != 0;
    snprintf(s_mycall, sizeof s_mycall, "%s", mycall);
    if (!locator) locator = "";
    if (!strcmp(locator, s_home_loc)) return call_changed;
    snprintf(s_home_loc, sizeof s_home_loc, "%s", locator);
    double la, lo;
    s_home_ok = locator[0] && geo_locator_to_latlon(locator, &la, &lo);
    if (s_home_ok) { s_home_lat = (float)la; s_home_lon = (float)lo; }
    return true;
}

/* ------------------------------------------------------------------ projection */
typedef struct { int w, h; float lon0, lon_span, lat_top, lat_span; bool world; } view_t;

static view_t view(int w, int h)
{
    view_t v = { w, h - WM_STRIP_H, 0, 360, WM_LAT_TOP, WM_LAT_TOP - WM_LAT_BOT, !s_zoom };
    if (s_zoom) { v.lon0 = -180.0f + 20.0f * s_fi; v.lon_span = 20; v.lat_top = -80.0f + 10.0f * s_fj; v.lat_span = 10; }
    return v;
}

static void proj(const view_t *v, float lat, float lon, float *x, float *y)
{
    float dl = lon - v->lon0;
    if (v->world) { dl = fmodf(dl, 360.0f); if (dl < 0) dl += 360.0f; }
    else { while (dl < -180.0f) dl += 360.0f; while (dl >= 180.0f) dl -= 360.0f; }
    *x = dl * (float)v->w / v->lon_span;
    *y = (v->lat_top - lat) * (float)v->h / v->lat_span;
}

bool wm_project(double lat, double lon, int w, int h, int *x, int *y)
{
    view_t v = view(w, h);
    float fx, fy;
    proj(&v, (float)lat, (float)lon, &fx, &fy);
    *x = (int)floorf(fx); *y = (int)floorf(fy);
    return *x >= 0 && *x < v.w && *y >= 0 && *y < v.h;
}

/* ------------------------------------------------------------------ drawing */
static void px(const view_t *v, int x, int y, uint8_t c)
{
    if (x < 0 || x >= v->w || y < 0 || y >= v->h) return;
    uint8_t *r = row(y);
    if (r) r[x] = c;
}

static void fill_x(const view_t *v, int y, float xa, float xb)
{
    int x0 = (int)ceilf(xa - 0.5f), x1 = (int)ceilf(xb - 0.5f);
    if (x0 < 0) x0 = 0;
    if (x1 > v->w) x1 = v->w;
    uint8_t *r = row(y);
    for (int x = x0; r && x < x1; ++x) r[x] = WMC_LAND;
}

/* a land span in native longitude (-180..180) */
static void fill_span(const view_t *v, int y, float a, float b)
{
    const float k = (float)v->w / v->lon_span;
    if (!v->world) { fill_x(v, y, (a - v->lon0) * k, (b - v->lon0) * k); return; }
    if (b <= 0) fill_x(v, y, (a + 360) * k, (b + 360) * k);          /* west: right half */
    else if (a >= 0) fill_x(v, y, a * k, b * k);                      /* east: left half */
    else { fill_x(v, y, (a + 360) * k, (float)v->w); fill_x(v, y, 0, b * k); }
}

static void draw_land(const view_t *v)
{
    MAP_RAM static float xs[256];
    for (int y = s_y0; y < s_y0 + s_rows && y < v->h; ++y) {
        const float lat = v->lat_top - ((float)y + 0.5f) * v->lat_span / (float)v->h;
        const float L = lat * 100.0f;
        for (int r = 0; r < wm_nrings;) {
            int nc = 0, pid = wm_rings[r].poly;
            for (; r < wm_nrings && wm_rings[r].poly == pid; ++r) {
                const int16_t (*p)[2] = &wm_pts[wm_rings[r].start];
                const int n = wm_rings[r].n;
                for (int i = 0, j = n - 1; i < n; j = i++) {
                    float la = p[i][1], lb = p[j][1];
                    if ((la > L) == (lb > L)) continue;
                    if (nc < (int)(sizeof xs / sizeof xs[0]))
                        xs[nc++] = (p[i][0] + (L - la) * (float)(p[j][0] - p[i][0]) / (lb - la)) / 100.0f;
                }
            }
            for (int i = 1; i < nc; ++i) {                  /* insertion sort, nc is small */
                float t = xs[i]; int j = i - 1;
                while (j >= 0 && xs[j] > t) { xs[j + 1] = xs[j]; --j; }
                xs[j + 1] = t;
            }
            for (int i = 0; i + 1 < nc; i += 2) fill_span(v, y, xs[i], xs[i + 1]);
        }
    }
}

/* font_tiny into the buffer: ink above alpha 6; the rows with ink are found once */
static int s_ink0 = -1, s_ink1, s_ink_set = -1;
static const uint8_t *glyph(const gfx_font_t *f, char c)
{
    const char *p = strchr(f->chars, c);
    if (!p || !c) p = f->chars;
    return f->data + f->offs[p - f->chars];
}
static int ink(const gfx_font_t *f, const uint8_t *g, int row, int col)
{
    int idx = row * f->w + col;
    return ((g[idx >> 1] >> ((idx & 1) * 4)) & 0x0f) >= 6;
}
static void find_ink(void)
{
    const gfx_font_t *f = gfx_font(&font_tiny);
    s_ink0 = f->h; s_ink1 = 0; s_ink_set = gfx_font_get();
    for (const char *c = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/"; *c; ++c) {
        const uint8_t *g = glyph(f, *c);
        for (int r = 0; r < f->h; ++r) for (int k = 0; k < f->w; ++k)
            if (ink(f, g, r, k)) { if (r < s_ink0) s_ink0 = r; if (r > s_ink1) s_ink1 = r; }
    }
}
#define TEXT_H (s_ink1 - s_ink0 + 1)

/* text with its ink's top-left at (x, y); edge: a 1 px dark outline first */
static int text(const view_t *v, int x, int y, const char *s, uint8_t c, bool edge)
{
    const gfx_font_t *f = gfx_font(&font_tiny);
    if (s_ink0 < 0 || s_ink_set != gfx_font_get()) find_ink();
    for (int pass = edge ? 0 : 1; pass < 2; ++pass) {
        int cx = x;
        for (const char *q = s; *q; ++q, cx += f->w) {
            const uint8_t *g = glyph(f, *q);
            for (int r = s_ink0; r <= s_ink1; ++r) for (int k = 0; k < f->w; ++k) {
                if (!ink(f, g, r, k)) continue;
                int X = cx + k, Y = y + r - s_ink0;
                if (pass == 1) { px(v, X, Y, c); continue; }
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) px(v, X + dx, Y + dy, WMC_EDGE);
            }
        }
    }
    return (int)strlen(s) * f->w;
}

static void draw_grid(const view_t *v)
{
    const int cols = v->world ? 18 : 10, rows = v->world ? (WM_LAT_TOP - WM_LAT_BOT) / 10 : 10;
    for (int i = 0; i < cols; ++i) { int x = (int)lroundf((float)i * v->w / cols); for (int y = 0; y < v->h; ++y) px(v, x, y, WMC_GRID); }
    for (int j = 0; j < rows; ++j) { int y = (int)lroundf((float)j * v->h / rows); uint8_t *r = row(y); if (r) memset(r, WMC_GRID, (size_t)v->w); }
    for (int i = 0; i < cols; ++i) for (int j = 0; j < rows; ++j) {
        char b[5];
        int x = (int)lroundf((float)i * v->w / cols) + 2, y = (int)lroundf((float)j * v->h / rows) + 2;
        if (v->world) {
            b[0] = (char)('A' + (i + 9) % 18);                       /* x = 0 is 0 deg: field J */
            b[1] = (char)('A' + ((int)v->lat_top - 10 * (j + 1) + 90) / 10); b[2] = 0;
        } else {
            b[0] = s_field[0]; b[1] = s_field[1]; b[2] = (char)('0' + i); b[3] = (char)('0' + 9 - j); b[4] = 0;
        }
        text(v, x, y, b, WMC_LABEL, false);
    }
}

static void line(const view_t *v, int x0, int y0, int x1, int y1, uint8_t c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (int guard = 0; guard < 4 * (WM_W + WM_MAX_H); ++guard) {
        px(v, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}

/* great circle from home to (lat, lon), 128 pieces; a piece across the map's edge
 * (the 0 deg meridian at world scale) is not drawn */
static void path(const view_t *v, float lat, float lon)
{
    float a[3] = { cosf(s_home_lat * (float)DEG) * cosf(s_home_lon * (float)DEG),
                   cosf(s_home_lat * (float)DEG) * sinf(s_home_lon * (float)DEG), sinf(s_home_lat * (float)DEG) };
    float b[3] = { cosf(lat * (float)DEG) * cosf(lon * (float)DEG), cosf(lat * (float)DEG) * sinf(lon * (float)DEG), sinf(lat * (float)DEG) };
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    if (dot > 1) dot = 1; else if (dot < -1) dot = -1;
    float d = acosf(dot), sd = sinf(d);
    if (sd < 1e-3f) return;                              /* same square, or antipodal */
    float px0 = 0, py0 = 0;
    const int N = 128;
    for (int i = 0; i <= N; ++i) {
        float f = (float)i / N, ka = sinf((1 - f) * d) / sd, kb = sinf(f * d) / sd;
        float p0 = ka * a[0] + kb * b[0], p1 = ka * a[1] + kb * b[1], p2 = ka * a[2] + kb * b[2];
        float la = asinf(p2 > 1 ? 1 : p2 < -1 ? -1 : p2) / (float)DEG, lo = atan2f(p1, p0) / (float)DEG, x, y;
        proj(v, la, lo, &x, &y);
        const float top = (float)s_y0 - 1, bot = (float)(s_y0 + s_rows);   /* this strip */
        if (i && fabsf(x - px0) < v->w / 2 && !((x < 0 && px0 < 0) || (x >= v->w && px0 >= v->w) || (y < top && py0 < top) || (y > bot && py0 > bot)))
            line(v, (int)floorf(px0), (int)floorf(py0), (int)floorf(x), (int)floorf(y), WMC_PATH);
        px0 = x; py0 = y;
    }
}

static void marker(const view_t *v, float x, float y, int r, uint8_t c)
{
    int cx = (int)floorf(x), cy = (int)floorf(y);
    for (int dy = -r - 1; dy <= r + 1; ++dy) for (int dx = -r - 1; dx <= r + 1; ++dx)
        px(v, cx + dx, cy + dy, (dx < -r || dx > r || dy < -r || dy > r) ? WMC_EDGE : c);
}

/* zoomed: call signs beside their dots, moved down past labels already placed */
typedef struct { int x0, y0, x1, y1; } box_t;
static void label(const view_t *v, float x, float y, const char *s, uint8_t c, box_t *used, int *nu)
{
    int w = (int)strlen(s) * font_tiny.w, h = TEXT_H;
    int lx = (int)x + 5, ly = (int)y - h / 2;
    if (lx + w > v->w) lx = (int)x - 5 - w;
    for (int tries = 0; tries < 6; ++tries) {
        bool hit = false;
        for (int k = 0; k < *nu; ++k)
            if (lx < used[k].x1 && lx + w > used[k].x0 && ly < used[k].y1 && ly + h + 2 > used[k].y0) { ly = used[k].y1 + 1; hit = true; }
        if (!hit) break;
    }
    text(v, lx, ly, s, c, true);
    if (*nu < WM_MAX_SPOTS + 1) used[(*nu)++] = (box_t){ lx, ly, lx + w, ly + h + 1 };
}

static void draw_strip(int w, int h)
{
    view_t sv = { w, h, 0, 360, 0, 1, true };
    for (int y = h - WM_STRIP_H; y < h; ++y) { uint8_t *r = row(y); if (r) memset(r, WMC_STRIP, (size_t)w); }
    char b[80];
    if (s_zoom) {
        int n = 0;
        for (int i = 0; i < s_n; ++i) if (!strncmp(s_spot[i].loc, s_field, 2)) ++n;
        snprintf(b, sizeof b, "%s: %d spot%s here, %d in all   tap: world   hold: spectrum", s_field, n, n == 1 ? "" : "s", s_n);
    } else
        snprintf(b, sizeof b, "Spots, last hour: %d%s   tap: zoom   hold: spectrum", s_n, s_home_ok ? "" : " (set Grid for paths)");
    text(&sv, 4, h - WM_STRIP_H + (WM_STRIP_H - TEXT_H) / 2, b, WMC_DIM, false);
}

/* one strip (rows s_y0 .. s_y0 + s_rows - 1 of the w x h map) into s_fb */
static void render(int w, int h)
{
    if (s_ink0 < 0) find_ink();
    view_t v = view(w, h);
    for (int y = s_y0; y < s_y0 + s_rows && y < v.h; ++y) memset(row(y), WMC_SEA, (size_t)w);
    draw_land(&v);
    draw_grid(&v);
    if (s_home_ok) for (int i = 0; i < s_n; ++i) path(&v, s_spot[i].lat, s_spot[i].lon);
    const int r = v.world ? 1 : 2;
    MAP_RAM static box_t used[WM_MAX_SPOTS + 1];
    int nu = 0;
    float x, y;
    if (s_home_ok) {
        proj(&v, s_home_lat, s_home_lon, &x, &y);
        marker(&v, x, y, r + 1, WMC_HOME);
        if (!v.world) label(&v, x, y, s_mycall[0] ? s_mycall : "home", WMC_TEXT, used, &nu);
    }
    for (int i = 0; i < s_n; ++i) {
        proj(&v, s_spot[i].lat, s_spot[i].lon, &x, &y);
        marker(&v, x, y, r, WMC_SPOT);
    }
    if (!v.world)
        for (int i = 0; i < s_n; ++i) {
            proj(&v, s_spot[i].lat, s_spot[i].lon, &x, &y);
            if (x >= 0 && x < v.w && y >= 0 && y < v.h) label(&v, x, y, s_spot[i].call, WMC_TEXT, used, &nu);
        }
    draw_strip(w, h);
}

void wm_world(void) { s_zoom = false; }

void wm_tap(int x, int y, int w, int h)
{
    view_t v = view(w, h);
    if (s_zoom) { s_zoom = false; return; }
    if (x < 0 || x >= v.w || y < 0 || y >= v.h) return;
    float lon = (float)x * 360.0f / v.w, lat = v.lat_top - ((float)y + 0.5f) * v.lat_span / v.h;
    if (lon >= 180.0f) lon -= 360.0f;
    int fi = (int)floorf((lon + 180.0f) / 20.0f), fj = (int)floorf((lat + 90.0f) / 10.0f);
    fi = fi < 0 ? 0 : fi > 17 ? 17 : fi;
    fj = fj < 0 ? 0 : fj > 17 ? 17 : fj;
    s_fi = fi; s_fj = fj; s_zoom = true;
    s_field[0] = (char)('A' + fi); s_field[1] = (char)('A' + fj); s_field[2] = 0;
}

typedef struct { uint8_t lut[WMC_N][3]; } blit_t;
static void row_map(int r, uint8_t *p, int w, void *vctx)
{
    blit_t *b = vctx;
    for (int x = 0; x < w; ++x, p += 3) memcpy(p, b->lut[s_fb[r][x]], 3);
}

void wm_draw(int x, int y, int w, int h)
{
    if (w > WM_W) w = WM_W;
    if (h > WM_MAX_H) h = WM_MAX_H;
    MAP_RAM static blit_t b;
    for (int i = 0; i < WMC_N; ++i) gfx_put(b.lut[i], PAL[i]);
    for (s_y0 = 0; s_y0 < h; s_y0 += STRIP) {
        s_rows = h - s_y0 < STRIP ? h - s_y0 : STRIP;
        render(w, h);
        gfx_rows(x, y + s_y0, w, s_rows, row_map, &b);
    }
}
