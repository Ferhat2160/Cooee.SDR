/* ui.c — see ui.h. Stock look from the manual's screen photos (§4, §5). */
#include "ui.h"
#include "gfx.h"
#include "qrcode.h"
#include "wspr_map.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- colours */
#define BG       RGB(0, 0, 0)
#define FG       RGB(235, 235, 235)
#define DIM      RGB(120, 120, 128)
#define GRID     RGB(70, 72, 84)
#define CYAN     RGB(60, 200, 230)
#define GREEN    RGB(60, 210, 70)
#define YELLOW   RGB(240, 210, 40)
#define RED      RGB(235, 60, 50)
#define ORANGE   RGB(250, 140, 30)
#define FREQ_C   RGB(250, 150, 40)          /* stock frequency digits: amber */
#define TILE_BG  RGB(78, 82, 96)
#define TILE_LBL RGB(235, 200, 60)
#define BTN_BG   RGB(96, 100, 116)
#define BTN_ON   RGB(150, 156, 176)

/* ---------------------------------------------------------------- layout */
#define TOP_H     22
#define HDR_Y     22
#define SM_X      2
#define SM_Y      24
#define SM_W      224
#define SM_H      42
#define FQ_RIGHT  452
#define FQ_Y      24
#define ICON_X    456
#define CONT_Y    70
#define CONT_H    194                        /* 70 .. 263 */
#define INFO_H    18
#define SCALE_H   14
#define DEC_LINES 3
#define DEC_LH    18
#define BTN_Y     266
#define BTN_H     54
#define BTN_W     80

const uint32_t ui_steps[7] = { 10, 100, 1000, 5000, 9000, 10000, 100000 };

static const char *const MODE_NAMES[DM_COUNT] = { "AM", "LSB", "USB", "NFM", "WFM", "CW", "SAM" };
const char *ui_mode_name(int dm) { return dm >= 0 && dm < DM_COUNT ? MODE_NAMES[dm] : "?"; }

/* ---------------------------------------------------------------- state */
typedef enum { V_MAIN = 0, V_HARD, V_AUDIO, V_VISUAL, V_MODE, V_BAND, V_CLOCK, V_KEYPAD, V_SSTV, V_DECODER, V_SONDE, V_GRID, V_HW, V_FILTER } view_t;

static settings_t  *S;
static const char *ui_am_name(void) { return S->am_bc ? "AM BC" : "AM"; }   /* the two AM presets */
static ui_status_t *ST;
static spec_t      *SP;
static view_t s_view;
static int    s_sel = -1;                    /* selected tile in a menu */
static int    s_band_page;
static bool   s_flt_focus;                   /* FLT box tapped: knobs edit the filter */
static char   s_dec[DEC_LINES][56];
static int    s_ndec;
static bool   s_dec_dirty = true, s_full = true, s_content_dirty = true, s_spec_dirty;
static char   s_keys[16];                    /* keypad entry */
static int    s_clock[3];                    /* CLOCK screen: h, m, s */
static int    s_clock_f;                     /* CLOCK screen: the field the volume knob sets */
static int    s_grid[6];                     /* GRID screen: locator characters as indexes (A-R A-R 0-9 0-9 a-x a-x) */
static int    s_grid_f;                      /* GRID screen: the field the volume knob sets */
static bool   s_haptic;                      /* a tap hit a button (ui_take_haptic) */

/* touch / long press */
static bool     s_down;
static int      s_dx, s_dy;
static uint32_t s_down_ms;
static bool     s_long_done;
#define LONG_MS       800u                   /* long press: buttons, BAND cells */
#define LONG_SPEC_MS  2000u                  /* long press on the spectrum / waterfall: zoom */
#define BATT_SHOW_MS  2000u                  /* battery tapped: voltage shown this long */
static uint32_t s_batt_until;                /* show the voltage until this time (0 = no) */

/* draw cache: last text drawn per element */
enum { E_SQL, E_NB, E_NR, E_AGC, E_ANT, E_PRE, E_MODE, E_AGCL, E_VOL, E_FLT, E_BAT,
       E_SMETER, E_SNR, E_FREQ, E_ICON, E_DOT, E_INFO, E_CLOCK, E_BTNS, E_COUNT };
static char s_cache[E_COUNT][64];

static bool changed(int e, const char *now)
{
    if (!s_full && strncmp(s_cache[e], now, sizeof s_cache[e] - 1) == 0) return false;
    snprintf(s_cache[e], sizeof s_cache[e], "%s", now);
    return true;
}

/* ---------------------------------------------------------------- primitives */
static void box(int x, int y, int w, int h, const char *t, gfx_color_t fg, gfx_color_t border, gfx_color_t bg)
{
    gfx_fill(x, y, w, h, bg);
    gfx_rect(x, y, w, h, border);
    int tw = gfx_text_width(&font_tiny, t);
    gfx_text(x + (w - tw) / 2, y + (h - font_tiny.h) / 2, &font_tiny, t, fg, bg);
}

static int tiny_w(const char *t) { return gfx_text_width(&font_tiny, t); }

/* ---------------------------------------------------------------- tiles */
typedef enum { T_TOGGLE, T_INT, T_ENUM, T_ACTION, T_MODESEL, T_DECODER, T_MEM } tkind_t;
typedef struct {
    const char *label;
    tkind_t kind;
    uint8_t  sz;                 /* 1 u8, 2 s8, 3 u16, 4 s32 */
    size_t   off;                /* offset in settings_t */
    int32_t  mn, mx, step;
    const char *const *names;    /* T_ENUM / T_TOGGLE labels */
    const char *unit;
    int      act;                /* T_ACTION / T_MODESEL: value */
} tile_t;

#define F(field)  offsetof(settings_t, field)
static const char *const ONOFF[] = { "Disable", "Enable" };
static const char *const DCN[] = { "Enable", "Disable" };    /* VISUAL DC reject: settings dc_show 0 = on */
static const char *const ANT[]   = { "50 Ohm", "Hi-Z" };
static const char *const VBAT[]  = { "Standart", "Low" };
static const char *const AGCN[]  = { "OFF", "FAST", "MEDIUM", "SLOW", "LONG" };
static const char *const EQN[]   = { "OFF", "SOFT", "LIVE", "CLUB", "ROCK", "BASS", "JAZZ", "POP", "VOICE" };
static const char *const FONTN[] = { "Default", "Cooee" };   /* VISUAL Font: settings font, GFX_FONT_* */
static const char *const COLN[]  = { "Rainbow", "Turbo", "Inferno", "Magma", "Okabe-Ito" };
static const char *const NBC[]   = { "1", "2", "3", "4" };
static const char *const BAUDN[] = { "45.45", "50", "75", "Auto" };
static const char *const SHIFTN[] = { "85", "170", "425", "450", "850", "Auto" };
static const char *const REVN[] = { "Disable", "Enable", "Auto" };   /* also LNA/MIX1 GR */

#define ACT_CLOCK 1000                   /* T_ACTION in the UI only: open the CLOCK screen */
#define ACT_GRID  1001                   /* T_ACTION in the UI only: open the GRID screen */
#define ACT_HW    1002                   /* T_ACTION in the UI only: open the HW STATUS screen */
#define ACT_FILTER 1003                  /* T_ACTION in the UI only: open the FILTER BANDWIDTH screen */
static const char *const HAPN[] = { "Off", "Audio", "Flash", "Both" };
static const tile_t T_HARD[] = {
    { "EN1 reverse", T_TOGGLE, 1, F(enc1_rev), 0, 1, 1, ONOFF, NULL, 0 },
    { "EN2 reverse", T_TOGGLE, 1, F(enc2_rev), 0, 1, 1, ONOFF, NULL, 0 },
    { "Vbat control", T_TOGGLE, 1, F(vbat_low), 0, 1, 1, VBAT, NULL, 0 },
    { "SW antenna",  T_TOGGLE, 1, F(ant_hiz), 0, 1, 1, ANT, NULL, 0 },
    { "PREAMP",      T_TOGGLE, 1, F(preamp), 0, 1, 1, ONOFF, NULL, 0 },
    { "ATT",         T_INT,    1, F(att_db), 0, 30, 1, NULL, "dB", 0 },
    { "RF GAIN",     T_INT,    1, F(rf_gain), 0, 60, 1, NULL, "", 0 },    /* 60 = AGC */
    { "LNA/MIX1 GR", T_ENUM,   1, F(lna_gr), 0, 2, 1, REVN, NULL, 0 },  /* a tap steps; Auto: on 1.8-4.5 MHz */
    { "MIX/MIX2 GR", T_TOGGLE, 1, F(mix_gr), 0, 1, 1, ONOFF, NULL, 0 },
    { "F correct",   T_INT,    4, F(fcorr_hz), -20000, 20000, 1, NULL, "Hz", 0 },
    { "USB audio",   T_TOGGLE, 1, F(usb_audio), 0, 1, 1, ONOFF, NULL, 0 },
    { "Haptic",      T_ENUM,   1, F(haptic), 0, HAPTIC_COUNT - 1, 1, HAPN, NULL, 0 },   /* a tap steps through */
    { "Set Clock",   T_ACTION, 0, 0, 0, 0, 0, NULL, NULL, ACT_CLOCK },
    { "Set Grid",    T_ACTION, 0, 0, 0, 0, 0, NULL, NULL, ACT_GRID },
    { "HW Status",   T_ACTION, 0, 0, 0, 0, 0, NULL, NULL, ACT_HW },
};
static const tile_t T_AUDIO[] = {
    { "NB",          T_TOGGLE, 1, F(nb_on), 0, 1, 1, ONOFF, NULL, 0 },
    { "NB Threshold", T_INT,   1, F(nb_thresh), 1, 50, 1, NULL, "", 0 },
    { "NB Config",   T_ENUM,   1, F(nb_config), 0, 3, 1, NBC, NULL, 0 },
    { "AGC MODE",    T_ENUM,   1, F(agc_mode), 0, AGC_COUNT - 1, 1, AGCN, NULL, 0 },
    { "AGC LIM",     T_INT,    1, F(agc_lim), 10, 100, 1, NULL, "%", 0 },
    { "AGC GAIN",    T_INT,    1, F(agc_gain), 0, 100, 1, NULL, "dB", 0 },
    { "EQ TYPE",     T_ENUM,   1, F(eq_type), 0, 8, 1, EQN, NULL, 0 },
    { "WFM stereo",  T_TOGGLE, 1, F(wfm_stereo), 0, 1, 1, ONOFF, NULL, 0 },
    { "Filter BW",   T_ACTION, 0, 0, 0, 0, 0, NULL, NULL, ACT_FILTER },   /* NR: the main screen's button */
    { "NR Threshold", T_INT,   1, F(nr_thresh), 1, 10, 1, NULL, "", 0 },
    { "SQL",         T_TOGGLE, 1, F(sql_on), 0, 1, 1, ONOFF, NULL, 0 },
    { "SQL Threshold", T_INT,  1, F(sql_thresh), 0, 100, 1, NULL, "", 0 },
    { "Adaptive SQL", T_TOGGLE, 1, F(asql_on), 0, 1, 1, ONOFF, NULL, 0 },
    { "Notch",       T_TOGGLE, 1, F(notch_on), 0, 1, 1, ONOFF, NULL, 0 },
    { "Notch freq",  T_INT,    3, F(notch_hz), 100, 4000, 10, NULL, "Hz", 0 },
};
static const tile_t T_VISUAL[] = {
    { "BRIGHT MIN",  T_INT,    1, F(bright_min), 1, 100, 1, NULL, "", 0 },
    { "BRIGHT MAX",  T_INT,    1, F(bright_max), 1, 100, 1, NULL, "", 0 },
    { "REDUCE TIME", T_INT,    1, F(reduce_time), 0, 240, 5, NULL, "sec", 0 },
    { "SLEEP TIME",  T_INT,    1, F(sleep_time), 0, 240, 5, NULL, "sec", 0 },
    { "LCD SLEEP",   T_TOGGLE, 1, F(lcd_sleep), 0, 1, 1, ONOFF, NULL, 0 },
    { "FFT ave",     T_INT,    1, F(fft_ave), 0, 10, 1, NULL, "", 0 },
    { "FFT scale",   T_INT,    1, F(fft_scale), 20, 120, 5, NULL, "dB", 0 },
    { "FFT color",   T_ENUM,   1, F(fft_color), 0, SPEC_NPAL - 1, 1, COLN, NULL, 0 },   /* a tap steps through */
    { "Pan percent", T_INT,    1, F(pan_percent), 10, 90, 5, NULL, "", 0 },
    { "WTF delay",   T_INT,    1, F(wtf_delay), 0, 10, 1, NULL, "", 0 },
    { "WTF Gain",    T_INT,    1, F(wtf_gain), 0, 100, 5, NULL, "", 0 },
    { "DC reject",   T_ENUM,   1, F(dc_show), 0, 1, 1, DCN, NULL, 0 },   /* the LO hump, scope only */
    { "Font",        T_ENUM,   1, F(font), 0, GFX_FONT_COUNT - 1, 1, FONTN, NULL, 0 },   /* a tap toggles */
};
static const tile_t T_MODE[] = {
    { "USB", T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_USB },
    { "LSB", T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_LSB },
    { "AM",  T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_AM },
    { "NFM", T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_NFM },
    { "WFM", T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_WFM },
    { "CW",  T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_CW },
    { "SAM", T_MODESEL, 0, 0, 0, 0, 0, NULL, NULL, DM_SAM },
    { "Decoder", T_DECODER, 1, F(decoder), 0, DEC_COUNT - 1, 1, NULL, NULL, 0 },
    { "Min SNR", T_INT,     2, F(min_snr), -30, 30, 1, NULL, "dB", 0 },
    { "RTTY baud", T_ENUM,  1, F(rtty_baud_i), 0, 3, 1, BAUDN, NULL, 0 },        /* a tap steps through */
    { "RTTY shift", T_ENUM, 1, F(rtty_shift_i), 0, 5, 1, SHIFTN, NULL, 0 },
    { "RTTY reverse", T_ENUM, 1, F(rtty_rev), 0, 2, 1, REVN, NULL, 0 },
};
static const char *const DECN[DEC_COUNT] = { "OFF", "CW", "RTTY", "FT8", "FT4", "WSPR", "SONDE", "HORUS",
                                              "APRS", "AIS", "POCSAG", "SSTV", "MESH", "NAVTEX", "WEFAX", "M17" };
static const char *const SONDEN[SONDE_COUNT] = { "RS41", "iMet-4", "C50" };
static const char *dec_label(int i)              /* a decoder button: CW shows its variant */
{
    if (i == DEC_CW && S->cw_deep) return "CW-DEEP";
    if (i == DEC_RTTY && S->rtty_deep) return "RTTY-DEEP";
    return DECN[i];
}
static const char *dec_name(void)                /* the decoder as shown: SONDE shows its type */
{
    if (S->decoder == DEC_SONDE && S->sonde_type < SONDE_COUNT) return SONDEN[S->sonde_type];
    return dec_label(S->decoder);
}

static const tile_t *tiles(view_t v, int *n)
{
    switch (v) {
    case V_HARD:   *n = (int)(sizeof T_HARD / sizeof T_HARD[0]); return T_HARD;
    case V_AUDIO:  *n = (int)(sizeof T_AUDIO / sizeof T_AUDIO[0]); return T_AUDIO;
    case V_VISUAL: *n = (int)(sizeof T_VISUAL / sizeof T_VISUAL[0]); return T_VISUAL;
    case V_MODE:   *n = (int)(sizeof T_MODE / sizeof T_MODE[0]); return T_MODE;
    default: *n = 0; return NULL;
    }
}

static int32_t tget(const tile_t *t)
{
    const uint8_t *p = (const uint8_t *)S + t->off;
    switch (t->sz) {
    case 1: return *p;
    case 2: return *(const int8_t *)p;
    case 3: { uint16_t v; memcpy(&v, p, 2); return v; }
    case 4: { int32_t v; memcpy(&v, p, 4); return v; }
    }
    return 0;
}
static void tset(const tile_t *t, int32_t v)
{
    if (v < t->mn) v = t->mn;
    if (v > t->mx) v = t->mx;
    uint8_t *p = (uint8_t *)S + t->off;
    switch (t->sz) {
    case 1: *p = (uint8_t)v; break;
    case 2: *(int8_t *)p = (int8_t)v; break;
    case 3: { uint16_t u = (uint16_t)v; memcpy(p, &u, 2); break; }
    case 4: memcpy(p, &v, 4); break;
    }
}

#define TILE_W 90
#define TILE_H 50
#define TILE_X0 8
#define TILE_DX 94
#define TILE_Y0 (CONT_Y + 22)
#define TILE_DY 56
#define TILES_PER_ROW 5

static void tile_rect(int i, int *x, int *y) { *x = TILE_X0 + (i % TILES_PER_ROW) * TILE_DX; *y = TILE_Y0 + (i / TILES_PER_ROW) * TILE_DY; }

static void tile_value(const tile_t *t, char *b, size_t n)
{
    int32_t v = tget(t);
    switch (t->kind) {
    case T_TOGGLE: case T_ENUM: snprintf(b, n, "%s", t->names[v]); break;
    case T_INT:
        if (t->unit && t->unit[0]) snprintf(b, n, "%ld %s", (long)v, t->unit); else snprintf(b, n, "%ld", (long)v);
        if (t->off == F(reduce_time) || t->off == F(sleep_time)) { if (v == 0) snprintf(b, n, "OFF"); }
        if (t->off == F(rf_gain) && v >= 60) snprintf(b, n, "AGC");
        break;
    case T_DECODER: snprintf(b, n, "%s", dec_name()); break;
    default: b[0] = 0; break;
    }
}

static void draw_tile(view_t v, int i)
{
    int n; const tile_t *t = tiles(v, &n);
    if (!t || i >= n) return;
    int x, y; tile_rect(i, &x, &y);
    const tile_t *ti = &t[i];
    bool active = (ti->kind == T_MODESEL && S->mode == ti->act);
    gfx_fill(x, y, TILE_W, TILE_H, TILE_BG);
    gfx_rect(x, y, TILE_W, TILE_H, i == s_sel ? GREEN : GRID);
    if (i == s_sel) gfx_rect(x + 1, y + 1, TILE_W - 2, TILE_H - 2, GREEN);
    if (ti->kind == T_MODESEL || ti->kind == T_ACTION) {
        const char *lb = (ti->kind == T_MODESEL && ti->act == DM_AM) ? ui_am_name() : ti->label;
        const gfx_font_t *fn = gfx_text_width(&font_med, lb) <= TILE_W - 6 ? &font_med : &font_small;   /* "Set Clock" */
        int w = gfx_text_width(fn, lb);
        if (ti->kind == T_ACTION && ti->act == ACT_GRID) {          /* the label and the locator under it */
            const char *q = S->qth[0] ? S->qth : "not set";
            gfx_text(x + (TILE_W - w) / 2, y + 7, fn, lb, FG, TILE_BG);
            gfx_text(x + (TILE_W - tiny_w(q)) / 2, y + 30, &font_tiny, q, S->qth[0] ? TILE_LBL : RGB(170, 170, 170), TILE_BG);
            return;
        }
        if (ti->kind == T_ACTION && ti->act == ACT_FILTER) {        /* drawn as a setting: the label, the passband */
            char q[24]; snprintf(q, sizeof q, "%d-%d", S->bw_lo[S->mode], S->bw_hi[S->mode]);
            gfx_text(x + (TILE_W - tiny_w(lb)) / 2, y + 6, &font_tiny, lb, TILE_LBL, TILE_BG);
            int qw = gfx_text_width(&font_small, q);
            if (qw > TILE_W - 4) gfx_text(x + (TILE_W - tiny_w(q)) / 2, y + 28, &font_tiny, q, FG, TILE_BG);
            else gfx_text(x + (TILE_W - qw) / 2, y + 24, &font_small, q, FG, TILE_BG);
            return;
        }
        gfx_text(x + (TILE_W - w) / 2, y + (fn == &font_med ? 8 : 14), fn, lb, FG, TILE_BG);
        if (ti->kind == T_MODESEL) gfx_fill(x + 25, y + TILE_H - 8, TILE_W - 50, 3, active ? GREEN : RGB(40, 80, 40));
        return;
    }
    char val[24]; tile_value(ti, val, sizeof val);
    int lw = tiny_w(ti->label);
    gfx_text(x + (TILE_W - lw) / 2, y + 6, &font_tiny, ti->label, TILE_LBL, TILE_BG);
    int vw = gfx_text_width(&font_small, val);
    if (vw > TILE_W - 4) { vw = tiny_w(val); gfx_text(x + (TILE_W - vw) / 2, y + 28, &font_tiny, val, FG, TILE_BG); }
    else gfx_text(x + (TILE_W - vw) / 2, y + 24, &font_small, val, FG, TILE_BG);
}

static void title(const char *t)
{
    gfx_fill(0, CONT_Y, 480, CONT_H, BG);
    gfx_fill(0, CONT_Y + 1, 480, 1, GRID);
    int w = gfx_text_width(&font_small, t);
    gfx_fill(0, CONT_Y + 19, 480, 1, GRID);
    gfx_text((480 - w) / 2, CONT_Y + 2, &font_small, t, FG, BG);
}

/* ---------------------------------------------------------------- BAND */
static void draw_mem(int cell)
{
    int i = cell - s_band_page * 10;
    int x, y; tile_rect(i, &x, &y);
    const mem_cell_t *m = &S->mem[cell];
    gfx_fill(x, y, TILE_W, TILE_H, TILE_BG);
    gfx_rect(x, y, TILE_W, TILE_H, (m->used && m->freq_hz == S->freq_hz) ? GREEN : GRID);
    char l[16], v[24];
    snprintf(l, sizeof l, "M%d", cell + 1);
    if (m->used) snprintf(v, sizeof v, "%lu.%03lu", (unsigned long)(m->freq_hz / 1000000u), (unsigned long)(m->freq_hz / 1000u % 1000u));
    else snprintf(v, sizeof v, "---");
    gfx_text(x + (TILE_W - tiny_w(l)) / 2, y + 6, &font_tiny, l, TILE_LBL, TILE_BG);
    int vw = gfx_text_width(&font_small, v);
    gfx_text(x + (TILE_W - vw) / 2, y + 24, &font_small, v, FG, TILE_BG);
    if (m->used) {
        const char *mn = ui_mode_name(m->mode);
        gfx_text(x + TILE_W - tiny_w(mn) - 3, y + 6, &font_tiny, mn, DIM, TILE_BG);
    }
}

/* ---------------------------------------------------------------- keypad */
static const char *const KEYS[16] = { "1", "2", "3", "MHz", "4", "5", "6", "kHz", "7", "8", "9", "CLR", ".", "0", "<", "X" };
static void key_rect(int i, int *x, int *y, int *w, int *h)
{
    *w = 110; *h = 40;
    *x = 10 + (i % 4) * 116; *y = CONT_Y + 24 + (i / 4) * 42;
}
static void draw_keypad(void)
{
    char t[40]; snprintf(t, sizeof t, "FREQUENCY: %s_", s_keys);
    title(t);
    for (int i = 0; i < 16; ++i) {
        int x, y, w, h; key_rect(i, &x, &y, &w, &h);
        gfx_fill(x, y, w, h, TILE_BG); gfx_rect(x, y, w, h, GRID);
        int tw = gfx_text_width(&font_med, KEYS[i]);
        gfx_text(x + (w - tw) / 2, y + 8, &font_med, KEYS[i], (i % 4 == 3) ? TILE_LBL : FG, TILE_BG);
    }
}

/* ---------------------------------------------------------------- decoder choice
 * The Decoder tile (MODE) opens this: one button per decoder, 4 x 4 like the
 * keypad. A tap selects and goes back to MODE; the volume knob steps through.
 * SONDE opens a second screen (V_SONDE) to choose the radiosonde type. The CW
 * and RTTY buttons toggle: a tap on CW while CW is the decoder swaps CW and
 * CW-DEEP (the DeepCW neural decoder), on RTTY while RTTY is the decoder RTTY
 * and RTTY-DEEP (our neural RTTY model); otherwise they select it as it was last. */
static void dec_rect(int i, int *x, int *y, int *w, int *h) { key_rect(i, x, y, w, h); }
/* the buttons in screen order (HORUS is on the SONDE screen) */
static const uint8_t DEC_SLOT[] = { DEC_OFF, DEC_CW, DEC_RTTY, DEC_FT8, DEC_FT4, DEC_WSPR, DEC_SONDE, DEC_APRS,
                                    DEC_AIS, DEC_POCSAG, DEC_SSTV, DEC_MESH, DEC_NAVTEX, DEC_WEFAX, DEC_M17 };
#define NSLOT ((int)(sizeof DEC_SLOT / sizeof DEC_SLOT[0]))
static int slot_of(int dec)                      /* HORUS: the SONDE button */
{
    if (dec == DEC_HORUS) dec = DEC_SONDE;
    for (int i = 0; i < NSLOT; ++i) if (DEC_SLOT[i] == dec) return i;
    return 0;
}
static void draw_decbtn(int slot)
{
    int x, y, w, h; dec_rect(slot, &x, &y, &w, &h);
    int d = DEC_SLOT[slot];
    const char *lb = d == DEC_OFF ? "None" : dec_label(d);
    bool on = slot_of(S->decoder) == slot;
    gfx_fill(x, y, w, h, TILE_BG);
    gfx_rect(x, y, w, h, on ? GREEN : GRID);
    int tw = gfx_text_width(&font_med, lb);
    gfx_text(x + (w - tw) / 2, y + 6, &font_med, lb, FG, TILE_BG);
    gfx_fill(x + 30, y + h - 6, w - 60, 3, on ? GREEN : RGB(40, 80, 40));
}
static void draw_decoders(void)
{
    title("SELECT DECODER");
    for (int i = 0; i < NSLOT; ++i) draw_decbtn(i);
}

/* SONDE screen: the radiosonde types and HORUS (amateur balloons), one button each in
 * a row, a line about each below; Back returns to the decoder screen. A tap selects
 * (SONDE with that type, or HORUS) and goes back to MODE. */
#define SB_HORUS   SONDE_COUNT
#define SONDE_BACK (SONDE_COUNT + 1)
static void sonde_rect(int i, int *x, int *y, int *w, int *h)
{
    *w = 88; *h = 40; *x = 8 + i * 94; *y = CONT_Y + 24;
}
static bool sonde_on(int i)
{
    if (i == SB_HORUS) return S->decoder == DEC_HORUS;
    return i < SONDE_COUNT && S->decoder == DEC_SONDE && S->sonde_type == i;
}
static void draw_sondebtn(int i)
{
    int x, y, w, h; sonde_rect(i, &x, &y, &w, &h);
    const char *lb = i == SONDE_BACK ? "Back" : i == SB_HORUS ? "HORUS" : SONDEN[i];
    bool on = sonde_on(i);
    gfx_fill(x, y, w, h, TILE_BG);
    gfx_rect(x, y, w, h, on ? GREEN : GRID);
    int tw = gfx_text_width(&font_med, lb);
    gfx_text(x + (w - tw) / 2, y + 6, &font_med, lb, FG, TILE_BG);
    if (i != SONDE_BACK) gfx_fill(x + 24, y + h - 6, w - 48, 3, on ? GREEN : RGB(40, 80, 40));
}
static void draw_sondes(void)
{
    static const char *const D[SONDE_COUNT + 1] = {
        "RS41    Vaisala, GFSK 4800 Bd, 400-406 MHz",
        "iMet-4  InterMet, AFSK 1200 Bd, 400-406 MHz",
        "C50     Meteolabor SRS-C50, AFSK 2400 Bd",
        "HORUS   amateur balloons: Horus v1/v2, RTTY (USB)",
    };
    title("SELECT RADIOSONDE");
    for (int i = 0; i <= SONDE_BACK; ++i) draw_sondebtn(i);
    for (int i = 0; i <= SONDE_COUNT; ++i)
        gfx_text(14, CONT_Y + 24 + 42 + 8 + i * 21, &font_small, D[i], FG, BG);
    gfx_text(14, CONT_Y + 24 + 42 + 8 + (SONDE_COUNT + 1) * 21 + 4, &font_small,
             "With a fix: a QR code of the position.", GRID, BG);
}

/* ---------------------------------------------------------------- CLOCK screen
 * HARD > Set Clock: hours, minutes, seconds (UTC), each with an up arrow above and a
 * down arrow below; tap a value (or an arrow) to give it to the volume knob. Set
 * writes the time and returns to HARD; Back returns without a change. */
#define CLK_X(f)  (16 + (f) * 108)
#define CLK_W     90
#define CLK_UP_Y  (CONT_Y + 26)
#define CLK_AR_H  44
#define CLK_V_Y   (CLK_UP_Y + CLK_AR_H + 4)
#define CLK_V_H   56
#define CLK_DN_Y  (CLK_V_Y + CLK_V_H + 4)
#define CLK_BX    352
#define CLK_BW    116
#define CLK_SET_Y CLK_UP_Y
#define CLK_BACK_Y (CLK_DN_Y - 6)
#define CLK_BH    (CLK_AR_H + 6)
static const int CLK_MAX[3] = { 24, 60, 60 };

static void tri(int cx, int y, int h, bool up, gfx_color_t c)   /* filled triangle, apex up or down */
{
    for (int r = 0; r < h; ++r) {
        int w = 1 + 2 * (up ? r : h - 1 - r);
        gfx_fill(cx - w / 2, y + r, w, 1, c);
    }
}
static void draw_clock_field(int f)
{
    int x = CLK_X(f);
    gfx_fill(x, CLK_UP_Y, CLK_W, CLK_AR_H, TILE_BG); gfx_rect(x, CLK_UP_Y, CLK_W, CLK_AR_H, GRID);
    tri(x + CLK_W / 2, CLK_UP_Y + 10, 24, true, FG);
    gfx_fill(x, CLK_DN_Y, CLK_W, CLK_AR_H, TILE_BG); gfx_rect(x, CLK_DN_Y, CLK_W, CLK_AR_H, GRID);
    tri(x + CLK_W / 2, CLK_DN_Y + 10, 24, false, FG);
    bool sel = f == s_clock_f;
    gfx_fill(x, CLK_V_Y, CLK_W, CLK_V_H, BG);
    gfx_rect(x, CLK_V_Y, CLK_W, CLK_V_H, sel ? GREEN : GRID);
    if (sel) gfx_rect(x + 1, CLK_V_Y + 1, CLK_W - 2, CLK_V_H - 2, GREEN);
    char t[4]; snprintf(t, sizeof t, "%02d", s_clock[f]);
    gfx_text(x + (CLK_W - gfx_text_width(&font_big, t)) / 2, CLK_V_Y + (CLK_V_H - font_big.h) / 2, &font_big, t, FREQ_C, BG);
}
static void clock_button(int y, const char *lb)
{
    gfx_fill(CLK_BX, y, CLK_BW, CLK_BH, TILE_BG); gfx_rect(CLK_BX, y, CLK_BW, CLK_BH, GRID);
    gfx_text(CLK_BX + (CLK_BW - gfx_text_width(&font_med, lb)) / 2, y + (CLK_BH - font_med.h) / 2, &font_med, lb, FG, TILE_BG);
}
static void draw_clock(void)
{
    title("SET CLOCK (UTC)");
    for (int f = 0; f < 3; ++f) draw_clock_field(f);
    for (int f = 0; f < 2; ++f) {                        /* the colons */
        int cx = CLK_X(f) + CLK_W + 9;
        gfx_fill(cx - 2, CLK_V_Y + 18, 5, 5, FG); gfx_fill(cx - 2, CLK_V_Y + 34, 5, 5, FG);
    }
    clock_button(CLK_SET_Y, "Set");
    clock_button(CLK_BACK_Y, "Back");
    gfx_text(CLK_BX, CLK_SET_Y + CLK_BH + 8, &font_small, "Knob: the", GRID, BG);
    gfx_text(CLK_BX, CLK_SET_Y + CLK_BH + 8 + font_small.h, &font_small, "green field", GRID, BG);
}
static void clock_step(int f, int d)
{
    s_clock[f] = ((s_clock[f] + d) % CLK_MAX[f] + CLK_MAX[f]) % CLK_MAX[f];
}
static ui_action_t tap_clock(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (x >= CLK_BX && x < CLK_BX + CLK_BW) {
        if (y >= CLK_SET_Y && y < CLK_SET_Y + CLK_BH) {
            a.kind = UIA_SET_CLOCK; a.arg = s_clock[0] * 3600 + s_clock[1] * 60 + s_clock[2];
        } else if (!(y >= CLK_BACK_Y && y < CLK_BACK_Y + CLK_BH)) return a;
        s_haptic = true;
        s_view = V_HARD; s_sel = -1; s_content_dirty = true;
        return a;
    }
    for (int f = 0; f < 3; ++f) {
        if (x < CLK_X(f) || x >= CLK_X(f) + CLK_W) continue;
        int d = (y >= CLK_UP_Y && y < CLK_UP_Y + CLK_AR_H) ? 1 : (y >= CLK_DN_Y && y < CLK_DN_Y + CLK_AR_H) ? -1 : 0;
        if (!d && !(y >= CLK_V_Y && y < CLK_V_Y + CLK_V_H)) return a;
        s_haptic = true;
        int old = s_clock_f; s_clock_f = f;
        if (d) clock_step(f, d);
        if (old != f) draw_clock_field(old);
        draw_clock_field(f);
        return a;
    }
    return a;
}

/* ---------------------------------------------------------------- FILTER BANDWIDTH screen
 * AUDIO > Filter BW: the low and high audio edges of the current mode's filter (Hz), each
 * with an up arrow above and a down arrow below (50 Hz a tap). The knobs change them as
 * the FLT box does on the main screen: Frequency the low edge, Volume the high edge.
 * Back returns to AUDIO. */
#define FB_X(f)   (24 + (f) * 164)
#define FB_W      130
#define FB_LBL_Y  (CONT_Y + 26)
#define FB_UP_Y   (FB_LBL_Y + 20)
#define FB_AR_H   38
#define FB_V_Y    (FB_UP_Y + FB_AR_H + 4)
#define FB_V_H    50
#define FB_DN_Y   (FB_V_Y + FB_V_H + 4)
#define FB_STEP   50
static int s_fb_shown[2] = { -1, -1 };          /* the edges on screen, to redraw on a change */

static int16_t *fb_edge(int f) { return f ? &S->bw_hi[S->mode] : &S->bw_lo[S->mode]; }
static void draw_fb_value(int f)
{
    int x = FB_X(f), v = *fb_edge(f);
    s_fb_shown[f] = v;
    gfx_fill(x, FB_V_Y, FB_W, FB_V_H, BG);
    gfx_rect(x, FB_V_Y, FB_W, FB_V_H, GRID);
    char t[8]; snprintf(t, sizeof t, "%d", v);
    int tw = gfx_text_width(&font_big, t), uw = gfx_text_width(&font_small, "Hz");
    int tx = x + (FB_W - tw - 4 - uw) / 2;
    gfx_text(tx, FB_V_Y + (FB_V_H - font_big.h) / 2, &font_big, t, FREQ_C, BG);
    gfx_text(tx + tw + 4, FB_V_Y + FB_V_H - 8 - font_small.h, &font_small, "Hz", FG, BG);
}
static void draw_filter(void)
{
    title("FILTER BANDWIDTH");
    static const char *const LB[2] = { "Low", "High" };
    for (int f = 0; f < 2; ++f) {
        int x = FB_X(f);
        gfx_text(x + (FB_W - gfx_text_width(&font_small, LB[f])) / 2, FB_LBL_Y, &font_small, LB[f], TILE_LBL, BG);
        gfx_fill(x, FB_UP_Y, FB_W, FB_AR_H, TILE_BG); gfx_rect(x, FB_UP_Y, FB_W, FB_AR_H, GRID);
        tri(x + FB_W / 2, FB_UP_Y + 9, 20, true, FG);
        gfx_fill(x, FB_DN_Y, FB_W, FB_AR_H, TILE_BG); gfx_rect(x, FB_DN_Y, FB_W, FB_AR_H, GRID);
        tri(x + FB_W / 2, FB_DN_Y + 9, 20, false, FG);
        draw_fb_value(f);
    }
    gfx_fill(CLK_BX, FB_UP_Y, CLK_BW, CLK_BH, TILE_BG); gfx_rect(CLK_BX, FB_UP_Y, CLK_BW, CLK_BH, GRID);
    gfx_text(CLK_BX + (CLK_BW - gfx_text_width(&font_med, "Back")) / 2, FB_UP_Y + (CLK_BH - font_med.h) / 2, &font_med, "Back", FG, TILE_BG);
    char m[16]; snprintf(m, sizeof m, "%s filter", S->mode == DM_AM ? ui_am_name() : ui_mode_name(S->mode));
    static const char *const K[] = { "Knobs:", "Freq: Low", "Vol: High" };
    int ty = FB_UP_Y + CLK_BH + 8;
    gfx_text(CLK_BX, ty, &font_small, m, FG, BG);
    for (int i = 0; i < 3; ++i) gfx_text(CLK_BX, ty + (i + 1) * font_small.h + 6, &font_small, K[i], GRID, BG);
}
static void filter_changed(void)                 /* from the knobs: redraw the edges that moved */
{
    for (int f = 0; f < 2; ++f) if (*fb_edge(f) != s_fb_shown[f]) draw_fb_value(f);
}
static ui_action_t tap_filter(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (x >= CLK_BX && x < CLK_BX + CLK_BW && y >= FB_UP_Y && y < FB_UP_Y + CLK_BH) {   /* Back */
        s_haptic = true;
        s_view = V_AUDIO; s_sel = -1; s_content_dirty = true;
        return a;
    }
    for (int f = 0; f < 2; ++f) {
        if (x < FB_X(f) || x >= FB_X(f) + FB_W) continue;
        int d = (y >= FB_UP_Y && y < FB_UP_Y + FB_AR_H) ? 1 : (y >= FB_DN_Y && y < FB_DN_Y + FB_AR_H) ? -1 : 0;
        if (!d) return a;
        s_haptic = true;
        int16_t *e = fb_edge(f);
        *e = (int16_t)(*e + d * FB_STEP);
        settings_sanitize(S);                       /* limits; the high edge stays 50 Hz above the low */
        filter_changed();
        return a;
    }
    return a;
}

/* ---------------------------------------------------------------- GRID screen
 * HARD > Set Grid: the six characters of a Maidenhead locator (field A-R, square 0-9,
 * subsquare a-x), each with an up arrow above and a down arrow below, laid out as the
 * CLOCK screen; tap a character (or an arrow) to give it to the volume knob. The centre
 * of the subsquare shows under them. Set writes settings.qth and returns to HARD (an
 * 8-character locator that starts with the same six is kept); Back returns without a
 * change. */
#define GRD_X(f)  (8 + (f) * 52 + ((f) / 2) * 12)
#define GRD_W     46
static const int  GRD_N[6]  = { 18, 18, 10, 10, 24, 24 };
static const char GRD_C0[6] = { 'A', 'A', '0', '0', 'a', 'a' };

static void grid_from_qth(void)
{
    static const int DEF[6] = { 0, 0, 0, 0, 0, 0 };                 /* AA00aa when unset */
    memcpy(s_grid, DEF, sizeof s_grid);
    const char *q = S->qth;
    int up[6];
    for (int f = 0; f < 6; ++f) {
        int c = (unsigned char)q[f];
        if (f < 4 && !c) return;                                  /* fewer than 4: unset */
        if (f >= 4 && !c) { up[4] = up[5] = 11; break; }          /* 4 only: the square's centre, ll */
        if (f >= 4 || f < 2) c = (c >= 'a' && c <= 'z') ? c - 'a' : (c >= 'A' && c <= 'Z') ? c - 'A' : -1;
        else c = (c >= '0' && c <= '9') ? c - '0' : -1;
        if (c < 0 || c >= GRD_N[f]) return;
        up[f] = c;
    }
    memcpy(s_grid, up, sizeof s_grid);
}
static void grid_text(char *t)                                     /* 7 bytes */
{
    for (int f = 0; f < 6; ++f) t[f] = (char)(GRD_C0[f] + s_grid[f]);
    t[6] = 0;
}
static void draw_grid_centre(void)
{
    double lon = s_grid[0] * 20.0 - 180.0 + s_grid[2] * 2.0 + s_grid[4] * (5.0 / 60.0) + 2.5 / 60.0;
    double lat = s_grid[1] * 10.0 - 90.0 + s_grid[3] * 1.0 + s_grid[5] * (2.5 / 60.0) + 1.25 / 60.0;
    char t[48];
    snprintf(t, sizeof t, "centre %.3f %c  %.3f %c", lat < 0 ? -lat : lat, lat < 0 ? 'S' : 'N', lon < 0 ? -lon : lon, lon < 0 ? 'W' : 'E');
    int y = CLK_DN_Y + CLK_AR_H + 1;                               /* 249 .. 263: the content's last rows */
    gfx_fill(0, y, CLK_BX - 4, font_tiny.h, BG);
    gfx_text(GRD_X(0), y, &font_tiny, t, RGB(170, 170, 170), BG);
}
static void draw_grid_field(int f)
{
    int x = GRD_X(f);
    gfx_fill(x, CLK_UP_Y, GRD_W, CLK_AR_H, TILE_BG); gfx_rect(x, CLK_UP_Y, GRD_W, CLK_AR_H, GRID);
    tri(x + GRD_W / 2, CLK_UP_Y + 12, 20, true, FG);
    gfx_fill(x, CLK_DN_Y, GRD_W, CLK_AR_H, TILE_BG); gfx_rect(x, CLK_DN_Y, GRD_W, CLK_AR_H, GRID);
    tri(x + GRD_W / 2, CLK_DN_Y + 12, 20, false, FG);
    bool sel = f == s_grid_f;
    gfx_fill(x, CLK_V_Y, GRD_W, CLK_V_H, BG);
    gfx_rect(x, CLK_V_Y, GRD_W, CLK_V_H, sel ? GREEN : GRID);
    if (sel) gfx_rect(x + 1, CLK_V_Y + 1, GRD_W - 2, CLK_V_H - 2, GREEN);
    char t[2] = { (char)(GRD_C0[f] + s_grid[f]), 0 };
    gfx_text(x + (GRD_W - gfx_text_width(&font_big, t)) / 2, CLK_V_Y + (CLK_V_H - font_big.h) / 2, &font_big, t, FREQ_C, BG);
}
/* ---------------------------------------------------------------- HW STATUS */
static const ui_hw_t *s_hw;
static bool s_hw_dirty;
void ui_hw_attach(const ui_hw_t *hw) { s_hw = hw; }
bool ui_hw_shown(void) { return s_view == V_HW; }
void ui_hw_updated(void) { s_hw_dirty = true; }
#define HW_Y0  (CONT_Y + 24)
#define HW_DY  19
static void draw_hw_lines(void)
{
    s_hw_dirty = false;
    if (!s_hw) return;
    for (int c = 0; c < 2; ++c)
        for (int r = 0; r < UI_HW_ROWS; ++r) {
            const char *t = s_hw->line[c][r];
            int x = c ? 248 : 8, y = HW_Y0 + r * HW_DY, n = (int)strnlen(t, UI_HW_CHARS);
            char lab[10]; int nl = n < 9 ? n : 9;
            memcpy(lab, t, (size_t)nl); lab[nl] = 0;
            gfx_text_field(x, y, &font_small, lab, 9, TILE_LBL, BG);
            gfx_text_field(x + 9 * font_small.w, y, &font_small, n > 9 ? t + 9 : "", UI_HW_CHARS - 9, FG, BG);
        }
}
static void draw_hw(void)
{
    title("HW STATUS  (tap to go back)");
    gfx_fill(240, HW_Y0, 1, UI_HW_ROWS * HW_DY - 3, GRID);
    draw_hw_lines();
}

static void draw_grid(void)
{
    title("SET GRID (MAIDENHEAD LOCATOR)");
    for (int f = 0; f < 6; ++f) draw_grid_field(f);
    draw_grid_centre();
    clock_button(CLK_SET_Y, "Set");
    clock_button(CLK_BACK_Y, "Back");
    gfx_text(CLK_BX, CLK_SET_Y + CLK_BH + 8, &font_small, "Knob: the", GRID, BG);
    gfx_text(CLK_BX, CLK_SET_Y + CLK_BH + 8 + font_small.h, &font_small, "green field", GRID, BG);
}
static void grid_step(int f, int d)
{
    s_grid[f] = ((s_grid[f] + d) % GRD_N[f] + GRD_N[f]) % GRD_N[f];
}
static ui_action_t tap_grid(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (x >= CLK_BX && x < CLK_BX + CLK_BW) {
        if (y >= CLK_SET_Y && y < CLK_SET_Y + CLK_BH) {
            char t[7]; grid_text(t);
            bool keep = strlen(S->qth) == 8;                       /* PF95hb12: keep its last pair */
            for (int i = 0; i < 6 && keep; ++i) keep = (S->qth[i] | 0x20) == (t[i] | 0x20);
            if (!keep) { memset(S->qth, 0, sizeof S->qth); memcpy(S->qth, t, 6); }
            a.kind = UIA_SET_GRID;
        } else if (!(y >= CLK_BACK_Y && y < CLK_BACK_Y + CLK_BH)) return a;
        s_haptic = true;
        s_view = V_HARD; s_sel = -1; s_content_dirty = true;
        return a;
    }
    for (int f = 0; f < 6; ++f) {
        if (x < GRD_X(f) || x >= GRD_X(f) + GRD_W) continue;
        int d = (y >= CLK_UP_Y && y < CLK_UP_Y + CLK_AR_H) ? 1 : (y >= CLK_DN_Y && y < CLK_DN_Y + CLK_AR_H) ? -1 : 0;
        if (!d && !(y >= CLK_V_Y && y < CLK_V_Y + CLK_V_H)) return a;
        s_haptic = true;
        int old = s_grid_f; s_grid_f = f;
        if (d) { grid_step(f, d); draw_grid_centre(); }
        if (old != f) draw_grid_field(old);
        draw_grid_field(f);
        return a;
    }
    return a;
}

/* ---------------------------------------------------------------- SSTV picture
 * The application owns the picture (RGB565, UI_SSTV_W x UI_SSTV_H, heap) and
 * tells the UI which rows changed. Main view: the picture scaled 11/16 (220 x 176)
 * left of a text panel; tap it for the full-size picture (V_SSTV), tap again to
 * return. */
#define SSTV_TW   220                        /* thumbnail: 320 x 256 * 11/16 */
#define SSTV_TH   176
#define SSTV_TX   0
#define SSTV_PX   (SSTV_TW + 6)              /* text panel */
#define SSTV_LINES 9
static const uint16_t *s_img;
static int  s_img_r0 = 0, s_img_r1 = 0;      /* dirty source rows [r0, r1) */
static bool s_img_full_dirty;
static char s_sstv_txt[SSTV_LINES][32];
static bool s_sstv_txt_dirty;
static bool s_need_full;                     /* leaving the full-screen picture: redraw all */

static bool sstv_layout(void) { return s_img && (S->decoder == DEC_SSTV || S->decoder == DEC_WEFAX); }

void ui_sstv_attach(const uint16_t *img)
{
    s_img = img; s_img_r0 = 0; s_img_r1 = UI_SSTV_H;
    memset(s_sstv_txt, 0, sizeof s_sstv_txt);
    if (!img && s_view == V_SSTV) { s_view = V_MAIN; s_need_full = true; }
    s_content_dirty = true;
}

void ui_sstv_rows(int r0, int r1)
{
    if (r0 < 0) r0 = 0;
    if (r1 > UI_SSTV_H) r1 = UI_SSTV_H;
    if (r0 >= r1) return;
    if (s_img_r0 >= s_img_r1) { s_img_r0 = r0; s_img_r1 = r1; return; }
    if (r0 < s_img_r0) s_img_r0 = r0;
    if (r1 > s_img_r1) s_img_r1 = r1;
}

void ui_sstv_text(int line, const char *t)
{
    if (line < 0 || line >= SSTV_LINES) return;
    if (strncmp(s_sstv_txt[line], t, sizeof s_sstv_txt[0] - 1)) {
        snprintf(s_sstv_txt[line], sizeof s_sstv_txt[0], "%s", t);
        s_sstv_txt_dirty = true;
    }
}

typedef struct { int d0, num, den; } img_ctx;  /* window row r = dest row d0 + r -> src row (d0 + r) * num / den */

static void row_img(int row, uint8_t *p, int w, void *vctx)
{
    const img_ctx *c = vctx;
    int sy = (c->d0 + row) * c->num / c->den;
    if (sy >= UI_SSTV_H) sy = UI_SSTV_H - 1;
    const uint16_t *src = s_img + (size_t)sy * UI_SSTV_W;
    for (int x = 0; x < w; ++x) {
        int sx = x * c->num / c->den;
        uint16_t v = src[sx < UI_SSTV_W ? sx : UI_SSTV_W - 1];
        gfx_put(p + x * 3, RGB((v >> 8) & 0xf8, (v >> 3) & 0xfc, (v << 3) & 0xf8));
    }
}

/* Draw source rows [r0, r1) of the picture scaled by den/num (num/den source px per
 * screen px), the picture's top-left at (x, y). */
static void draw_img_rows(int x, int y, int num, int den, int r0, int r1)
{
    int dh = UI_SSTV_H * den / num, dw = UI_SSTV_W * den / num;
    int d0 = r0 * den / num, d1 = (r1 * den + num - 1) / num;
    if (d1 > dh) d1 = dh;
    if (d0 >= d1 || !s_img) return;
    img_ctx c = { d0, num, den };
    gfx_rows(x, y + d0, dw, d1 - d0, row_img, &c);
}

static void draw_sstv_panel(bool all)
{
    if (!all && !s_sstv_txt_dirty) return;
    s_sstv_txt_dirty = false;
    int y0 = CONT_Y + INFO_H;
    for (int i = 0; i < SSTV_LINES; ++i)
        gfx_text_field(SSTV_PX, y0 + 2 + i * 19, &font_small, s_sstv_txt[i], (480 - SSTV_PX) / font_small.w,
                       i == 0 ? TILE_LBL : FG, BG);
}

static void draw_sstv_main(bool all)
{
    int y0 = CONT_Y + INFO_H;
    if (all) { s_img_r0 = 0; s_img_r1 = UI_SSTV_H; }
    if (s_img_r0 < s_img_r1) {
        draw_img_rows(SSTV_TX, y0, 16, 11, s_img_r0, s_img_r1);
        s_img_r0 = s_img_r1 = 0;
    }
    draw_sstv_panel(all);
}

#define SSTV_FX ((480 - UI_SSTV_W) / 2)
#define SSTV_FY (320 - UI_SSTV_H - 4)
static void draw_sstv_full(void)
{
    if (s_img_full_dirty) {
        s_img_full_dirty = false;
        gfx_fill(0, 0, 480, 320, BG);
        gfx_text(SSTV_FX, 6, &font_small, s_sstv_txt[0], TILE_LBL, BG);
        gfx_text(480 - SSTV_FX - gfx_text_width(&font_small, "tap: back"), 6, &font_small, "tap: back", DIM, BG);
        s_img_r0 = 0; s_img_r1 = UI_SSTV_H;
    }
    if (s_img_r0 < s_img_r1) { draw_img_rows(SSTV_FX, SSTV_FY, 1, 1, s_img_r0, s_img_r1); s_img_r0 = s_img_r1 = 0; }
}

/* ---------------------------------------------------------------- balloon QR code
 * A radiosonde or HORUS decoder with a fix: a QR code of "geo:lat,lon" at the left of
 * the panorama's place (white, 4-module quiet zone, as large as fits), the decoder's
 * lines at its right, wrapped, and the URI under them. Each module is drawn light or
 * dark in place, so a new position redraws without a flash. */
static bool    s_geo_ok, s_geo_dirty, s_geo_on;     /* have one / QR changed / layout shown */
static uint8_t s_geo_dec;                           /* the decoder it came from */
static char    s_geo_txt[32];
static uint8_t s_qr[QR_MAX_SIZE * QR_MAX_SIZE];
static int     s_qr_n;

static bool geo_layout(void)
{
    return s_geo_ok && s_qr_n && s_geo_dec == S->decoder && (S->decoder == DEC_SONDE || S->decoder == DEC_HORUS);
}

void ui_geo_set(double lat, double lon)
{
    if (!(lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0)) return;
    if (lat == 0.0 && lon == 0.0) return;              /* payloads send 0,0 before GPS lock */
    char t[32];
    snprintf(t, sizeof t, "geo:%.5f,%.5f", lat, lon);
    if (s_geo_ok && s_geo_dec == S->decoder && !strcmp(t, s_geo_txt)) return;
    int n = 0;
    if (!qr_encode(t, s_qr, &n)) return;
    if (n != s_qr_n) s_content_dirty = true;            /* another size: clear the area */
    s_qr_n = n;
    snprintf(s_geo_txt, sizeof s_geo_txt, "%s", t);
    s_geo_ok = true; s_geo_dec = S->decoder; s_geo_dirty = true; s_dec_dirty = true;
}

void ui_geo_clear(void)
{
    if (s_geo_ok) s_content_dirty = true;
    s_geo_ok = false; s_geo_txt[0] = 0;
}

static int geo_scale(int *x0, int *y0)                  /* module size; the symbol's top-left */
{
    int h = CONT_H - INFO_H - 4, q = s_qr_n + 8, sc = h / q;
    *x0 = 6 + 4 * sc;
    *y0 = CONT_Y + INFO_H + 2 + (h - q * sc) / 2 + 4 * sc;
    return sc;
}

static void draw_geo_qr(bool all)
{
    int x0, y0, sc = geo_scale(&x0, &y0);
    if (all) gfx_fill(x0 - 4 * sc, y0 - 4 * sc, (s_qr_n + 8) * sc, (s_qr_n + 8) * sc, RGB(255, 255, 255));
    for (int r = 0; r < s_qr_n; ++r)
        for (int c = 0; c < s_qr_n; ++c)
            gfx_fill(x0 + c * sc, y0 + r * sc, sc, sc, s_qr[r * s_qr_n + c] ? RGB(0, 0, 0) : RGB(255, 255, 255));
}

static void draw_geo_panel(void)
{
    int x0, y0, sc = geo_scale(&x0, &y0);
    int px = x0 + (s_qr_n + 4) * sc + 8, w = (480 - px) / font_small.w, y = CONT_Y + INFO_H + 4, row = 0;
    const int rows = 7;                                 /* 3 lines, wrapped to 2 rows each, + the URI */
    for (int i = 0; i < DEC_LINES && row < rows - 1; ++i) {
        const char *l = i < s_ndec ? s_dec[i] : "";
        int len = (int)strlen(l);
        for (int k = 0; (k == 0 || k < len) && row < rows - 1; ++row) {
            int take = len - k;
            if (take > w) {                                 /* wrap at the last space that fits */
                take = w;
                for (int j = w; j > w / 2; --j) if (l[k + j] == ' ') { take = j; break; }
            }
            char part[64];
            snprintf(part, sizeof part, "%.*s", take < 63 ? take : 63, l + k);
            gfx_text_field(px, y + row * 20, &font_small, part, w, i == 0 ? TILE_LBL : FG, BG);
            k += take;
            while (k < len && l[k] == ' ') ++k;
        }
    }
    for (; row < rows - 1; ++row) gfx_text_field(px, y + row * 20, &font_small, "", w, FG, BG);
    gfx_text_field(px, y + row * 20 + 6, &font_tiny, s_geo_txt, (480 - px) / font_tiny.w, CYAN, BG);
}

/* ---------------------------------------------------------------- spot map
 * WSPR, FT8 and FT4 start on the audio scope (the application shows the audio there);
 * a long press on it shows the spots on a world map (ui/wspr_map.c) in the place of
 * the scope, waterfall and decode lines. On the map a tap zooms in and out and a long
 * press goes back to the scope. A new decoder starts on the scope with no spots. */
static bool s_map_on, s_map_dirty, s_map_view;
static uint8_t s_map_dec;
static bool map_decoder(void) { return S->decoder == DEC_WSPR || S->decoder == DEC_FT8 || S->decoder == DEC_FT4; }
static void map_sync(void)
{
    if (S->decoder == s_map_dec) return;
    s_map_dec = S->decoder; s_map_view = false;
    wm_clear(); wm_world();
}
static bool map_layout(void) { map_sync(); return map_decoder() && s_map_view; }
#define MAP_Y (CONT_Y + INFO_H)
#define MAP_H (CONT_H - INFO_H)

void ui_wspr_spot(const char *text, float snr_db, int64_t t_ms)
{
    map_sync();
    if (wm_add_wspr(text, snr_db, t_ms)) s_map_dirty = true;
}

void ui_ft8_spot(const char *text, float snr_db, int64_t t_ms)
{
    map_sync();
    if (wm_add_ft8(text, snr_db, t_ms)) s_map_dirty = true;
}

static void draw_map(bool all)
{
    if (wm_set_home(S->qth, S->mycall)) s_map_dirty = true;
    static uint32_t last_expire;
    if (ST->now_ms - last_expire >= 10000u) {
        last_expire = ST->now_ms;
        if (ST->utc_ms > 0 && wm_expire(ST->utc_ms)) s_map_dirty = true;
    }
    if (all || s_map_dirty) { wm_draw(0, MAP_Y, 480, MAP_H); s_map_dirty = false; }
}

/* ---------------------------------------------------------------- main view */
static int spec_heights(int *hs, int *hw, int *y_spec, int *y_scale, int *y_wf, int *y_dec)
{
    int dec = S->decoder != DEC_OFF ? DEC_LINES * DEC_LH : 0;
    int avail = CONT_H - INFO_H - SCALE_H - dec;
    *hs = avail * S->pan_percent / 100;
    *hw = avail - *hs;
    if (*hw > WF_ROWS) { *hs += *hw - WF_ROWS; *hw = WF_ROWS; }
    *y_spec = CONT_Y + INFO_H;
    *y_scale = *y_spec + *hs;
    *y_wf = *y_scale + SCALE_H;
    *y_dec = *y_wf + *hw;
    return dec;
}

static void draw_scale(int y)
{
    gfx_fill(0, y, 480, SCALE_H, RGB(10, 10, 18));
    if (ST->hz_per_col <= 0) return;
    /* a label every 120 px, at round frequencies */
    double span = ST->hz_per_col * 480.0;
    double stepf = span / 4.0;
    static const double nice[] = { 1e3, 2e3, 5e3, 1e4, 2e4, 25e3, 5e4, 1e5 };
    double st = nice[0];
    for (unsigned i = 0; i < sizeof nice / sizeof nice[0]; ++i) if (nice[i] <= stepf) st = nice[i];
    if (ST->audio_scope) st = 500.0;                  /* audio: Hz, a label every 500 */
    double f0 = ST->centre_hz - 240.0 * ST->hz_per_col;
    double first = ((long long)(f0 / st) + 1) * st;
    for (double f = first; f < f0 + span; f += st) {
        int x = (int)((f - f0) / ST->hz_per_col);
        char b[16];
        if (ST->audio_scope) snprintf(b, sizeof b, "%.0f", f);
        else snprintf(b, sizeof b, "%.3f", f / 1e6);
        gfx_fill(x, y, 1, 4, YELLOW);
        int w = tiny_w(b);
        if (x - w / 2 >= 0 && x + w / 2 < 480) gfx_text(x - w / 2, y + 1, &font_tiny, b, YELLOW, RGB(10, 10, 18));
    }
}

static void draw_decodes(int y)
{
    for (int i = 0; i < DEC_LINES; ++i)
        gfx_text_field(2, y + i * DEC_LH, &font_small, i < s_ndec ? s_dec[i] : "", 53, FG, BG);
}

static void draw_info(void)
{
    char b[64];
    char dec[40] = "";
    if (S->decoder != DEC_OFF) snprintf(dec, sizeof dec, "%s%s%s%s", dec_name(), ST->dec_info[0] ? " " : "", ST->dec_info,
                                        ST->decoder_busy ? " *" : "");
    char step[12]; uint32_t st = ui_steps[S->step_i];
    if (st >= 1000) snprintf(step, sizeof step, "%lukHz", (unsigned long)(st / 1000)); else snprintf(step, sizeof step, "%luHz", (unsigned long)st);
    snprintf(b, sizeof b, "x%d|%s|%s|%d|%.8s", S->zoom, step, dec, S->mode == DM_WFM && ST->stereo, S->mode == DM_WFM ? ST->rds_ps : "");
    if (changed(E_INFO, b)) {
        gfx_fill(0, CONT_Y, 380, INFO_H, BG);
        char z[16]; snprintf(z, sizeof z, "x%d", S->zoom);
        gfx_text(4, CONT_Y + 1, &font_small, z, FG, BG);
        gfx_text(40, CONT_Y + 1, &font_small, step, DIM, BG);
        if (dec[0]) gfx_text(130, CONT_Y + 1, &font_small, dec, ST->decoder_busy ? GREEN : CYAN, BG);
        if (S->mode == DM_WFM && ST->stereo) gfx_text(220, CONT_Y + 1, &font_small, "STEREO", GREEN, BG);
        if (S->mode == DM_WFM && ST->rds_ps[0]) gfx_text(300, CONT_Y + 1, &font_small, ST->rds_ps, YELLOW, BG);
    }
    int64_t t = ST->utc_ms / 1000;
    snprintf(b, sizeof b, "%02d:%02d:%02d", (int)((t / 3600) % 24), (int)((t / 60) % 60), (int)(t % 60));
    if (changed(E_CLOCK, b)) gfx_text_field(400, CONT_Y + 1, &font_small, b, 8, RGB(255, 255, 255), BG);   /* UTC, white */
}

static void draw_main_content(bool all)
{
    bool gl = geo_layout();
    if (gl != s_geo_on) { s_geo_on = gl; all = true; }   /* QR <-> panorama: redraw the area */
    bool ml = map_layout();
    if (ml != s_map_on) { s_map_on = ml; all = true; }   /* WSPR map <-> panorama */
    int hs, hw, ys, ysc, yw, yd;
    int dec = spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd);
    if (all) {
        gfx_fill(0, CONT_Y, 480, CONT_H, BG);
        s_cache[E_INFO][0] = s_cache[E_CLOCK][0] = 0;
        draw_scale(ysc);
        s_dec_dirty = true;
        s_spec_dirty = true;
    }
    /* the scale follows tuning and zoom (centre and Hz per column), not only full redraws */
    static uint32_t sc_centre; static float sc_hpc;
    static bool sc_audio;
    if (!all && (ST->centre_hz != sc_centre || ST->hz_per_col != sc_hpc || ST->audio_scope != sc_audio) && !sstv_layout() && !gl && !ml) draw_scale(ysc);
    sc_centre = ST->centre_hz; sc_hpc = ST->hz_per_col; sc_audio = ST->audio_scope;
    draw_info();
    if (ml) {                                         /* WSPR: the spot map instead of panorama + lines */
        draw_map(all);
        s_spec_dirty = false; s_dec_dirty = false;
        return;
    }
    if (sstv_layout()) {                              /* SSTV: picture + text instead of the panorama */
        if (all) gfx_fill(0, CONT_Y + INFO_H, 480, CONT_H - INFO_H, BG);
        draw_sstv_main(all);
        s_spec_dirty = false; s_dec_dirty = false;
        return;
    }
    if (gl) {                                         /* balloon with a fix: QR code + text */
        if (all) gfx_fill(0, CONT_Y + INFO_H, 480, CONT_H - INFO_H, BG);
        if (all || s_geo_dirty) { draw_geo_qr(all); s_geo_dirty = false; s_dec_dirty = true; }
        if (s_dec_dirty) { draw_geo_panel(); s_dec_dirty = false; }
        s_spec_dirty = false;
        return;
    }
    if (s_spec_dirty) { spec_draw_at(SP, 0, ys, hs, yw, hw); s_spec_dirty = false; }
    if (dec && s_dec_dirty) { draw_decodes(yd); s_dec_dirty = false; }
}

/* ---------------------------------------------------------------- header */
bool ui_batt_volts_shown(void)
{
    if (s_batt_until && (int32_t)(s_batt_until - ST->now_ms) <= 0) s_batt_until = 0;
    return s_batt_until != 0;
}

static void batt_volts_text(char *b, size_t n)  /* "BAT 4.12V" */
{
    unsigned long cv = (ST->batt_mv + 5u) / 10u;     /* centivolts, rounded */
    if (ST->batt_mv) snprintf(b, n, "BAT %lu.%02luV", cv / 100u, cv % 100u);
    else snprintf(b, n, "BAT -.--V");
}

static void draw_battery(int x, int y)
{
    char b[16];
    snprintf(b, sizeof b, "%d%d", ST->batt_pct, ST->charging);
    if (!changed(E_BAT, b)) return;
    gfx_fill(x, y, 24, 14, BG);
    gfx_rect(x, y, 21, 14, FG);
    gfx_fill(x + 21, y + 4, 3, 6, FG);
    int p = ST->batt_pct < 0 ? 0 : ST->batt_pct > 100 ? 100 : ST->batt_pct;
    gfx_color_t c = p > 40 ? GREEN : p > 15 ? YELLOW : RED;
    if (ST->batt_pct >= 0) gfx_fill(x + 2, y + 2, 17 * p / 100, 10, ST->charging ? CYAN : c);
}

static void indicator(int e, int x, int w, const char *t, gfx_color_t fg, gfx_color_t border)
{
    char key[48]; snprintf(key, sizeof key, "%.30s%06lx%06lx", t, (unsigned long)fg, (unsigned long)border);
    if (changed(e, key)) box(x, 2, w, 18, t, fg, border, BG);
}

static int s_ind_x[E_BAT + 1], s_ind_w[E_BAT + 1];

static void draw_top(void)
{
    char b[24];
    int x = 2;
#define IND(e, w, t, fg, br) do { s_ind_x[e] = x; s_ind_w[e] = (w); indicator(e, x, (w), t, fg, br); x += (w) + 3; } while (0)
    IND(E_SQL, 30, "SQL", S->sql_on ? RED : DIM, S->sql_on ? RED : GRID);
    IND(E_NB, 24, "NB", S->nb_on ? RED : DIM, S->nb_on ? RED : GRID);
    IND(E_NR, 24, "NR", S->nr_on ? GREEN : DIM, S->nr_on ? GREEN : GRID);
    static const char *const AGCI[] = { "AGC", "AGC-F", "AGC-M", "AGC-S", "AGC-L" };
    IND(E_AGC, 44, AGCI[S->agc_mode], S->agc_mode ? YELLOW : DIM, S->agc_mode ? YELLOW : GRID);
    IND(E_ANT, 30, "ANT", S->ant_hiz ? GREEN : DIM, S->ant_hiz ? GREEN : GRID);
    IND(E_PRE, 30, "PRE", S->preamp ? GREEN : DIM, S->preamp ? GREEN : GRID);
    IND(E_MODE, 44, S->mode == DM_AM ? ui_am_name() : ui_mode_name(S->mode), GREEN, GREEN);
    if (S->agc_mode) snprintf(b, sizeof b, "AGC %d", (int)(ST->agc_gain_db + 0.5f)); else snprintf(b, sizeof b, "OFF");
    IND(E_AGCL, 50, b, CYAN, CYAN);
    snprintf(b, sizeof b, "VOL %d", S->volume);
    IND(E_VOL, 50, b, CYAN, CYAN);
    snprintf(b, sizeof b, "FLT %d-%d", S->bw_lo[S->mode], S->bw_hi[S->mode]);
    if (ui_batt_volts_shown()) batt_volts_text(b, sizeof b);   /* battery tapped: its voltage, 2 s */
    int fw = 480 - 28 - x - 2;
    IND(E_FLT, fw, b, s_flt_focus ? YELLOW : CYAN, s_flt_focus ? YELLOW : CYAN);
#undef IND
    s_ind_x[E_BAT] = 480 - 26; s_ind_w[E_BAT] = 24;
    draw_battery(480 - 26, 4);
}

static int smx(float dbm)                       /* S-meter scale: S1 = -121 dBm .. +40 = -33 dBm */
{
    float v = (dbm + 127.0f) / (127.0f - 33.0f);
    if (v < 0) v = 0; else if (v > 1) v = 1;
    return (int)(v * 176.0f);
}

static void draw_header(void)
{
    char b[40];
    if (s_full) {
        gfx_fill(0, HDR_Y, 480, CONT_Y - HDR_Y, BG);
        gfx_rect(SM_X, SM_Y, SM_W, SM_H, GRID);
        static const struct { const char *t; float dbm; } L[] = {
            { "S", -127 }, { "1", -121 }, { "3", -109 }, { "5", -97 }, { "7", -85 }, { "9", -73 }, { "+20", -53 }, { "+40", -33 } };
        for (unsigned i = 0; i < sizeof L / sizeof L[0]; ++i)
            gfx_text(SM_X + 6 + smx(L[i].dbm) - (i ? tiny_w(L[i].t) / 2 : 0), SM_Y + 3, &font_tiny, L[i].t, L[i].dbm > -73 ? RED : FG, BG);
        gfx_text(SM_X + SM_W - 3 - tiny_w("SNR"), SM_Y + 3, &font_tiny, "SNR", FG, BG);   /* right-aligned in the box: a gap after +40 */
        gfx_fill(0, CONT_Y - 3, 480, 1, GRID);
    }
    int w = smx(ST->smeter_dbm);
    snprintf(b, sizeof b, "%d", w);
    if (changed(E_SMETER, b)) {
        int s9 = smx(-73);
        for (int i = 0; i < 180; i += 3) {
            gfx_color_t c = i < w ? (i < s9 ? GREEN : RED) : RGB(40, 40, 48);
            gfx_fill(SM_X + 6 + i, SM_Y + 22, 2, 12, c);
        }
    }
    snprintf(b, sizeof b, "%d", (int)(ST->snr_db + 0.5f));
    if (changed(E_SNR, b)) gfx_text_field(SM_X + 196, SM_Y + 20, &font_small, b, 3, FG, BG);

    uint32_t f = S->freq_hz;
    if (f >= 1000000000u) snprintf(b, sizeof b, "%u.%03u.%02u", (unsigned)(f / 1000000u), (unsigned)(f / 1000u % 1000u), (unsigned)(f / 10u % 100u));
    else snprintf(b, sizeof b, "%u.%03u.%03u", (unsigned)(f / 1000000u), (unsigned)(f / 1000u % 1000u), (unsigned)(f % 1000u));
    if (changed(E_FREQ, b)) {
        gfx_fill(SM_X + SM_W + 2, FQ_Y, FQ_RIGHT - (SM_X + SM_W + 2), 42, BG);
        int tw = gfx_text_width(&font_big, b);
        gfx_text(FQ_RIGHT - tw, FQ_Y, &font_big, b, FREQ_C, BG);
    }
    static const char *const OUTN[] = { "HP", "SPK", "BOTH" };
    snprintf(b, sizeof b, "%s", OUTN[S->out]);
    if (changed(E_ICON, b)) {
        gfx_fill(ICON_X, FQ_Y, 24, 26, BG);
        /* headphones: arc approximated by a box; speaker: small cone */
        if (S->out != OUT_SPK) { gfx_rect(ICON_X + 4, FQ_Y + 1, 14, 8, GREEN); gfx_fill(ICON_X + 3, FQ_Y + 6, 4, 6, GREEN); gfx_fill(ICON_X + 15, FQ_Y + 6, 4, 6, GREEN); }
        if (S->out != OUT_HP) { gfx_fill(ICON_X + 4, FQ_Y + 17, 5, 6, FG); gfx_fill(ICON_X + 9, FQ_Y + 14, 3, 12, FG); }
    }
    bool flash = (int32_t)(ST->saved_flash_ms - ST->now_ms) > 0;
    snprintf(b, sizeof b, "%d%d", ST->dirty_settings, flash);
    if (changed(E_DOT, b)) gfx_fill(ICON_X + 6, FQ_Y + 32, 10, 8, ST->dirty_settings ? ORANGE : flash ? GREEN : BG);
}

static const char *const BTN_T[6] = { "HARD", "AUDIO", "VISUAL", "NR", "MODE", "BAND" };
static void draw_buttons(void)
{
    char b[16];
    snprintf(b, sizeof b, "%d%d", (int)s_view, S->nr_on);
    if (!changed(E_BTNS, b)) return;
    for (int i = 0; i < 6; ++i) {
        bool on = (i == 0 && (s_view == V_HARD || s_view == V_CLOCK || s_view == V_GRID || s_view == V_HW)) || (i == 1 && (s_view == V_AUDIO || s_view == V_FILTER)) ||
                  (i == 2 && s_view == V_VISUAL) || (i == 3 && S->nr_on) || (i == 4 && (s_view == V_MODE || s_view == V_DECODER || s_view == V_SONDE)) || (i == 5 && s_view == V_BAND);
        int x = i * BTN_W;
        gfx_fill(x + 1, BTN_Y, BTN_W - 2, BTN_H, on ? BTN_ON : BTN_BG);
        gfx_rect(x + 1, BTN_Y, BTN_W - 2, BTN_H, RGB(170, 175, 190));
        int w = gfx_text_width(&font_med, BTN_T[i]);
        gfx_text(x + (BTN_W - w) / 2, BTN_Y + 15, &font_med, BTN_T[i], FG, on ? BTN_ON : BTN_BG);
    }
}

/* ---------------------------------------------------------------- content */
static void draw_content(void)
{
    if (s_view == V_MAIN) { draw_main_content(s_content_dirty); s_content_dirty = false; return; }
    if (s_view == V_HW && s_hw_dirty && !s_content_dirty) { draw_hw_lines(); return; }
    if (s_view == V_FILTER && !s_content_dirty) { filter_changed(); return; }
    if (!s_content_dirty) return;
    s_content_dirty = false;
    switch (s_view) {
    case V_HARD:   title("HARD SETTING"); break;
    case V_AUDIO:  title("AUDIO SETTING"); break;
    case V_VISUAL: title("VISUAL SETTING"); break;
    case V_MODE:   title("SELECT MODE"); break;
    case V_CLOCK:  draw_clock(); return;
    case V_GRID:   draw_grid(); return;
    case V_HW:     draw_hw(); return;
    case V_FILTER: draw_filter(); return;
    case V_BAND: {
        char t[32]; snprintf(t, sizeof t, "BAND PAGE %d OF %d", s_band_page + 1, (int)(SET_NMEM / 10));
        title(t);
        for (int i = 0; i < 10; ++i) draw_mem(s_band_page * 10 + i);
        return; }
    case V_KEYPAD: draw_keypad(); return;
    case V_DECODER: draw_decoders(); return;
    case V_SONDE: draw_sondes(); return;
    default: return;
    }
    int n; tiles(s_view, &n);
    for (int i = 0; i < n; ++i) draw_tile(s_view, i);
}

/* ---------------------------------------------------------------- splash
 * "Cooee SDR / by VK3TR", shown at boot and when the display comes back on.
 * While it is up, ui_draw() and ui_full_redraw() draw nothing; ui_splash_end()
 * redraws the whole screen. */
static bool s_splash;

void ui_splash_show(void)
{
    static const char t1[] = "Cooee SDR", t2[] = "by VK3TR";
    const int h = font_title.h + 8 + font_sub.h, y = (320 - h) / 2;
    s_splash = true;
    gfx_fill(0, 0, 480, 320, BG);
    gfx_text((480 - gfx_text_width(&font_title, t1)) / 2, y, &font_title, t1, FREQ_C, BG);
    gfx_text((480 - gfx_text_width(&font_sub, t2)) / 2, y + font_title.h + 8, &font_sub, t2, FG, BG);
}

void ui_splash_end(void)
{
    if (!s_splash) return;
    s_splash = false;
    ui_full_redraw();
}

void ui_draw(void)
{
    if (s_splash) return;
    if (S->font != gfx_font_get()) { gfx_font_set(S->font); s_need_full = true; s_map_dirty = true; }   /* VISUAL > Font */
    if (s_view == V_SSTV) { draw_sstv_full(); return; }
    if (s_need_full) { s_need_full = false; ui_full_redraw(); return; }
    draw_top();
    draw_header();
    draw_content();
    draw_buttons();
    s_full = false;
}

void ui_full_redraw(void)
{
    s_full = true; s_content_dirty = true;
    if (s_view == V_SSTV) s_img_full_dirty = true;   /* the full-size picture too */
    if (s_splash) return;                 /* ui_splash_end() redraws */
    gfx_fill(0, 0, 480, 320, BG);
    ui_draw();
}

void ui_init(settings_t *s, ui_status_t *st, spec_t *spec)
{
    S = s; ST = st; SP = spec;
    s_view = V_MAIN; s_sel = -1; s_ndec = 0;
    ui_full_redraw();
}

void ui_spectrum_updated(void) { s_spec_dirty = true; }
bool ui_in_menu(void) { return s_view != V_MAIN; }

void ui_decode_line(const char *line)
{
    if (s_ndec == DEC_LINES) { memmove(s_dec[0], s_dec[1], sizeof s_dec[0] * (DEC_LINES - 1)); s_ndec--; }
    snprintf(s_dec[s_ndec++], sizeof s_dec[0], "%s", line);
    s_dec_dirty = true;
}
void ui_decode_text(const char *t)
{
    const size_t W = 53;                                 /* characters per decode line */
    if (s_ndec == 0) { s_ndec = 1; s_dec[0][0] = 0; }
    for (; *t; ++t) {
        char *l = s_dec[s_ndec - 1];
        size_t n = strlen(l);
        if (*t == '\n' || n >= W) {
            if (s_ndec == DEC_LINES) { memmove(s_dec[0], s_dec[1], sizeof s_dec[0] * (DEC_LINES - 1)); s_ndec--; }
            s_dec[s_ndec++][0] = 0;
            if (*t == '\n') continue;
            l = s_dec[s_ndec - 1]; n = 0;
        }
        if ((unsigned char)*t >= 32) { l[n] = *t; l[n + 1] = 0; }
    }
    s_dec_dirty = true;
}
void ui_clear_decodes(void) { s_ndec = 0; s_dec_dirty = true; }

/* ---------------------------------------------------------------- events */
static void go(view_t v)
{
    if (s_view == V_SSTV) { s_view = V_MAIN; s_need_full = true; }
    s_view = (s_view == v) ? V_MAIN : v;
    s_sel = -1; s_flt_focus = false;
    s_content_dirty = true;
    if (s_view == V_CLOCK) {
        int64_t t = ST->utc_ms / 1000;
        s_clock[0] = (int)((t / 3600) % 24); s_clock[1] = (int)((t / 60) % 60); s_clock[2] = (int)(t % 60);
        s_clock_f = 0;
    }
    if (s_view == V_GRID) { grid_from_qth(); s_grid_f = 0; }
    if (s_view == V_BAND) s_band_page = 0;
    if (s_view == V_KEYPAD) s_keys[0] = 0;
}

static int hit_tile(int x, int y, int n)
{
    for (int i = 0; i < n; ++i) {
        int tx, ty; tile_rect(i, &tx, &ty);
        if (x >= tx && x < tx + TILE_W && y >= ty && y < ty + TILE_H) return i;
    }
    return -1;
}

static void retile(int old, int now)
{
    if (old >= 0) draw_tile(s_view, old);
    if (now >= 0) draw_tile(s_view, now);
}

static void to_main(void)                        /* a mode, decoder or memory chosen: back to the main screen */
{
    s_view = V_MAIN; s_sel = -1; s_flt_focus = false; s_content_dirty = true;
}

static ui_action_t tap_menu(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    int n; const tile_t *t = tiles(s_view, &n);
    int i = hit_tile(x, y, n);
    if (i < 0) return a;
    s_haptic = true;
    const tile_t *ti = &t[i];
    int old = s_sel; s_sel = i;
    switch (ti->kind) {
    case T_TOGGLE: tset(ti, !tget(ti)); break;
    case T_ENUM:
        if (ti->off == F(haptic) || ti->off == F(fft_color) || ti->off == F(rtty_baud_i) || ti->off == F(rtty_shift_i) ||
            ti->off == F(rtty_rev) || ti->off == F(lna_gr) || ti->off == F(dc_show) || ti->off == F(font))
            tset(ti, (tget(ti) + 1) % (ti->mx + 1));     /* steps, wraps */
        break;
    case T_DECODER: s_view = V_DECODER; s_sel = -1; s_content_dirty = true; return a;   /* the choice screen */
    case T_MODESEL: {
        if (ti->act == DM_AM && S->mode == DM_AM) settings_am_toggle(S);   /* AM <-> AM BC */
        S->mode = (uint8_t)ti->act;
        to_main();
        return a; }
    case T_ACTION:
        if (ti->act == ACT_CLOCK) { go(V_CLOCK); return a; }
        if (ti->act == ACT_GRID) { go(V_GRID); return a; }
        if (ti->act == ACT_HW) { go(V_HW); return a; }
        if (ti->act == ACT_FILTER) { go(V_FILTER); return a; }
        break;
    default: break;
    }
    retile(old, i);
    return a;
}

static ui_action_t tap_keypad(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    for (int i = 0; i < 16; ++i) {
        int kx, ky, w, h; key_rect(i, &kx, &ky, &w, &h);
        if (x < kx || x >= kx + w || y < ky || y >= ky + h) continue;
        s_haptic = true;
        size_t n = strlen(s_keys);
        const char *k = KEYS[i];
        if (!strcmp(k, "X")) { go(V_KEYPAD); return a; }
        if (!strcmp(k, "CLR")) s_keys[0] = 0;
        else if (!strcmp(k, "<")) { if (n) s_keys[n - 1] = 0; }
        else if (!strcmp(k, "MHz") || !strcmp(k, "kHz")) {
            double v = atof(s_keys) * (k[0] == 'M' ? 1e6 : 1e3);
            if (v >= 50000.0 && v <= 2e9) S->freq_hz = (uint32_t)(v + 0.5);
            go(V_KEYPAD);
            return a;
        } else if (n < 12) { s_keys[n] = k[0]; s_keys[n + 1] = 0; }
        char t[40]; snprintf(t, sizeof t, "FREQUENCY: %s_", s_keys);
        gfx_fill(0, CONT_Y + 2, 480, 17, BG);
        int w2 = gfx_text_width(&font_small, t);
        gfx_text((480 - w2) / 2, CONT_Y + 2, &font_small, t, FG, BG);
        return a;
    }
    return a;
}

static ui_action_t tap(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (s_view == V_SSTV) { s_view = V_MAIN; ui_full_redraw(); return a; }
    if (y >= BTN_Y) {                                    /* bottom buttons */
        s_haptic = true;
        int b = x / BTN_W;
        if (b == 0) go(V_HARD); else if (b == 1) go(V_AUDIO); else if (b == 2) go(V_VISUAL);
        else if (b == 3) S->nr_on ^= 1; else if (b == 4) go(V_MODE); else if (b == 5) go(V_BAND);
        return a;
    }
    if (y < TOP_H) {                                     /* indicator boxes */
        for (int e = E_SQL; e <= E_FLT; ++e) {
            if (x < s_ind_x[e] || x >= s_ind_x[e] + s_ind_w[e]) continue;
            s_haptic = true;
            switch (e) {
            case E_SQL: S->sql_on ^= 1; break;
            case E_NB:  S->nb_on ^= 1; break;
            case E_NR:  S->nr_on ^= 1; break;
            case E_AGC: S->agc_mode = (uint8_t)((S->agc_mode + 1) % AGC_COUNT); break;
            case E_ANT: S->ant_hiz ^= 1; break;
            case E_PRE: S->preamp ^= 1; break;
            case E_MODE: go(V_MODE); break;
            case E_FLT: s_flt_focus = !s_flt_focus; break;
            default: break;
            }
        }
        if (x >= s_ind_x[E_FLT] + s_ind_w[E_FLT]) s_batt_until = (ST->now_ms + BATT_SHOW_MS) | 1u;   /* battery: voltage */
        return a;
    }
    if (y < CONT_Y) {
        s_haptic = true;
        if (x < SM_X + SM_W) go(V_HARD);                 /* stock: signal level -> HARD */
        else if (x < ICON_X) go(V_KEYPAD);              /* stock: frequency -> direct entry */
        else S->out = (uint8_t)((S->out + 2) % 3);       /* output icon cycles */
        return a;
    }
    switch (s_view) {
    case V_MAIN: {
        if (sstv_layout()) {                           /* picture: full size; panel: clear the text */
            if (x < SSTV_PX) { s_view = V_SSTV; s_img_full_dirty = true; }
            return a;
        }
        if (map_layout()) {                            /* spot map: a tap zooms in or out */
            if (y >= MAP_Y && y < MAP_Y + MAP_H) { wm_tap(x, y - MAP_Y, 480, MAP_H); s_map_dirty = true; s_haptic = true; }
            return a;
        }
        int hs, hw, ys, ysc, yw, yd;
        int dec = spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd);
        if (dec && y >= yd) { a.kind = UIA_CLEAR_DECODES; ui_clear_decodes(); }
        else if (y >= ys && y < yd && ST->hz_per_col > 0 && !ST->audio_scope) {   /* tune to the tapped spot, nearest kHz */
            double f = ST->centre_hz + (x - 240) * (double)ST->hz_per_col;
            if (f > 50000) S->freq_hz = (uint32_t)(f / 1000.0 + 0.5) * 1000u;
        }
        return a; }
    case V_BAND: {
        int i = hit_tile(x, y, 10);
        if (i >= 0) s_haptic = true;
        if (i >= 0 && S->mem[s_band_page * 10 + i].used) { a.kind = UIA_RECALL_MEM; a.arg = s_band_page * 10 + i; to_main(); }
        return a; }
    case V_KEYPAD: return tap_keypad(x, y);
    case V_CLOCK: return tap_clock(x, y);
    case V_GRID:  return tap_grid(x, y);
    case V_FILTER: return tap_filter(x, y);
    case V_HW:    if (y >= CONT_Y && y < BTN_Y) { s_haptic = true; s_view = V_HARD; s_sel = -1; s_content_dirty = true; } return a;
    case V_DECODER:
        for (int k = 0; k < NSLOT; ++k) {
            int bx, by, bw, bh; dec_rect(k, &bx, &by, &bw, &bh);
            if (x < bx || x >= bx + bw || y < by || y >= by + bh) continue;
            s_haptic = true;
            int i = DEC_SLOT[k];
            if (i == DEC_SONDE) { s_view = V_SONDE; s_content_dirty = true; break; }   /* choose the type first */
            if (i == DEC_CW && S->decoder == DEC_CW) S->cw_deep ^= 1;                    /* CW <-> CW-DEEP */
            if (i == DEC_RTTY && S->decoder == DEC_RTTY) S->rtty_deep ^= 1;              /* RTTY <-> RTTY-DEEP */
            S->decoder = (uint8_t)i;
            to_main();
            break;
        }
        return a;
    case V_SONDE:
        for (int i = 0; i <= SONDE_BACK; ++i) {
            int bx, by, bw, bh; sonde_rect(i, &bx, &by, &bw, &bh);
            if (x < bx || x >= bx + bw || y < by || y >= by + bh) continue;
            s_haptic = true;
            if (i == SONDE_BACK) { s_view = V_DECODER; s_content_dirty = true; break; }
            if (i == SB_HORUS) S->decoder = DEC_HORUS;
            else { S->decoder = DEC_SONDE; S->sonde_type = (uint8_t)i; }
            to_main();
            break;
        }
        return a;
    default: return tap_menu(x, y);
    }
}

static bool in_spectrum(int x, int y)            /* main view, spectrum + scale + waterfall */
{
    (void)x;
    if (s_view != V_MAIN || y < CONT_Y || y >= BTN_Y || sstv_layout() || geo_layout() || map_layout()) return false;
    int hs, hw, ys, ysc, yw, yd;
    spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd);
    return y >= ys && y < yd;
}

static ui_action_t long_press(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (y >= BTN_Y && x / BTN_W == 2) {                                         /* VISUAL held: inverted colours */
        S->invert ^= 1; s_haptic = true;
        return a;
    }
    if (s_view == V_BAND && y >= CONT_Y && y < BTN_Y) {
        int i = hit_tile(x, y, 10);
        if (i >= 0) { a.kind = UIA_SAVE_MEM; a.arg = s_band_page * 10 + i; s_content_dirty = true; s_haptic = true; }
        return a;
    }
    if (s_view == V_MAIN && map_layout() && y >= MAP_Y && y < MAP_Y + MAP_H) {   /* map -> audio scope */
        s_map_view = false; s_content_dirty = true; s_haptic = true;
        return a;
    }
    if (map_decoder() && in_spectrum(x, y)) {                                  /* audio scope -> map */
        s_map_view = true; s_content_dirty = true; s_haptic = true;
        return a;
    }
    if (in_spectrum(x, y)) { S->zoom = S->zoom == 4 ? 1 : (uint8_t)(S->zoom * 2); s_content_dirty = true; }  /* 1x 2x 4x */
    return a;
}

ui_action_t ui_touch(int x, int y, bool down)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (down && !s_down) {
        s_down = true; s_dx = x; s_dy = y; s_down_ms = ST->now_ms; s_long_done = false;
    } else if (down && s_down) {
        if (!s_long_done && ST->now_ms - s_down_ms >= (in_spectrum(s_dx, s_dy) && !map_decoder() ? LONG_SPEC_MS : LONG_MS) && abs(x - s_dx) < 20 && abs(y - s_dy) < 20) {
            s_long_done = true;
            a = long_press(s_dx, s_dy);
        }
    } else if (!down && s_down) {
        s_down = false;
        if (!s_long_done) a = tap(s_dx, s_dy);
    }
    return a;
}

void ui_tick(void) {}

bool ui_take_haptic(void) { bool h = s_haptic; s_haptic = false; return h; }

ui_action_t ui_encoders(int dt, int dv)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (s_view == V_KEYPAD) return a;
    if (s_flt_focus || s_view == V_FILTER) {        /* FLT box, or the FILTER BANDWIDTH screen */
        int m = S->mode;
        int stepw = m == DM_WFM ? 500 : 50;
        S->bw_hi[m] = (int16_t)(S->bw_hi[m] + dv * stepw);
        S->bw_lo[m] = (int16_t)(S->bw_lo[m] + dt * 50);
        settings_sanitize(S);
        return a;
    }
    if (dv) {
        if (s_view == V_CLOCK) {                       /* the green field */
            clock_step(s_clock_f, dv > 0 ? 1 : -1);
            draw_clock_field(s_clock_f);
        } else if (s_view == V_GRID) {                 /* the green field */
            grid_step(s_grid_f, dv > 0 ? 1 : -1);
            draw_grid_field(s_grid_f); draw_grid_centre();
        } else if (s_view == V_DECODER) {              /* step through the buttons */
            int old = slot_of(S->decoder), now = (old + NSLOT + (dv > 0 ? 1 : -1)) % NSLOT;
            S->decoder = DEC_SLOT[now];
            draw_decbtn(old); draw_decbtn(now);
        } else if (s_view == V_SONDE) {                /* step through the types and HORUS (selects it) */
            int old = S->decoder == DEC_HORUS ? SB_HORUS : S->decoder == DEC_SONDE ? S->sonde_type : -1;
            int now = old < 0 ? S->sonde_type : (old + SB_HORUS + 1 + (dv > 0 ? 1 : -1)) % (SB_HORUS + 1);
            if (now == SB_HORUS) S->decoder = DEC_HORUS;
            else { S->decoder = DEC_SONDE; S->sonde_type = (uint8_t)now; }
            if (old >= 0) draw_sondebtn(old);
            draw_sondebtn(now);
        } else if (s_view == V_MAIN || s_view == V_BAND || s_sel < 0) {
            int v = S->volume + dv; S->volume = (uint8_t)(v < 0 ? 0 : v > 63 ? 63 : v);
        } else {
            int n; const tile_t *t = tiles(s_view, &n);
            if (t && s_sel < n && (t[s_sel].kind == T_INT || t[s_sel].kind == T_ENUM || t[s_sel].kind == T_TOGGLE)) {
                const tile_t *ti = &t[s_sel];
                int32_t v = tget(ti) + dv * ti->step;
                if (ti->kind == T_ENUM) { int32_t span = ti->mx - ti->mn + 1; v = ti->mn + ((v - ti->mn) % span + span) % span; }
                tset(ti, v);
                draw_tile(s_view, s_sel);
            } else if (t && s_sel < n && t[s_sel].kind == T_DECODER) {
                S->decoder = (uint8_t)((S->decoder + DEC_COUNT + (dv > 0 ? 1 : -1)) % DEC_COUNT);
                draw_tile(s_view, s_sel);
            }
        }
    }
    if (dt) {
        if (s_view == V_BAND) {
            int p = s_band_page + (dt > 0 ? 1 : -1), np = (int)(SET_NMEM / 10);
            s_band_page = (p % np + np) % np;
            s_content_dirty = true;
        } else {
            int32_t mult = (dt > 2 || dt < -2) ? 10 : 1;             /* acceleration */
            int64_t st = ui_steps[S->step_i];
            int64_t f = (int64_t)S->freq_hz + (int64_t)dt * mult * st;
            f -= f % st;
            if (f < 50000) f = 50000;
            if (f > 2000000000) f = 2000000000;
            S->freq_hz = (uint32_t)f;
        }
    }
    return a;
}

/* The place value (Hz) of the frequency digit at screen (x, y), or 0 if none there.
 * Same text as draw_header: "M.kkk.hhh", or "M.kkk.hh" (10 Hz) from 1 GHz. */
static uint32_t freq_digit_at(int x, int y)
{
    if (s_splash || s_view == V_SSTV || s_view == V_KEYPAD) return 0;
    if (y < FQ_Y || y >= FQ_Y + font_big.h) return 0;
    uint32_t f = S->freq_hz;
    char b[24];
    if (f >= 1000000000u) snprintf(b, sizeof b, "%u.%03u.%02u", (unsigned)(f / 1000000u), (unsigned)(f / 1000u % 1000u), (unsigned)(f / 10u % 100u));
    else snprintf(b, sizeof b, "%u.%03u.%03u", (unsigned)(f / 1000000u), (unsigned)(f / 1000u % 1000u), (unsigned)(f % 1000u));
    int n = (int)strlen(b), x0 = FQ_RIGHT - n * font_big.w;
    if (x < x0 || x >= FQ_RIGHT) return 0;
    int i = (x - x0) / font_big.w;
    if (b[i] < '0' || b[i] > '9') return 0;
    uint32_t p = f >= 1000000000u ? 10u : 1u;
    for (int j = n - 1; j > i; --j) if (b[j] != '.') p *= 10u;
    return p;
}

ui_action_t ui_wheel_at(int x, int y, int detents)
{
    uint32_t p = s_flt_focus ? 0 : freq_digit_at(x, y);
    if (!p) return ui_encoders(detents, 0);
    int64_t f = (int64_t)S->freq_hz + (int64_t)detents * p;
    if (f < 50000) f = 50000;
    if (f > 2000000000) f = 2000000000;
    S->freq_hz = (uint32_t)f;
    ui_action_t a = { UIA_NONE, 0 };
    return a;
}

ui_action_t ui_knob_button(int knob, ui_btn_t ev)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (knob == 3 && ev == UIB_LONG && s_view == V_MAIN) { a.kind = UIA_RESET_SETTINGS; return a; }   /* manual §6.1 */
    if (s_view != V_MAIN || s_flt_focus) {                             /* stock: a knob press leaves a menu */
        if (ev == UIB_SHORT) { s_view = V_MAIN; s_flt_focus = false; s_sel = -1; s_content_dirty = true; }
        return a;
    }
    if (knob == 1) {
        if (ev == UIB_SHORT) S->step_i = (uint8_t)((S->step_i + 1) % 7);
        else if (ev == UIB_LONG) {                                     /* AM -> USB -> LSB -> AM (bench) */
            S->mode = S->mode == DM_AM ? DM_USB : S->mode == DM_USB ? DM_LSB : DM_AM;
        }
    } else if (knob == 2) {
        if (ev == UIB_SHORT) S->out = (uint8_t)((S->out + 2) % 3);   /* SPK -> HP -> BOTH */
        else if (ev == UIB_LONG) a.kind = UIA_SAVE_NOW;
    }
    return a;
}
