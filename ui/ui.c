/* ui.c — see ui.h. The Cooee look: a navigation rail on the left, the two knobs'
 * current jobs on a strip at the right (beside the knobs), the frequency and an
 * S-meter on top, the panorama or a screen between the rails. */
#include "ui.h"
#include "gfx.h"
#include "qrcode.h"
#include "wspr_map.h"
#include "band_plan.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- colours */
#define BG       RGB(10, 14, 19)            /* ground */
#define SURF     RGB(17, 24, 33)            /* rails, buttons */
#define RAISE    RGB(26, 34, 48)            /* selected row */
#define LINE     RGB(42, 52, 66)            /* outlines */
#define LINE2    RGB(34, 44, 56)            /* dividers */
#define FG       RGB(232, 238, 244)
#define DIM      RGB(147, 161, 176)
#define ACC      RGB(53, 214, 192)          /* teal: active, selected, tuning */
#define ACC_BG   RGB(24, 48, 58)
#define ACC_DK   RGB(6, 32, 25)             /* text on teal */
#define FREQ_C   RGB(250, 150, 40)          /* the frequency's MHz and kHz digits: orange */
#define AMBER    RGB(242, 179, 61)          /* warnings, over S9, the high filter edge */
#define AMB_BG   RGB(46, 38, 20)
#define PANEL    RGB(12, 18, 26)

/* ---------------------------------------------------------------- layout */
#define NAV_W     48                         /* left rail: x 0..47 */
#define RAIL_X    428                        /* right rail: x 428..479 */
#define RAIL_W    52
#define CX        48                         /* content: x 48..427 */
#define CW        380
#define CX1       (CX + CW)
#define CONT_Y    64                         /* content: y 64..319 */
#define CONT_H    256
#define FQ_X      56                         /* frequency: MHz.kHz in font_big, .Hz in font_med */
#define FQ_Y      2
#define FQ_SY     (FQ_Y + 15)                /* the Hz group, bottom-aligned with the big digits */
#define FQ_UL     (FQ_Y + 41)                /* tuning-step underline */
#define SM_X      266                        /* S-meter: x 266..423, y 2..45 */
#define SM_W      154
#define SM_SEGS   22
#define CHIP_Y    46
#define CHIP_H    16
#define INFO_H    16
#define SCALE_H   16
#define DEC_LINES 3                          /* decoder lines under the waterfall */
#define DEC_LH    15
#define DEC_BIG_WF ((CONT_H - INFO_H) / 5)   /* decoder text enlarged: the waterfall keeps the top 20 % */
#define DEC_BIG   ((CONT_H - INFO_H - DEC_BIG_WF) / DEC_LH)   /* and the text the rest: 12 lines */
#define DEC_MAX   DEC_BIG                    /* lines kept */
#define DEC_W     53                         /* characters per decode line (font_tiny) */

const uint32_t ui_steps[UI_NSTEPS] = { 10, 100, 1000, 5000, 9000, 10000, 12500, 25000, 100000 };

static const char *const MODE_NAMES[DM_COUNT] = { "AM", "LSB", "USB", "NFM", "WFM", "CW", "SAM" };
const char *ui_mode_name(int dm) { return dm >= 0 && dm < DM_COUNT ? MODE_NAMES[dm] : "?"; }

/* ---------------------------------------------------------------- state */
typedef enum { V_MAIN = 0, V_SETUP, V_DSP, V_MODE, V_BAND, V_CLOCK, V_KEYPAD, V_SSTV, V_DECODER, V_SONDE, V_GRID, V_HW, V_FILTER, V_TCAL } view_t;

static settings_t  *S;
static const char *ui_am_name(void) { return S->am_bc ? "AM BC" : "AM"; }   /* the two AM presets */
const char *ui_sam_name(int sb) { return sb == 1 ? "SAM-U" : sb == 2 ? "SAM-L" : "SAM"; }
static const char *mode_name_now(int m) { return m == DM_AM ? ui_am_name() : m == DM_SAM ? ui_sam_name(S->sam_sb) : ui_mode_name(m); }
static const char *mode_text(void) { return mode_name_now(S->mode); }
static ui_status_t *ST;
static spec_t      *SP;
static view_t s_view;
static int    s_sel = -1;                    /* selected row of a list, or field */
static int    s_cat[2];                      /* category shown in MENU [0] and DSP [1] */
static int    s_band_tab, s_band_page;       /* BAND: 0 amateur, 1 broadcast, 2 memories (page) */
static char   s_dec[DEC_MAX][56];
static int    s_ndec;
static bool   s_dec_dirty = true, s_full = true, s_content_dirty = true, s_spec_dirty;
static char   s_keys[16];                    /* keypad entry */
static int    s_clock[3];                    /* CLOCK screen: h, m, s */
static int    s_clock_f;                     /* CLOCK screen: the field the knobs set */
static int    s_grid[6];                     /* GRID screen: locator characters as indexes (A-R A-R 0-9 0-9 a-x a-x) */
static int    s_grid_f;                      /* GRID screen: the field the knobs set */
static bool   s_haptic;                      /* a tap hit a button (ui_take_haptic) */

/* touch / long press */
static bool     s_down;
static int      s_dx, s_dy;
static uint32_t s_down_ms;
static bool     s_long_done;
static bool     s_map_drag;                  /* the finger is moving the zoomed spot map */
static int      s_mx, s_my;                  /* where the drag was at the last move */
#define DRAG_PX       8                      /* a move this far is a drag, not a tap */
#define LONG_MS       800u                   /* long press: rail buttons, memories */
#define LONG_SPEC_MS  2000u                  /* long press on the spectrum / waterfall: zoom */
#define BATT_SHOW_MS  2000u                  /* battery tapped: voltage shown this long */
static uint32_t s_batt_until;                /* show the voltage until this time (0 = no) */

/* draw cache: last text drawn per element */
enum { E_NAV, E_FREQ, E_CHIPS, E_SLAB, E_SMETER, E_INFO, E_CLOCK, E_BAT, E_KNOB1, E_KNOB2, E_OUT, E_DOT, E_SNR, E_COUNT };
static char s_cache[E_COUNT][96];

static bool changed(int e, const char *now)
{
    if (!s_full && strncmp(s_cache[e], now, sizeof s_cache[e] - 1) == 0) return false;
    snprintf(s_cache[e], sizeof s_cache[e], "%s", now);
    return true;
}

/* ---------------------------------------------------------------- primitives */
static int tiny_w(const char *t) { return gfx_text_width(&font_tiny, t); }
static int small_w(const char *t) { return gfx_text_width(&font_small, t); }
static bool in(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }
/* the rail's noise-reduction box: off -> NR (spectral) -> NR N (neural, when built) -> off */
static void nr_step(void)
{
    if (!S->nr_on) { S->nr_on = 1; S->nr_type = NR_TYPE_SPECTRAL; }
    else if (S->nr_type == NR_TYPE_SPECTRAL && COOEE_HN) S->nr_type = NR_TYPE_NEURAL;
    else S->nr_on = 0;
}

/* a button: fill, outline, text centred (font f) */
static void button(int x, int y, int w, int h, const gfx_font_t *f, const char *t, bool on)
{
    gfx_color_t bg = on ? ACC_BG : SURF;
    gfx_fill(x, y, w, h, bg);
    gfx_rect(x, y, w, h, on ? ACC : LINE);
    gfx_text(x + (w - gfx_text_width(f, t)) / 2, y + (h - f->h) / 2, f, t, on ? ACC : FG, bg);
}

static void tri(int cx, int y, int h, bool up, gfx_color_t c)   /* filled triangle, apex up or down */
{
    for (int r = 0; r < h; ++r) {
        int w = 1 + 2 * (up ? r : h - 1 - r);
        gfx_fill(cx - w / 2, y + r, w, 1, c);
    }
}

/* 16 x 16 icons, '#' = ink, drawn as horizontal runs */
static void icon(int x, int y, const char *const rows[16], gfx_color_t c)
{
    for (int r = 0; r < 16; ++r)
        for (int i = 0; i < 16;) {
            if (rows[r][i] != '#') { ++i; continue; }
            int j = i; while (j < 16 && rows[r][j] == '#') ++j;
            gfx_fill(x + i, y + r, j - i, 1, c);
            i = j;
        }
}

/* ---------------------------------------------------------------- settings rows */
typedef enum { T_TOGGLE, T_INT, T_ENUM, T_ACTION } tkind_t;
typedef struct {
    const char *label;
    tkind_t kind;
    uint8_t  sz;                 /* 1 u8, 2 s8, 3 u16, 4 s32 */
    size_t   off;                /* offset in settings_t */
    int32_t  mn, mx, step;
    const char *const *names;    /* T_ENUM labels */
    const char *unit;
    int      act;                /* T_ACTION: what it opens */
} row_t;

#define F(field)  offsetof(settings_t, field)
static const char *const ANT[]   = { "50 Ohm", "Hi-Z" };
static const char *const VBAT[]  = { "Standard", "Low" };
static const char *const AGCN[]  = { "Off", "Fast", "Medium", "Slow", "Long" };
static const char *const EQN[]   = { "Off", "Soft", "Live", "Club", "Rock", "Bass", "Jazz", "Pop", "Voice" };
static const char *const FONTN[] = { "Default", "Cooee" };   /* settings font, GFX_FONT_* */
static const char *const COLN[]  = { "Inferno", "Turbo", "Rainbow", "Magma", "Okabe-Ito" };
static const char *const NBC[]   = { "1", "2", "3", "4", "5 cubic", "6 cubic" };
static const char *const NRT[]   = { "Spectral", "Neural" };
static const char *const OUTN_LONG[] = { "Headphones", "Speaker", "Both" };   /* OUT_HP, OUT_SPK, OUT_BOTH */
static const char *const BAUDN[] = { "45.45", "50", "75", "Auto" };
static const char *const SHIFTN[] = { "85", "170", "425", "450", "850", "Auto" };
static const char *const REVN[]  = { "Off", "On", "Auto" };  /* also LNA/MIX1 GR */
static const char *const ISMBW[] = { "+-10 kHz", "+-20 kHz", "+-40 kHz" };
static const char *const DCN[]   = { "On", "Off" };
static const char *const HAPN[]  = { "Off", "Audio", "Flash", "Both" };
static const char *const ANFN[]  = { "Off", "Light", "Strong" };
static const char *const TFN[]   = { "Off", "Low", "Mid", "High" };       /* 40 / 60 / 80 ms */

#define ACT_CLOCK 1000
#define ACT_GRID  1001
#define ACT_HW    1002
#define ACT_TCAL  1003
#define ROW(l, k, sz, f, mn, mx, st, nm, u, a) { l, k, sz, F(f), mn, mx, st, nm, u, a }
#define TOG(l, f) { l, T_TOGGLE, 1, F(f), 0, 1, 1, NULL, NULL, 0 }
#define ACTN(l, a) { l, T_ACTION, 0, 0, 0, 0, 0, NULL, NULL, a }

/* MENU */
static const row_t R_RADIO[] = {
    ROW("Antenna", T_ENUM, 1, ant_hiz, 0, 1, 1, ANT, NULL, 0),
    TOG("Preamp", preamp),
    ROW("Attenuator", T_INT, 1, att_db, 0, 30, 1, NULL, "dB", 0),
    ROW("RF gain", T_INT, 1, rf_gain, 0, 60, 1, NULL, "dB", 0),          /* 60 = AGC */
    ROW("LNA gain red.", T_ENUM, 1, lna_gr, 0, 2, 1, REVN, NULL, 0),    /* Auto: on 1.8-4.5 MHz */
    TOG("Mixer gain red.", mix_gr),
    ROW("Freq correction", T_INT, 4, fcorr_hz, -20000, 20000, 1, NULL, "Hz", 0),
};
static const row_t R_DISPLAY[] = {
    ROW("Brightness min", T_INT, 1, bright_min, 1, 100, 1, NULL, "", 0),
    ROW("Brightness max", T_INT, 1, bright_max, 1, 100, 1, NULL, "", 0),
    ROW("Dim after", T_INT, 1, reduce_time, 0, 240, 5, NULL, "s", 0),
    ROW("Sleep after", T_INT, 1, sleep_time, 0, 240, 5, NULL, "s", 0),
    TOG("LCD sleep", lcd_sleep),
    ROW("Font", T_ENUM, 1, font, 0, GFX_FONT_COUNT - 1, 1, FONTN, NULL, 0),
    TOG("Inverted", invert),
};
static const row_t R_TOUCH[] = {
    ROW("Touch filter", T_ENUM, 1, touch_filter, 0, 3, 1, TFN, NULL, 0),   /* ghost touches: a touch counts after 40/60/80 ms */
    ACTN("Touch calibration", ACT_TCAL),
};
static const row_t R_SPECTRUM[] = {
    ROW("Averaging", T_INT, 1, fft_ave, 0, 10, 1, NULL, "", 0),
    ROW("Range", T_INT, 1, fft_scale, 20, 120, 5, NULL, "dB", 0),
    ROW("Colours", T_ENUM, 1, fft_color, 0, SPEC_NPAL - 1, 1, COLN, NULL, 0),
    ROW("Panorama share", T_INT, 1, pan_percent, 10, 90, 5, NULL, "%", 0),
    ROW("Waterfall delay", T_INT, 1, wtf_delay, 0, 10, 1, NULL, "", 0),
    ROW("Waterfall gain", T_INT, 1, wtf_gain, 0, 100, 5, NULL, "", 0),
    ROW("DC reject", T_ENUM, 1, dc_show, 0, 1, 1, DCN, NULL, 0),   /* dc_show 0 = on */
};
static const row_t R_DECODERS[] = {
    ROW("Min SNR", T_INT, 2, min_snr, -30, 30, 1, NULL, "dB", 0),
    ROW("RTTY baud", T_ENUM, 1, rtty_baud_i, 0, 3, 1, BAUDN, NULL, 0),
    ROW("RTTY shift", T_ENUM, 1, rtty_shift_i, 0, 5, 1, SHIFTN, NULL, 0),
    ROW("RTTY reverse", T_ENUM, 1, rtty_rev, 0, 2, 1, REVN, NULL, 0),
    ROW("ISM channel", T_ENUM, 1, ism_bw, 0, 2, 1, ISMBW, NULL, 0),
    ACTN("My locator", ACT_GRID),
};
static const row_t R_SYSTEM[] = {
    ACTN("Set clock", ACT_CLOCK),
    TOG("Knob 1 reverse", enc1_rev),
    TOG("Knob 2 reverse", enc2_rev),
    ROW("Battery", T_ENUM, 1, vbat_low, 0, 1, 1, VBAT, NULL, 0),
    ROW("Audio output", T_ENUM, 1, out, 0, 2, 1, OUTN_LONG, NULL, 0),
    TOG("USB audio", usb_audio),
    ROW("Haptic", T_ENUM, 1, haptic, 0, HAPTIC_COUNT - 1, 1, HAPN, NULL, 0),
    ACTN("HW status", ACT_HW),
};
/* DSP */
static const row_t R_AGC[] = {
    ROW("AGC", T_ENUM, 1, agc_mode, 0, AGC_COUNT - 1, 1, AGCN, NULL, 0),
    ROW("AGC limit", T_INT, 1, agc_lim, 10, 100, 1, NULL, "%", 0),
    ROW("AGC max gain", T_INT, 1, agc_gain, 0, 100, 1, NULL, "dB", 0),
    ROW("Manual gain", T_INT, 2, man_gain, -60, 60, 1, NULL, "dB", 0),   /* the audio gain with AGC off */
};
static const row_t R_NOISE[] = {
    TOG("Noise reduction", nr_on),
    ROW("NR type", T_ENUM, 1, nr_type, 0, COOEE_HN ? NR_TYPE_COUNT - 1 : 0, 1, NRT, NULL, 0),
    ROW("NR level", T_INT, 1, nr_thresh, 1, 10, 1, NULL, "", 0),
    TOG("Noise blanker", nb_on),
    ROW("NB threshold", T_INT, 1, nb_thresh, 1, 50, 1, NULL, "", 0),
    ROW("NB config", T_ENUM, 1, nb_config, 0, 5, 1, NBC, NULL, 0),
};
static const row_t R_SQUELCH[] = {
    TOG("Squelch", sql_on),
    ROW("Threshold", T_INT, 1, sql_thresh, 0, 100, 1, NULL, "", 0),
    TOG("Adaptive", asql_on),
};
static const row_t R_TONE[] = {
    TOG("Notch", notch_on),
    ROW("Notch freq", T_INT, 3, notch_hz, 100, 4000, 10, NULL, "Hz", 0),
    ROW("EQ", T_ENUM, 1, eq_type, 0, 8, 1, EQN, NULL, 0),
    TOG("WFM stereo", wfm_stereo),
    ROW("Auto notch", T_ENUM, 1, anf_mode, 0, 2, 1, ANFN, NULL, 0),        /* steady tones, heterodynes; not CW or WFM */
};

typedef struct { const char *name; const row_t *rows; int n; } cat_t;
#define CAT(nm, r) { nm, r, (int)(sizeof r / sizeof r[0]) }
static const cat_t C_SETUP[] = { CAT("Radio", R_RADIO), CAT("Display", R_DISPLAY), CAT("Spectrum", R_SPECTRUM),
                                 CAT("Decoders", R_DECODERS), CAT("System", R_SYSTEM), CAT("Touch", R_TOUCH), { "Credits", NULL, 0 } };
static const cat_t C_DSP[] = { CAT("AGC", R_AGC), CAT("Noise", R_NOISE), CAT("Squelch", R_SQUELCH), CAT("Tone", R_TONE) };
#define NCAT_SETUP ((int)(sizeof C_SETUP / sizeof C_SETUP[0]))
#define NCAT_DSP   ((int)(sizeof C_DSP / sizeof C_DSP[0]))
enum { CAT_RADIO, CAT_DISPLAY, CAT_SPECTRUM, CAT_DECODERS, CAT_SYSTEM, CAT_CREDITS };

/* list screens: categories at the left, rows (or the credits) at the right */
#define CAT_X    52
#define CAT_W    90
#define CAT_Y0   (CONT_Y + 4)
#define CAT_DY   32
#define CAT_H    30
#define LST_X    148
#define LST_W    276
#define LST_Y0   (CONT_Y + 2)
#define LST_DY   31

/* MENU > Credits: text in place of the rows (font_tiny, 38 characters a line; '#' a
 * heading in font_small, "" a gap). Longer than the pane: the tuning knob scrolls it
 * a line a detent, with a bar at the right. */
static const char *const CREDITS[] = {
    "#COOEE SDR",
    "Open firmware for the Malahit-DSP1",
    "by VK3TR. An independent project:",
    "not affiliated with or endorsed by",
    "the Malahit's designer.",
    "GPL v3 - github.com/VK3TR/Cooee.SDR",
    "",
    "#MALAHIT-DSP1",
    "Receiver and original firmware by",
    "Georgy, RX9CIM. This project would",
    "not be possible without his",
    "excellent design.",
    "malahiteam.com",
    "",
    "#OPEN-SOURCE CODE",
    "ft8_lib (MIT)",
    "KISS FFT (BSD), in ft8_lib",
    "TinyUSB (MIT)",
    "CMSIS, STM32H7 headers (Apache-2.0)",
    "wsprd, from WSJT-X (GPL v3)",
    "horusdemodlib (LGPL-2.1)",
    "DeepCW model (MIT)",
    "GALENA SDR, Selenium2106 (GPL v3)",
    "DejaVu fonts (Bitstream Vera)",
    "Natural Earth map (public domain)",
};
#define N_CREDITS ((int)(sizeof CREDITS / sizeof CREDITS[0]))
#define CRED_Y0   (CONT_Y + 2)
#define CRED_Y1   (CONT_Y + CONT_H - 2)
static int s_cred_top;                            /* first line shown */
static int cred_h(int i) { return CREDITS[i][0] == '#' ? font_small.h : !CREDITS[i][0] ? 4 : font_tiny.h; }
static int cred_max_top(void)                     /* the last top line that still fills the pane */
{
    int h = 0, i = N_CREDITS;
    while (i > 0 && h + cred_h(i - 1) <= CRED_Y1 - CRED_Y0) h += cred_h(--i);
    return i;
}
static void draw_credits(void)
{
    gfx_fill(LST_X, CONT_Y, LST_W, CONT_H, BG);
    int y = CRED_Y0, i = s_cred_top;
    for (; i < N_CREDITS && y + cred_h(i) <= CRED_Y1; y += cred_h(i++)) {
        const char *t = CREDITS[i];
        if (t[0] == '#') gfx_text(LST_X + 4, y, &font_small, t + 1, ACC, BG);
        else if (t[0]) gfx_text(LST_X + 4, y, &font_tiny, t, FG, BG);
    }
    int mt = cred_max_top();
    if (mt > 0) {                                     /* scroll bar */
        const int bx = LST_X + LST_W - 3, bh = CRED_Y1 - CRED_Y0;
        int th = bh * (N_CREDITS - mt) / N_CREDITS, ty = CRED_Y0 + (bh - th) * s_cred_top / mt;
        gfx_fill(bx, CRED_Y0, 3, bh, LINE2);
        gfx_fill(bx, ty, 3, th, ACC);
    }
}

static bool list_view(void) { return s_view == V_SETUP || s_view == V_DSP; }
static const cat_t *cats(int *n)
{
    if (s_view == V_DSP) { *n = NCAT_DSP; return C_DSP; }
    *n = NCAT_SETUP; return C_SETUP;
}
static int *cat_i(void) { return &s_cat[s_view == V_DSP]; }
static const cat_t *cur_cat(void) { int n; const cat_t *c = cats(&n); return &c[*cat_i() < n ? *cat_i() : 0]; }

static int32_t tget(const row_t *t)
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
static void tset(const row_t *t, int32_t v)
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

static void row_value(const row_t *t, char *b, size_t n)
{
    int32_t v = t->kind == T_ACTION ? 0 : tget(t);
    switch (t->kind) {
    case T_TOGGLE: snprintf(b, n, "%s", v ? "On" : "Off"); break;
    case T_ENUM: snprintf(b, n, "%s", t->names[v]); break;
    case T_INT:
        if (t->unit && t->unit[0]) snprintf(b, n, "%ld %s", (long)v, t->unit); else snprintf(b, n, "%ld", (long)v);
        if ((t->off == F(reduce_time) || t->off == F(sleep_time)) && v == 0) snprintf(b, n, "Off");
        if (t->off == F(rf_gain) && v >= 60) snprintf(b, n, "AGC");
        break;
    case T_ACTION:
        if (t->act == ACT_GRID) snprintf(b, n, "%s >", S->qth[0] ? S->qth : "not set");
        else snprintf(b, n, ">");
        break;
    }
}

/* ---------------------------------------------------------------- list screens (MENU, DSP)
 * Categories in a column on the left, the category's settings as rows on the right. A
 * tap on a switch or a choice changes it; a tap on a number selects the row for the
 * volume knob. The tuning knob moves the selection. */

static void draw_cat(int i)
{
    int n; const cat_t *c = cats(&n);
    if (i < 0 || i >= n) return;
    bool on = i == *cat_i();
    int y = CAT_Y0 + i * CAT_DY;
    gfx_fill(CAT_X, y, CAT_W, CAT_H, on ? ACC_BG : BG);
    gfx_text(CAT_X + 6, y + (CAT_H - font_small.h) / 2, &font_small, c[i].name, on ? ACC : FG, on ? ACC_BG : BG);
}

static void draw_row(int i)
{
    const cat_t *c = cur_cat();
    if (i < 0 || i >= c->n) return;
    const row_t *t = &c->rows[i];
    int y = LST_Y0 + i * LST_DY;
    bool sel = i == s_sel;
    gfx_color_t bg = sel ? RAISE : BG;
    gfx_fill(LST_X, y, LST_W, LST_DY - 1, bg);
    gfx_fill(LST_X, y + LST_DY - 1, LST_W, 1, LINE2);
    gfx_text(LST_X + 6, y + (LST_DY - 1 - font_small.h) / 2, &font_small, t->label, FG, bg);
    int rx = LST_X + LST_W - 6;
    if (t->kind == T_TOGGLE) {                                    /* a switch */
        bool on = tget(t) != 0;
        int sx = rx - 30, sy = y + 8;
        gfx_fill(sx, sy, 30, 14, on ? ACC : LINE);
        gfx_fill(on ? sx + 18 : sx + 2, sy + 2, 10, 10, on ? ACC_DK : DIM);
        return;
    }
    char v[24]; row_value(t, v, sizeof v);
    gfx_color_t vc = sel ? ACC : FG;
    gfx_text(rx - small_w(v), y + (LST_DY - 1 - font_small.h) / 2, &font_small, v, vc, bg);
}

static void draw_list(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    gfx_fill(LST_X - 4, CONT_Y + 4, 1, CONT_H - 8, LINE2);
    int n; cats(&n);
    for (int i = 0; i < n; ++i) draw_cat(i);
    const cat_t *c = cur_cat();
    if (!c->rows) { draw_credits(); return; }         /* Credits */
    for (int i = 0; i < c->n; ++i) draw_row(i);
}

static void list_select(int i)                   /* move the selection, redraw both rows */
{
    int old = s_sel; s_sel = i;
    if (old != i) draw_row(old);
    draw_row(i);
}

static void go(view_t v);
static void tcal_start(void);                      /* touch calibration (before ui_touch) */
static void draw_tcal(void);
static bool s_tc_full;
static ui_action_t tap_list(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    int n; cats(&n);
    if (x >= CAT_X && x < CAT_X + CAT_W) {
        int i = (y - CAT_Y0) / CAT_DY;
        if (y < CAT_Y0 || i >= n || (y - CAT_Y0) % CAT_DY >= CAT_H) return a;
        s_haptic = true;
        if (i != *cat_i()) { *cat_i() = i; s_sel = -1; s_cred_top = 0; s_content_dirty = true; }
        return a;
    }
    if (x < LST_X || x >= LST_X + LST_W || y < LST_Y0) return a;
    const cat_t *c = cur_cat();
    int i = (y - LST_Y0) / LST_DY;
    if (i >= c->n) return a;
    s_haptic = true;
    const row_t *t = &c->rows[i];
    switch (t->kind) {
    case T_TOGGLE: tset(t, !tget(t)); break;
    case T_ENUM: tset(t, tget(t) >= t->mx ? t->mn : tget(t) + 1); break;   /* steps, wraps */
    case T_ACTION:
        if (t->act == ACT_TCAL) { tcal_start(); return a; }
        go(t->act == ACT_CLOCK ? V_CLOCK : t->act == ACT_GRID ? V_GRID : V_HW);
        return a;
    default: break;
    }
    list_select(i);
    return a;
}

/* ---------------------------------------------------------------- decoders */
static const char *const DECN[DEC_COUNT] = { "Off", "CW", "RTTY", "FT8", "FT4", "WSPR", "SONDE", "HORUS",
                                              "APRS", "AIS", "POCSAG", "SSTV", "MESH", "NAVTEX", "WEFAX", "M17", "ISM" };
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

/* ---------------------------------------------------------------- grids of buttons
 * MODE, BAND, DECODE and the keypad: four columns between the rails. */
#define GB_W   89
#define GB_DX  95
#define GB_X(c) (52 + (c) * GB_DX)

/* ---------------------------------------------------------------- MODE
 * The seven modes (a tap chooses and goes back to the main screen; AM in AM swaps
 * its presets), then the tuning step (a tap chooses, stays): two rows of five and four. */
#define MD_Y0   (CONT_Y + 22)
#define MD_H    46
#define MD_DY   52
#define ST_Y    (CONT_Y + 150)
#define ST_W    70
#define ST_DX   75
#define ST_H    36
#define ST_DY   42
#define ST_COLS 5
#define ST_X(i) (52 + ((i) % ST_COLS) * ST_DX)
#define ST_YI(i) (ST_Y + ((i) / ST_COLS) * ST_DY)
static const uint8_t MODE_ORDER[DM_COUNT] = { DM_USB, DM_LSB, DM_AM, DM_SAM, DM_CW, DM_NFM, DM_WFM };
static const char *const STEPN[UI_NSTEPS] = { "10", "100", "1k", "5k", "9k", "10k", "12.5k", "25k", "100k" };
static void mode_rect(int i, int *x, int *y) { *x = GB_X(i % 4); *y = MD_Y0 + (i / 4) * MD_DY; }
static void draw_mode(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    gfx_text(52, CONT_Y + 4, &font_tiny, "MODE", FG, BG);
    for (int i = 0; i < DM_COUNT; ++i) {
        int x, y; mode_rect(i, &x, &y);
        int m = MODE_ORDER[i];
        button(x, y, GB_W, MD_H, &font_small, mode_name_now(m), S->mode == m);
    }
    gfx_text(52, ST_Y - 18, &font_tiny, "TUNING STEP (Hz)", FG, BG);
    for (int i = 0; i < UI_NSTEPS; ++i) button(ST_X(i), ST_YI(i), ST_W, ST_H, &font_small, STEPN[i], S->step_i == i);
}
static void to_main(void);
static ui_action_t tap_mode(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    for (int i = 0; i < DM_COUNT; ++i) {
        int bx, by; mode_rect(i, &bx, &by);
        if (!in(x, y, bx, by, GB_W, MD_H)) continue;
        s_haptic = true;
        int m = MODE_ORDER[i];
        if (m == DM_AM && S->mode == DM_AM) settings_am_toggle(S);   /* AM <-> AM BC */
        if (m == DM_SAM && S->mode == DM_SAM) S->sam_sb = (uint8_t)((S->sam_sb + 1) % 3);   /* SAM -> SAM-U -> SAM-L */
        S->mode = (uint8_t)m;
        to_main();
        return a;
    }
    for (int i = 0; i < UI_NSTEPS; ++i) {
        if (!in(x, y, ST_X(i), ST_YI(i), ST_W, ST_H)) continue;
        s_haptic = true;
        S->step_i = (uint8_t)i;
        s_content_dirty = true;
        return a;
    }
    return a;
}

/* ---------------------------------------------------------------- BAND
 * Tabs: AMATEUR and BROADCAST (a tap tunes to the band and goes back to the main
 * screen), MEMORIES (a tap recalls, a long press stores; the tuning knob pages). */
typedef struct { const char *name, *range; uint32_t hz, lo, hi; uint8_t mode; } bandbtn_t;
static const bandbtn_t B_HAM[] = {
    { "160 m", "1.800-1.875",   1840000u,    1800000u,    1875000u, DM_LSB },
    { "80 m",  "3.500-3.800",   3600000u,    3500000u,    3800000u, DM_LSB },
    { "60 m",  "5.351-5.367",   5357000u,    5351500u,    5366500u, DM_USB },
    { "40 m",  "7.000-7.300",   7100000u,    7000000u,    7300000u, DM_LSB },
    { "30 m",  "10.10-10.15",  10120000u,   10100000u,   10150000u, DM_USB },
    { "20 m",  "14.00-14.35",  14200000u,   14000000u,   14350000u, DM_USB },
    { "17 m",  "18.07-18.17",  18130000u,   18068000u,   18168000u, DM_USB },
    { "15 m",  "21.00-21.45",  21250000u,   21000000u,   21450000u, DM_USB },
    { "12 m",  "24.89-24.99",  24940000u,   24890000u,   24990000u, DM_USB },
    { "10 m",  "28.0-29.7",    28500000u,   28000000u,   29700000u, DM_USB },
    { "6 m",   "50-54",        50150000u,   50000000u,   54000000u, DM_USB },
    { "2 m",   "144-148",     146500000u,  144000000u,  148000000u, DM_NFM },
    { "70 cm", "420-450",     439000000u,  420000000u,  450000000u, DM_NFM },
    { "23 cm", "1240-1300",  1296200000u, 1240000000u, 1300000000u, DM_USB },
};
static const bandbtn_t B_BC[] = {
    { "MW",    "0.53-1.70",      774000u,     530000u,    1700000u, DM_AM },
    { "120 m", "2.30-2.50",     2400000u,    2300000u,    2500000u, DM_AM },
    { "90 m",  "3.20-3.40",     3300000u,    3200000u,    3400000u, DM_AM },
    { "75 m",  "3.90-4.00",     3950000u,    3900000u,    4000000u, DM_AM },
    { "60 m",  "4.75-5.06",     4900000u,    4750000u,    5060000u, DM_AM },
    { "49 m",  "5.90-6.20",     6000000u,    5900000u,    6200000u, DM_AM },
    { "41 m",  "7.20-7.45",     7300000u,    7200000u,    7450000u, DM_AM },
    { "31 m",  "9.40-9.90",     9600000u,    9400000u,    9900000u, DM_AM },
    { "25 m",  "11.6-12.1",    11800000u,   11600000u,   12100000u, DM_AM },
    { "22 m",  "13.57-13.87",  13700000u,   13570000u,   13870000u, DM_AM },
    { "19 m",  "15.1-15.8",    15400000u,   15100000u,   15800000u, DM_AM },
    { "16 m",  "17.48-17.9",   17700000u,   17480000u,   17900000u, DM_AM },
    { "13 m",  "21.45-21.85",  21600000u,   21450000u,   21850000u, DM_AM },
    { "11 m",  "25.67-26.1",   25800000u,   25670000u,   26100000u, DM_AM },
    { "FM",    "87.5-108",     98100000u,   87500000u,  108000000u, DM_WFM },
    { "Air",   "118-137",     128000000u,  118000000u,  137000000u, DM_AM },
};
#define N_HAM ((int)(sizeof B_HAM / sizeof B_HAM[0]))
#define N_BC  ((int)(sizeof B_BC / sizeof B_BC[0]))
#define MEM_PER_PAGE 16
#define MEM_PAGES ((SET_NMEM + MEM_PER_PAGE - 1) / MEM_PER_PAGE)
#define TAB_Y   (CONT_Y + 4)
#define TAB_H   22
#define TAB_W   122
#define BB_Y0   (CONT_Y + 34)
#define BB_H    44
#define BB_DY   50
static void band_rect(int i, int *x, int *y) { *x = GB_X(i % 4); *y = BB_Y0 + (i / 4) * BB_DY; }
static int band_cells(void) { return s_band_tab == 0 ? N_HAM : s_band_tab == 1 ? N_BC : MEM_PER_PAGE; }

static void draw_band_cell(int i)
{
    int x, y; band_rect(i, &x, &y);
    if (s_band_tab < 2) {
        const bandbtn_t *b = s_band_tab ? &B_BC[i] : &B_HAM[i];
        bool on = S->freq_hz >= b->lo && S->freq_hz <= b->hi;
        gfx_color_t bg = on ? ACC_BG : SURF;
        gfx_fill(x, y, GB_W, BB_H, bg); gfx_rect(x, y, GB_W, BB_H, on ? ACC : LINE);
        gfx_text(x + 6, y + 4, &font_small, b->name, on ? ACC : FG, bg);
        gfx_text(x + 6, y + 25, &font_tiny, b->range, FG, bg);
        return;
    }
    int cell = s_band_page * MEM_PER_PAGE + i;
    if (cell >= (int)SET_NMEM) { gfx_fill(x, y, GB_W, BB_H, BG); return; }
    const mem_cell_t *m = settings_mem(S, (unsigned)cell);
    bool on = m->used && m->freq_hz == S->freq_hz;
    gfx_color_t bg = on ? ACC_BG : SURF;
    gfx_fill(x, y, GB_W, BB_H, bg); gfx_rect(x, y, GB_W, BB_H, on ? ACC : LINE);
    char l[16], v[24];
    snprintf(l, sizeof l, "M%d", cell + 1);
    gfx_text(x + 6, y + 4, &font_tiny, l, on ? ACC : FG, bg);
    if (m->used) {
        const char *mn = ui_mode_name(m->mode);
        gfx_text(x + GB_W - 6 - tiny_w(mn), y + 4, &font_tiny, mn, FG, bg);
        snprintf(v, sizeof v, "%lu.%03lu", (unsigned long)(m->freq_hz / 1000000u), (unsigned long)(m->freq_hz / 1000u % 1000u));
    } else snprintf(v, sizeof v, "---");
    gfx_text(x + 6, y + 21, &font_small, v, m->used ? FG : FG, bg);
}

static void draw_band(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    gfx_fill(52, TAB_Y, 3 * TAB_W + 6, TAB_H, SURF);
    for (int t = 0; t < 3; ++t) {
        char l[24];
        if (t < 2) snprintf(l, sizeof l, "%s", t ? "BROADCAST" : "AMATEUR");
        else snprintf(l, sizeof l, "MEMORIES %d/%d", s_band_page + 1, (int)MEM_PAGES);
        bool on = t == s_band_tab;
        int x = 52 + t * (TAB_W + 3);
        gfx_fill(x + 2, TAB_Y + 2, TAB_W - 4, TAB_H - 4, on ? LINE : SURF);
        gfx_text(x + (TAB_W - tiny_w(l)) / 2, TAB_Y + (TAB_H - font_tiny.h) / 2, &font_tiny, l, on ? FG : FG, on ? LINE : SURF);
    }
    for (int i = 0; i < band_cells(); ++i) draw_band_cell(i);
}

static int hit_band(int x, int y)
{
    for (int i = 0; i < band_cells(); ++i) { int bx, by; band_rect(i, &bx, &by); if (in(x, y, bx, by, GB_W, BB_H)) return i; }
    return -1;
}

static ui_action_t tap_band(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (y >= TAB_Y && y < TAB_Y + TAB_H && x >= 52 && x < 52 + 3 * (TAB_W + 3)) {
        int t = (x - 52) / (TAB_W + 3);
        s_haptic = true;
        if (t == 2 && s_band_tab == 2) s_band_page = (s_band_page + 1) % (int)MEM_PAGES;   /* MEMORIES again: next page */
        s_band_tab = t; s_content_dirty = true;
        return a;
    }
    int i = hit_band(x, y);
    if (i < 0) return a;
    s_haptic = true;
    if (s_band_tab < 2) {
        const bandbtn_t *b = s_band_tab ? &B_BC[i] : &B_HAM[i];
        if (b->mode == DM_AM && S->mode != DM_AM && !S->am_bc && s_band_tab == 1) settings_am_toggle(S);   /* broadcast: AM BC */
        S->freq_hz = b->hz; S->mode = b->mode;
        uint32_t hz; uint8_t md = S->mode;                       /* a decoder on: its standard frequency in the band */
        if (S->decoder != DEC_OFF && band_plan_snap(S->decoder, b->hz, &hz, &md)) { S->freq_hz = hz; S->mode = md; }
        to_main();
        return a;
    }
    int cell = s_band_page * MEM_PER_PAGE + i;
    if (cell < (int)SET_NMEM && settings_mem(S, (unsigned)cell)->used) { a.kind = UIA_RECALL_MEM; a.arg = cell; to_main(); }
    return a;
}

/* ---------------------------------------------------------------- keypad */
static const char *const KEYS[16] = { "1", "2", "3", "MHz", "4", "5", "6", "kHz", "7", "8", "9", "CLR", ".", "0", "<", "X" };
#define KP_Y0  (CONT_Y + 26)
#define KP_H   46
#define KP_DY  52
static void key_rect(int i, int *x, int *y) { *x = GB_X(i % 4); *y = KP_Y0 + (i / 4) * KP_DY; }
static void draw_keys_line(void)
{
    char t[40]; snprintf(t, sizeof t, "Frequency: %s_", s_keys);
    gfx_fill(CX, CONT_Y + 2, CW, font_small.h + 2, BG);
    gfx_text(52, CONT_Y + 3, &font_small, t, FG, BG);
}
static void draw_keypad(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    draw_keys_line();
    for (int i = 0; i < 16; ++i) {
        int x, y; key_rect(i, &x, &y);
        gfx_fill(x, y, GB_W, KP_H, SURF); gfx_rect(x, y, GB_W, KP_H, LINE);
        gfx_text(x + (GB_W - gfx_text_width(&font_med, KEYS[i])) / 2, y + (KP_H - font_med.h) / 2, &font_med, KEYS[i],
                 (i % 4 == 3) ? ACC : FG, SURF);
    }
}

/* ---------------------------------------------------------------- decoder choice
 * DECODE: one button per decoder, a tap selects and goes back to the main screen;
 * the volume knob steps through. SONDE opens the radiosonde screen (V_SONDE). The CW
 * and RTTY buttons toggle (only in a build with make NN=1): a tap on CW while CW is
 * the decoder swaps CW and CW-DEEP (the DeepCW neural decoder), on RTTY while RTTY is
 * the decoder RTTY and RTTY-DEEP (our neural RTTY model); otherwise they select it as
 * it was last. */
#define DB_Y0  (CONT_Y + 22)
#define DB_H   44
#define DB_DY  50
static void dec_rect(int i, int *x, int *y) { *x = GB_X(i % 4); *y = DB_Y0 + (i / 4) * DB_DY; }
/* the buttons in screen order (HORUS is on the SONDE screen) */
static const uint8_t DEC_SLOT[] = { DEC_OFF, DEC_CW, DEC_RTTY, DEC_FT8, DEC_FT4, DEC_WSPR, DEC_SONDE, DEC_APRS,
                                    DEC_AIS, DEC_POCSAG, DEC_SSTV, DEC_MESH, DEC_NAVTEX, DEC_WEFAX, DEC_M17, DEC_ISM };
#define NSLOT ((int)(sizeof DEC_SLOT / sizeof DEC_SLOT[0]))
static int slot_of(int dec)                      /* HORUS: the SONDE button */
{
    if (dec == DEC_HORUS) dec = DEC_SONDE;
    for (int i = 0; i < NSLOT; ++i) if (DEC_SLOT[i] == dec) return i;
    return 0;
}
static void draw_decbtn(int slot)
{
    int x, y; dec_rect(slot, &x, &y);
    int d = DEC_SLOT[slot];
    button(x, y, GB_W, DB_H, &font_small, d == DEC_SONDE ? "SONDE >" : dec_label(d), slot_of(S->decoder) == slot);
}
static void draw_decoders(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    gfx_text(52, CONT_Y + 4, &font_tiny, "DECODER", FG, BG);
    for (int i = 0; i < NSLOT; ++i) draw_decbtn(i);
}

/* SONDE screen: the radiosonde types and HORUS (amateur balloons), one button each in
 * a row, a line about each below; Back returns to the decoder screen. A tap selects
 * (SONDE with that type, or HORUS) and goes back to the main screen. */
#define SB_HORUS   SONDE_COUNT
#define SONDE_BACK (SONDE_COUNT + 1)
#define SN_W  70
#define SN_DX 76
static void sonde_rect(int i, int *x, int *y) { *x = 52 + i * SN_DX; *y = CONT_Y + 22; }
static bool sonde_on(int i)
{
    if (i == SB_HORUS) return S->decoder == DEC_HORUS;
    return i < SONDE_COUNT && S->decoder == DEC_SONDE && S->sonde_type == i;
}
static void draw_sondebtn(int i)
{
    int x, y; sonde_rect(i, &x, &y);
    button(x, y, SN_W, DB_H, &font_small, i == SONDE_BACK ? "Back" : i == SB_HORUS ? "HORUS" : SONDEN[i], sonde_on(i));
}
static void draw_sondes(void)
{
    static const char *const D[SONDE_COUNT + 1] = {
        "RS41    Vaisala, GFSK 4800 Bd, 400-406 MHz",
        "iMet-4  InterMet, AFSK 1200 Bd, 400-406 MHz",
        "C50     Meteolabor SRS-C50, AFSK 2400 Bd",
        "HORUS   amateur balloons: v1/v2, RTTY (USB)",
    };
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    gfx_text(52, CONT_Y + 4, &font_tiny, "RADIOSONDE", FG, BG);
    for (int i = 0; i <= SONDE_BACK; ++i) draw_sondebtn(i);
    for (int i = 0; i <= SONDE_COUNT; ++i) gfx_text(52, CONT_Y + 84 + i * 20, &font_tiny, D[i], FG, BG);
    gfx_text(52, CONT_Y + 84 + (SONDE_COUNT + 1) * 20 + 8, &font_tiny, "With a fix: a QR code of the position.", FG, BG);
}

/* ---------------------------------------------------------------- CLOCK and GRID screens
 * MENU > System > Set clock: hours, minutes, seconds (UTC); MENU > Decoders > My
 * locator: the six characters of a Maidenhead locator (field A-R, square 0-9,
 * subsquare a-x). Each field has an up arrow above and a down arrow below; tap a field
 * (or an arrow) to give it to the knobs (tuning: the field, volume: its value). Set
 * writes and returns to MENU; Back returns without a change. */
#define FLD_UP_Y  (CONT_Y + 28)
#define FLD_AR_H  40
#define FLD_V_Y   (FLD_UP_Y + FLD_AR_H + 4)
#define FLD_V_H   56
#define FLD_DN_Y  (FLD_V_Y + FLD_V_H + 4)
#define FB_BX     344                        /* Set / Back */
#define FB_BW     76
#define FB_SET_Y  FLD_UP_Y
#define FB_BACK_Y (FLD_DN_Y - 4)
#define FB_BH     44
#define CLK_X(f)  (60 + (f) * 96)
#define CLK_W     80
static const int CLK_MAX[3] = { 24, 60, 60 };
#define GRD_X(f)  (56 + (f) * 44 + ((f) / 2) * 8)
#define GRD_W     40
static const int  GRD_N[6]  = { 18, 18, 10, 10, 24, 24 };
static const char GRD_C0[6] = { 'A', 'A', '0', '0', 'a', 'a' };

static void field_box(int x, int w, bool sel, const char *t)
{
    gfx_fill(x, FLD_UP_Y, w, FLD_AR_H, SURF); gfx_rect(x, FLD_UP_Y, w, FLD_AR_H, LINE);
    int th = w < 60 ? 12 : 20;
    tri(x + w / 2, FLD_UP_Y + (FLD_AR_H - th) / 2, th, true, FG);
    gfx_fill(x, FLD_DN_Y, w, FLD_AR_H, SURF); gfx_rect(x, FLD_DN_Y, w, FLD_AR_H, LINE);
    tri(x + w / 2, FLD_DN_Y + (FLD_AR_H - th) / 2, th, false, FG);
    gfx_fill(x, FLD_V_Y, w, FLD_V_H, sel ? ACC_BG : BG);
    gfx_rect(x, FLD_V_Y, w, FLD_V_H, sel ? ACC : LINE);
    gfx_text(x + (w - gfx_text_width(&font_big, t)) / 2, FLD_V_Y + (FLD_V_H - font_big.h) / 2, &font_big, t, sel ? ACC : FG, sel ? ACC_BG : BG);
}
static void set_back_buttons(const char *title)
{
    gfx_text(52, CONT_Y + 6, &font_small, title, FG, BG);
    button(FB_BX, FB_SET_Y, FB_BW, FB_BH, &font_med, "Set", false);
    button(FB_BX, FB_BACK_Y, FB_BW, FB_BH, &font_med, "Back", false);
}
/* which arrow / value of a field column: +1 up, -1 down, 0 value, 2 none */
static int field_hit(int y)
{
    if (y >= FLD_UP_Y && y < FLD_UP_Y + FLD_AR_H) return 1;
    if (y >= FLD_DN_Y && y < FLD_DN_Y + FLD_AR_H) return -1;
    if (y >= FLD_V_Y && y < FLD_V_Y + FLD_V_H) return 0;
    return 2;
}

static void draw_clock_field(int f)
{
    char t[12]; snprintf(t, sizeof t, "%02d", s_clock[f]);
    field_box(CLK_X(f), CLK_W, f == s_clock_f, t);
}
static void draw_clock(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    set_back_buttons("Set clock (UTC)");
    for (int f = 0; f < 3; ++f) draw_clock_field(f);
    for (int f = 0; f < 2; ++f) {                        /* the colons */
        int cx = CLK_X(f) + CLK_W + 8;
        gfx_fill(cx - 2, FLD_V_Y + 18, 5, 5, FG); gfx_fill(cx - 2, FLD_V_Y + 34, 5, 5, FG);
    }
}
static void clock_step(int f, int d) { s_clock[f] = ((s_clock[f] + d) % CLK_MAX[f] + CLK_MAX[f]) % CLK_MAX[f]; }
static ui_action_t tap_clock(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (x >= FB_BX && x < FB_BX + FB_BW) {
        if (y >= FB_SET_Y && y < FB_SET_Y + FB_BH) {
            a.kind = UIA_SET_CLOCK; a.arg = s_clock[0] * 3600 + s_clock[1] * 60 + s_clock[2];
        } else if (!(y >= FB_BACK_Y && y < FB_BACK_Y + FB_BH)) return a;
        s_haptic = true;
        s_view = V_SETUP; s_sel = -1; s_content_dirty = true;
        return a;
    }
    for (int f = 0; f < 3; ++f) {
        if (x < CLK_X(f) || x >= CLK_X(f) + CLK_W) continue;
        int d = field_hit(y);
        if (d == 2) return a;
        s_haptic = true;
        int old = s_clock_f; s_clock_f = f;
        if (d) clock_step(f, d);
        if (old != f) draw_clock_field(old);
        draw_clock_field(f);
        return a;
    }
    return a;
}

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
    int y = FLD_DN_Y + FLD_AR_H + 8;
    gfx_fill(CX, y, FB_BX - 4 - CX, font_tiny.h, BG);
    gfx_text(GRD_X(0), y, &font_tiny, t, FG, BG);
}
static void draw_grid_field(int f)
{
    char t[2] = { (char)(GRD_C0[f] + s_grid[f]), 0 };
    field_box(GRD_X(f), GRD_W, f == s_grid_f, t);
}
static void draw_grid(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    set_back_buttons("My locator (Maidenhead)");
    for (int f = 0; f < 6; ++f) draw_grid_field(f);
    draw_grid_centre();
}
static void grid_step(int f, int d) { s_grid[f] = ((s_grid[f] + d) % GRD_N[f] + GRD_N[f]) % GRD_N[f]; }
static ui_action_t tap_grid(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (x >= FB_BX && x < FB_BX + FB_BW) {
        if (y >= FB_SET_Y && y < FB_SET_Y + FB_BH) {
            char t[7]; grid_text(t);
            bool keep = strlen(S->qth) == 8;                       /* PF95hb12: keep its last pair */
            for (int i = 0; i < 6 && keep; ++i) keep = (S->qth[i] | 0x20) == (t[i] | 0x20);
            if (!keep) { memset(S->qth, 0, sizeof S->qth); memcpy(S->qth, t, 6); }
            a.kind = UIA_SET_GRID;
        } else if (!(y >= FB_BACK_Y && y < FB_BACK_Y + FB_BH)) return a;
        s_haptic = true;
        s_view = V_SETUP; s_sel = -1; s_content_dirty = true;
        return a;
    }
    for (int f = 0; f < 6; ++f) {
        if (x < GRD_X(f) || x >= GRD_X(f) + GRD_W) continue;
        int d = field_hit(y);
        if (d == 2) return a;
        s_haptic = true;
        int old = s_grid_f; s_grid_f = f;
        if (d) { grid_step(f, d); draw_grid_centre(); }
        if (old != f) draw_grid_field(old);
        draw_grid_field(f);
        return a;
    }
    return a;
}

/* ---------------------------------------------------------------- FILTER
 * The current mode's audio passband as a band on a frequency axis (low edge teal,
 * high edge amber), the two edges and the width, and presets. The tuning knob moves
 * the low edge and the volume knob the high edge (50 Hz a detent, 500 in WFM); a tap
 * on the axis moves the nearer edge there. */
#define FG_X   52                                /* the passband picture */
#define FG_Y   (CONT_Y + 4)
#define FG_W   372
#define FG_H   92
#define FC_Y   (CONT_Y + 118)                    /* edge / width cards */
#define FC_W   120
#define FC_DX  126
#define FC_H   42
#define FP_Y   (CONT_Y + 186)                    /* presets */
#define FP_W   70
#define FP_DX  75
#define FP_H   36
#define NPRE   5
static int s_fb_shown[2] = { -1, -1 };          /* the edges on screen, to redraw on a change */

static int16_t *fb_edge(int f) { return f ? &S->bw_hi[S->mode] : &S->bw_lo[S->mode]; }
static int fl_span(void)                          /* the axis: 0 .. span Hz */
{
    if (S->mode == DM_WFM) return 16000;
    int hi = S->bw_hi[S->mode], s = 4000;
    while (s < hi * 5 / 4 && s < 8000) s += 1000;
    return s;
}
static bool fl_ssb(void) { return S->mode == DM_USB || S->mode == DM_LSB; }
static int preset_hi(int i)
{
    static const int SSB[NPRE] = { 1800, 2400, 2700, 3000, 4000 }, CWP[NPRE] = { 200, 300, 500, 800, 1200 },
                     AMH[NPRE] = { 3000, 4000, 5000, 6000, 8000 }, WFM[NPRE] = { 6000, 8000, 10000, 12000, 15000 };
    return fl_ssb() ? SSB[i] : S->mode == DM_CW ? CWP[i] : S->mode == DM_WFM ? WFM[i] : AMH[i];
}
static void preset_apply(int i, int *lo, int *hi)
{
    int w = preset_hi(i);
    *lo = S->bw_lo[S->mode]; *hi = S->bw_hi[S->mode];
    if (fl_ssb()) { *lo = 100; *hi = 100 + w; }
    else if (S->mode == DM_CW) { int c = (*lo + *hi) / 2; *lo = c - w / 2; *hi = c + w / 2; if (*lo < 0) { *hi -= *lo; *lo = 0; } }
    else *hi = w;
}
static void preset_label(int i, char *b, size_t n)
{
    int w = preset_hi(i);
    if (w % 1000 == 0) snprintf(b, n, "%dk", w / 1000);
    else if (w >= 1000) snprintf(b, n, "%d.%dk", w / 1000, w % 1000 / 100);
    else snprintf(b, n, "%d", w);
}
static int fl_x(int hz) { int s = fl_span(); if (hz > s) hz = s; return FG_X + 6 + (int)((long)hz * (FG_W - 12) / s); }

static void draw_filter_dyn(void)
{
    int lo = *fb_edge(0), hi = *fb_edge(1);
    s_fb_shown[0] = lo; s_fb_shown[1] = hi;
    /* the picture */
    gfx_fill(FG_X, FG_Y, FG_W, FG_H, PANEL);
    int s = fl_span(), xl = fl_x(lo), xh = fl_x(hi), base = FG_Y + FG_H - 1;
    for (int k = 1; k < 4; ++k) gfx_fill(FG_X + 6 + k * (FG_W - 12) / 4, FG_Y, 1, FG_H - 1, LINE2);
    gfx_fill(xl, FG_Y + 8, xh - xl + 1, FG_H - 9, RGB(20, 56, 58));
    gfx_fill(xl - 1, FG_Y, 2, FG_H, ACC); gfx_fill(xl - 6, FG_Y + FG_H / 2 - 10, 12, 20, ACC);
    gfx_fill(xh - 1, FG_Y, 2, FG_H, AMBER); gfx_fill(xh - 6, FG_Y + FG_H / 2 - 10, 12, 20, AMBER);
    gfx_fill(FG_X, base, FG_W, 1, LINE);
    gfx_fill(CX, FG_Y + FG_H, CW, font_tiny.h + 2, BG);
    for (int k = 0; k <= 4; ++k) {
        char t[12]; int hz = s * k / 4;
        if (hz % 1000 == 0) snprintf(t, sizeof t, "%dk", hz / 1000); else snprintf(t, sizeof t, "%d.%dk", hz / 1000, hz % 1000 / 100);
        int x = FG_X + 6 + k * (FG_W - 12) / 4 - tiny_w(t) / 2;
        if (x < FG_X) x = FG_X;
        if (x + tiny_w(t) > FG_X + FG_W) x = FG_X + FG_W - tiny_w(t);
        gfx_text(x, FG_Y + FG_H + 1, &font_tiny, t, FG, BG);
    }
    /* the cards */
    static const char *const L[3] = { "LOW EDGE", "HIGH EDGE", "WIDTH" };
    const gfx_color_t C[3] = { ACC, AMBER, FG };
    char v[3][16];
    snprintf(v[0], sizeof v[0], "%d Hz", lo); snprintf(v[1], sizeof v[1], "%d Hz", hi);
    int w = hi - lo;
    if (w >= 1000) snprintf(v[2], sizeof v[2], "%d.%d kHz", w / 1000, w % 1000 / 100); else snprintf(v[2], sizeof v[2], "%d Hz", w);
    for (int k = 0; k < 3; ++k) {
        int x = 52 + k * FC_DX;
        gfx_fill(x, FC_Y, FC_W, FC_H, SURF); gfx_rect(x, FC_Y, FC_W, FC_H, k < 2 ? C[k] : LINE);
        gfx_text(x + 6, FC_Y + 4, &font_tiny, L[k], FG, SURF);
        gfx_text(x + 6, FC_Y + 20, &font_small, v[k], C[k], SURF);
    }
    /* the presets */
    for (int i = 0; i < NPRE; ++i) {
        int plo, phi; preset_apply(i, &plo, &phi);
        char t[16]; preset_label(i, t, sizeof t);
        button(52 + i * FP_DX, FP_Y, FP_W, FP_H, &font_small, t, plo == lo && phi == hi);
    }
}
static void draw_filter(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    char m[24]; snprintf(m, sizeof m, "PRESETS (%s)", mode_text());
    gfx_text(52, FP_Y - 16, &font_tiny, m, FG, BG);
    draw_filter_dyn();
}
static void filter_changed(void)                 /* from the knobs: redraw if an edge moved */
{
    if (*fb_edge(0) != s_fb_shown[0] || *fb_edge(1) != s_fb_shown[1]) draw_filter_dyn();
}
static ui_action_t tap_filter(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (in(x, y, FG_X, FG_Y, FG_W, FG_H + font_tiny.h)) {         /* the axis: the nearer edge moves there */
        s_haptic = true;
        int s = fl_span(), hz = (int)((long)(x - FG_X - 6) * s / (FG_W - 12));
        hz = (hz + 25) / 50 * 50;
        if (hz < 0) hz = 0;
        int16_t *lo = fb_edge(0), *hi = fb_edge(1);
        if (abs(hz - *lo) <= abs(hz - *hi)) *lo = (int16_t)hz; else *hi = (int16_t)hz;
        settings_sanitize(S);
        filter_changed();
        return a;
    }
    for (int i = 0; i < NPRE; ++i) {
        if (!in(x, y, 52 + i * FP_DX, FP_Y, FP_W, FP_H)) continue;
        s_haptic = true;
        int lo, hi; preset_apply(i, &lo, &hi);
        S->bw_lo[S->mode] = (int16_t)lo; S->bw_hi[S->mode] = (int16_t)hi;
        settings_sanitize(S);
        draw_filter_dyn();
        return a;
    }
    return a;
}

/* ---------------------------------------------------------------- HW STATUS */
static const ui_hw_t *s_hw;
static bool s_hw_dirty;
void ui_hw_attach(const ui_hw_t *hw) { s_hw = hw; }
bool ui_hw_shown(void) { return s_view == V_HW; }
void ui_hw_updated(void) { s_hw_dirty = true; }
#define HW_Y0  (CONT_Y + 28)
#define HW_DY  24
static void draw_hw_lines(void)
{
    s_hw_dirty = false;
    if (!s_hw) return;
    for (int c = 0; c < 2; ++c)
        for (int r = 0; r < UI_HW_ROWS; ++r) {
            const char *t = s_hw->line[c][r];
            int x = c ? 240 : 52, y = HW_Y0 + r * HW_DY, n = (int)strnlen(t, UI_HW_CHARS);
            char lab[10]; int nl = n < 9 ? n : 9;
            memcpy(lab, t, (size_t)nl); lab[nl] = 0;
            gfx_text_field(x, y, &font_tiny, lab, 9, FG, BG);
            gfx_text_field(x + 9 * font_tiny.w, y, &font_tiny, n > 9 ? t + 9 : "", UI_HW_CHARS - 9, FG, BG);
        }
}
static void draw_hw(void)
{
    gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
    gfx_text(52, CONT_Y + 6, &font_small, "HW status", FG, BG);
    gfx_text(CX1 - 4 - tiny_w("tap: back"), CONT_Y + 8, &font_tiny, "tap: back", FG, BG);
    gfx_fill(234, HW_Y0, 1, UI_HW_ROWS * HW_DY - 8, LINE2);
    draw_hw_lines();
}

/* ---------------------------------------------------------------- SSTV picture
 * The application owns the picture (RGB565, UI_SSTV_W x UI_SSTV_H, heap) and
 * tells the UI which rows changed. Main view: the picture scaled 5/8 (200 x 160)
 * left of a text panel; tap it for the full-size picture (V_SSTV), tap again to
 * return. */
#define SSTV_TW   200
#define SSTV_TX   CX
#define SSTV_PX   (CX + SSTV_TW + 6)              /* text panel */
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
        gfx_text_field(SSTV_PX, y0 + 2 + i * 17, &font_tiny, s_sstv_txt[i], (CX1 - SSTV_PX) / font_tiny.w,
                       i == 0 ? ACC : FG, BG);
}

static void draw_sstv_main(bool all)
{
    int y0 = CONT_Y + INFO_H;
    if (all) { s_img_r0 = 0; s_img_r1 = UI_SSTV_H; }
    if (s_img_r0 < s_img_r1) {
        draw_img_rows(SSTV_TX, y0, 8, 5, s_img_r0, s_img_r1);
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
        gfx_text(SSTV_FX, 6, &font_small, s_sstv_txt[0], ACC, BG);
        gfx_text(480 - SSTV_FX - gfx_text_width(&font_small, "tap: back"), 6, &font_small, "tap: back", FG, BG);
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
    if (sc > 6) sc = 6;
    *x0 = CX + 4 + 4 * sc;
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
    int px = x0 + (s_qr_n + 4) * sc + 8, w = (CX1 - px) / font_tiny.w, y = CONT_Y + INFO_H + 4, row = 0;
    const int rows = 11;                                /* 3 lines, wrapped, + the URI */
    const int first = s_ndec > DEC_LINES ? s_ndec - DEC_LINES : 0;   /* the last three lines */
    for (int i = 0; i < DEC_LINES && row < rows - 1; ++i) {
        const char *l = first + i < s_ndec ? s_dec[first + i] : "";
        int len = (int)strlen(l);
        for (int k = 0; (k == 0 || k < len) && row < rows - 1; ++row) {
            int take = len - k;
            if (take > w) {                                 /* wrap at the last space that fits */
                take = w;
                for (int j = w; j > w / 2; --j) if (l[k + j] == ' ') { take = j; break; }
            }
            char part[64];
            snprintf(part, sizeof part, "%.*s", take < 63 ? take : 63, l + k);
            gfx_text_field(px, y + row * 18, &font_tiny, part, w, i == 0 ? ACC : FG, BG);
            k += take;
            while (k < len && l[k] == ' ') ++k;
        }
    }
    for (; row < rows - 1; ++row) gfx_text_field(px, y + row * 18, &font_tiny, "", w, FG, BG);
    gfx_text_field(px, y + row * 18 + 6, &font_tiny, s_geo_txt, w, ACC, BG);
}

/* ---------------------------------------------------------------- spot map
 * WSPR, FT8 and FT4 start on the audio scope (the application shows the audio there);
 * the info strip names the two other views, "MAP / AZIMUTH", and a tap on one shows it
 * in the place of the scope, waterfall and decode lines (ui/wspr_map.c): MAP a world
 * map (a tap zooms in and out), AZIMUTH an azimuthal map around the home locator (a
 * tap selects a spot). A long press on the scope shows MAP, on a map the scope. A new
 * decoder starts on the scope with no spots. */
static bool s_map_on, s_map_dirty;
enum { MV_SCOPE, MV_MAP, MV_AZ, MV_N };
static int  s_map_view;                          /* MV_*: what WSPR / FT8 / FT4 show */
static const char *const MV_NAME[MV_N] = { "SCOPE", "MAP", "AZIMUTH" };
static void set_map_view(int m) { s_map_view = m; wm_set_azimuth(m == MV_AZ); }
static int  s_mv_x[MV_N], s_mv_w[MV_N];          /* the info strip's switches, w 0 = not shown */
static uint8_t s_map_dec;
static bool map_decoder(void) { return S->decoder == DEC_WSPR || S->decoder == DEC_FT8 || S->decoder == DEC_FT4; }
static void map_sync(void)
{
    if (map_decoder() && !wm_is_open()) wm_open();       /* the spot store: a heap block while a spot decoder runs */
    if (S->decoder == s_map_dec) return;
    s_map_dec = S->decoder; set_map_view(MV_SCOPE);
    wm_clear(); wm_world();
}
static bool map_layout(void) { map_sync(); return map_decoder() && s_map_view != MV_SCOPE; }
#define MAP_Y (CONT_Y + INFO_H)
#define MAP_H (CONT_H - INFO_H)
/* AZIMUTH: the map large (as in the mockup), with a title line above it in place of the
 * header and a panel at its right (draw_az_*) */
#define AZ_Y   34
#define AZ_X   (CX + 4)
#define AZ_S   WM_AZ_MAX                                /* 284 square: y 34 .. 317 */
#define AZP_X  (AZ_X + AZ_S + 6)
#define AZP_W  (CX1 - 4 - AZP_X)
static bool az_layout(void) { return s_view == V_MAIN && map_layout() && s_map_view == MV_AZ; }
static void draw_az_panel(bool all);

void ui_spot_store(bool on)
{
    if (on) wm_open(); else wm_close();
    s_map_dirty = true;
}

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
    if (all || s_map_dirty) {
        if (az_layout()) wm_draw(AZ_X, AZ_Y, AZ_S, AZ_S); else wm_draw(CX, MAP_Y, CW, MAP_H);
        s_map_dirty = false;
    }
}

/* ---------------------------------------------------------------- main view
 * Info strip (zoom and span, decoder, stereo / RDS, MAP), spectrum, frequency scale
 * with the amateur bands marked under it, waterfall, decoder lines. */

/* the decoder text enlarged (a tap on it): the waterfall on the top 20 %, no spectrum and no
 * scale, the text below; another tap puts the normal layout back */
static bool s_dec_big;
static bool dec_big(void) { return s_dec_big && S->decoder != DEC_OFF; }

/* *y_scale is -1 when there is no scale (decoder text enlarged) */
static int spec_heights(int *hs, int *hw, int *y_spec, int *y_scale, int *y_wf, int *y_dec)
{
    if (dec_big()) {
        *hs = 0; *hw = DEC_BIG_WF;
        *y_spec = *y_wf = CONT_Y + INFO_H;
        *y_scale = -1;
        *y_dec = *y_wf + *hw;
        return CONT_H - INFO_H - DEC_BIG_WF;
    }
    int dec = S->decoder != DEC_OFF ? DEC_LINES * DEC_LH : 0;
    int avail = CONT_H - INFO_H - SCALE_H - dec;
    *hs = avail * S->pan_percent / 100;
    *hw = avail - *hs;
    _Static_assert(CONT_H - INFO_H - SCALE_H - (CONT_H - INFO_H - SCALE_H) * 10 / 100 <= WF_ROWS,
                   "WF_ROWS holds the waterfall at the smallest Panorama share");
    if (*hw > WF_ROWS) { *hs += *hw - WF_ROWS; *hw = WF_ROWS; }
    *y_spec = CONT_Y + INFO_H;
    *y_scale = *y_spec + *hs;
    *y_wf = *y_scale + SCALE_H;
    *y_dec = *y_wf + *hw;
    return dec;
}

static void draw_scale(int y)
{
    gfx_fill(CX, y, CW, SCALE_H, BG);
    if (ST->hz_per_col <= 0) return;
    double span = ST->hz_per_col * (double)SPEC_W;
    double f0 = ST->centre_hz - (SPEC_W / 2) * (double)ST->hz_per_col;
    if (!ST->audio_scope)                                  /* amateur bands: a teal line under the scale */
        for (int x = 0; x < SPEC_W;) {
            bool hb = band_of((uint32_t)(f0 + x * (double)ST->hz_per_col)) != NULL;
            int x1 = x; while (x1 < SPEC_W && (band_of((uint32_t)(f0 + x1 * (double)ST->hz_per_col)) != NULL) == hb) x1 += 2;
            if (x1 > SPEC_W) x1 = SPEC_W;
            if (hb) gfx_fill(CX + x, y + SCALE_H - 3, x1 - x, 2, ACC);
            x = x1;
        }
    /* a label about every 95 px, at round frequencies */
    double stepf = span / 4.0;
    static const double nice[] = { 1e3, 2e3, 5e3, 1e4, 2e4, 25e3, 5e4, 1e5 };
    double st = nice[0];
    for (unsigned i = 0; i < sizeof nice / sizeof nice[0]; ++i) if (nice[i] <= stepf) st = nice[i];
    if (ST->audio_scope) st = 500.0;                      /* audio: Hz, a label every 500 */
    double first = ((long long)(f0 / st) + 1) * st;
    for (double f = first; f < f0 + span; f += st) {
        int x = CX + (int)((f - f0) / ST->hz_per_col);
        char b[16];
        if (ST->audio_scope) snprintf(b, sizeof b, "%.0f", f);
        else snprintf(b, sizeof b, "%.3f", f / 1e6);
        gfx_fill(x, y, 1, 3, DIM);
        int w = tiny_w(b);
        bool clash = false;                                   /* an RTTY guide letter has the place */
        for (int k = 0; k < 2; ++k) if (SP->guide_x[k] >= 0 && abs(CX + SP->guide_x[k] - x) < w / 2 + 6) clash = true;
        if (!clash && x - w / 2 >= CX && x + w / 2 < CX1) gfx_text(x - w / 2, y, &font_tiny, b, FG, BG);
    }
    /* RTTY tuning guides: M and S under the dashed lines, in their colours */
    for (int k = 0; k < 2; ++k) {
        const int g = SP->guide_x[k];
        if (g < 0) continue;
        const char *l = k ? "S" : "M";
        const gfx_color_t c = k ? SPEC_GUIDE_SPACE : SPEC_GUIDE_MARK;
        const int w = tiny_w(l), x = CX + g;
        gfx_fill(x, y, 1, 3, c);
        int tx = x - w / 2;
        if (tx < CX) tx = CX;
        if (tx + w >= CX1) tx = CX1 - w - 1;
        gfx_fill(tx - 1, y + 3, w + 2, SCALE_H - 3, BG);
        gfx_text(tx, y + 3, &font_tiny, l, c, BG);
    }
}

static void draw_decodes(int y)                          /* the newest lines, the oldest at the top */
{
    const int n = dec_big() ? DEC_BIG : DEC_LINES, first = s_ndec > n ? s_ndec - n : 0;
    for (int i = 0; i < n; ++i)
        gfx_text_field(CX + 3, y + i * DEC_LH, &font_tiny, first + i < s_ndec ? s_dec[first + i] : "", DEC_W, FG, BG);
}

/* the two other views, "MAP / AZIMUTH", each a switch, at the right; top at y */
static int view_switch_w(void)
{
    int w = 0;
    for (int m = 0; m < MV_N; ++m) if (m != s_map_view) w += tiny_w(MV_NAME[m]) + 8;
    return w + tiny_w(" / ");
}
static void draw_view_switch(int y)
{
    int w = view_switch_w();
    int bx = CX1 - 2 - w;
    for (int m = 0; m < MV_N; ++m) {
        s_mv_w[m] = 0;
        if (m == s_map_view) continue;
        if (bx > CX1 - 2 - w) { gfx_text(bx, y, &font_tiny, " / ", FG, BG); bx += tiny_w(" / "); }
        int tw = tiny_w(MV_NAME[m]) + 8;
        gfx_fill(bx, y, tw, INFO_H - 1, ACC_BG);
        gfx_text(bx + 4, y, &font_tiny, MV_NAME[m], ACC, ACC_BG);
        s_mv_x[m] = bx; s_mv_w[m] = tw;
        bx += tw;
    }
}
static bool mv_tap(int x)                                /* a tap on a view switch */
{
    for (int m = 0; m < MV_N; ++m)
        if (s_mv_w[m] && x >= s_mv_x[m] - 3 && x < s_mv_x[m] + s_mv_w[m] + 3) {
            set_map_view(m); s_content_dirty = true; s_haptic = true;
            return true;
        }
    return false;
}

/* AUDIO / RF: a switch at the right of the info strip (left of MAP / AZIMUTH) to the other
 * scope; it names the one a tap shows. Only where the scope is on screen. */
static int s_sc_x, s_sc_w;
static const char *scope_sw_name(void) { return ST->audio_scope ? "RF" : "AUDIO"; }
static bool scope_sw_shown(void)
{
    return s_view == V_MAIN && !map_layout() && !sstv_layout() && !geo_layout() && !az_layout();
}
static void draw_scope_switch(int y)
{
    const char *t = scope_sw_name();
    int tw = tiny_w(t) + 8, right = map_decoder() ? CX1 - 2 - view_switch_w() - 8 : CX1 - 2;
    s_sc_x = right - tw; s_sc_w = tw;
    gfx_fill(s_sc_x, y, tw, INFO_H - 1, ACC_BG);
    gfx_text(s_sc_x + 4, y, &font_tiny, t, ACC, ACC_BG);
}
static bool scope_sw_tap(int x)
{
    if (!s_sc_w || !scope_sw_shown() || x < s_sc_x - 3 || x >= s_sc_x + s_sc_w + 3) return false;
    S->scope_flip ^= 1; s_content_dirty = true; s_haptic = true;
    return true;
}

static void draw_info(void)
{
    char b[96];
    char dec[40] = "";
    if (S->decoder != DEC_OFF) snprintf(dec, sizeof dec, "%s%s%s%s", dec_name(), ST->dec_info[0] ? " " : "", ST->dec_info,
                                        ST->decoder_busy ? " *" : "");
    float span = ST->hz_per_col * SPEC_W;
    char z[24];
    if (ST->audio_scope) snprintf(z, sizeof z, "audio %.1f kHz", span / 1000.0f);
    else snprintf(z, sizeof z, "x%d %.0f kHz", S->zoom, span / 1000.0f);
    bool md = map_decoder();
    bool ss = scope_sw_shown();
    snprintf(b, sizeof b, "%s|%s|%d|%.8s|%d%d%d", z, dec, S->mode == DM_WFM && ST->stereo, S->mode == DM_WFM ? ST->rds_ps : "", md, s_map_view, ss);
    if (!changed(E_INFO, b)) return;
    gfx_fill(CX, CONT_Y, CW, INFO_H, BG);
    gfx_text(CX + 4, CONT_Y + 1, &font_tiny, z, FG, BG);
    int x = CX + 4 + tiny_w(z) + 10;
    if (dec[0]) { gfx_text(x, CONT_Y + 1, &font_tiny, dec, ST->decoder_busy ? FG : ACC, BG); x += tiny_w(dec) + 10; }
    if (S->mode == DM_WFM && ST->stereo) { gfx_text(x, CONT_Y + 1, &font_tiny, "STEREO", ACC, BG); x += tiny_w("STEREO") + 10; }
    if (S->mode == DM_WFM && ST->rds_ps[0]) gfx_text(x, CONT_Y + 1, &font_tiny, ST->rds_ps, AMBER, BG);
    if (md) draw_view_switch(CONT_Y + 1);                /* the map / scope switch */
    s_sc_w = 0;
    if (ss) draw_scope_switch(CONT_Y + 1);
}

static void draw_main_content(bool all)
{
    bool gl = geo_layout();
    if (gl != s_geo_on) { s_geo_on = gl; all = true; }   /* QR <-> panorama: redraw the area */
    bool ml = map_layout();
    if (ml != s_map_on) { s_map_on = ml; all = true; }   /* spot map <-> panorama */
    if (az_layout()) {                                  /* AZIMUTH: the map and its panel, no info strip */
        if (all) gfx_fill(CX, AZ_Y - 1, CW, 320 - AZ_Y + 1, BG);
        draw_map(all);
        draw_az_panel(all);
        s_spec_dirty = false; s_dec_dirty = false;
        return;
    }
    int hs, hw, ys, ysc, yw, yd;
    int dec = spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd);
    if (all) {
        gfx_fill(CX, CONT_Y, CW, CONT_H, BG);
        s_cache[E_INFO][0] = 0;
        if (ysc >= 0) draw_scale(ysc);
        s_dec_dirty = true;
        s_spec_dirty = true;
    }
    /* the scale follows tuning and zoom (centre and Hz per column), not only full redraws */
    static uint32_t sc_centre; static float sc_hpc;
    static bool sc_audio; static int sc_g0 = -1, sc_g1 = -1;
    if (!all && ysc >= 0 && (ST->centre_hz != sc_centre || ST->hz_per_col != sc_hpc || ST->audio_scope != sc_audio ||
                             SP->guide_x[0] != sc_g0 || SP->guide_x[1] != sc_g1) && !sstv_layout() && !gl && !ml) draw_scale(ysc);
    sc_centre = ST->centre_hz; sc_hpc = ST->hz_per_col; sc_audio = ST->audio_scope; sc_g0 = SP->guide_x[0]; sc_g1 = SP->guide_x[1];
    draw_info();
    if (ml) {                                         /* the spot map instead of panorama + lines */
        draw_map(all);
        s_spec_dirty = false; s_dec_dirty = false;
        return;
    }
    if (sstv_layout()) {                              /* SSTV: picture + text instead of the panorama */
        if (all) gfx_fill(CX, CONT_Y + INFO_H, CW, CONT_H - INFO_H, BG);
        draw_sstv_main(all);
        s_spec_dirty = false; s_dec_dirty = false;
        return;
    }
    if (gl) {                                         /* balloon with a fix: QR code + text */
        if (all) gfx_fill(CX, CONT_Y + INFO_H, CW, CONT_H - INFO_H, BG);
        if (all || s_geo_dirty) { draw_geo_qr(all); s_geo_dirty = false; s_dec_dirty = true; }
        if (s_dec_dirty) { draw_geo_panel(); s_dec_dirty = false; }
        s_spec_dirty = false;
        return;
    }
    if (s_spec_dirty) { spec_draw_at(SP, CX, ys, hs, yw, hw); s_spec_dirty = false; }
    if (dec && s_dec_dirty) { draw_decodes(yd); s_dec_dirty = false; }
}

/* ---------------------------------------------------------------- header
 * Frequency (MHz.kHz large, Hz smaller, the tuning step's digit underlined; tap =
 * keypad), S-meter (tap = MENU > Radio), and chips under the frequency: mode, filter,
 * AGC, then only what is on (NB SQL NOTCH PRE HI-Z ATT; NR is on the rail). A tap on a chip: mode ->
 * MODE, filter -> FILTER, AGC -> next AGC mode, the others switch it off. */
static void freq_text(uint32_t f, char *big, char *sml)   /* 16 bytes each */
{
    if (f >= 1000000000u) {
        snprintf(big, 16, "%u.%03u", (unsigned)(f / 1000000u), (unsigned)(f / 1000u % 1000u));
        snprintf(sml, 16, ".%02u", (unsigned)(f / 10u % 100u));
    } else {
        snprintf(big, 16, "%u.%03u", (unsigned)(f / 1000000u), (unsigned)(f / 1000u % 1000u));
        snprintf(sml, 16, ".%03u", (unsigned)(f % 1000u));
    }
}
/* the digit of place value p (Hz): its x and width, false if none */
static bool freq_digit_pos(uint32_t p, int *x, int *w)
{
    char big[16], sml[16]; freq_text(S->freq_hz, big, sml);
    uint32_t v = S->freq_hz >= 1000000000u ? 10u : 1u;
    int nb = (int)strlen(big), ns = (int)strlen(sml), sx = FQ_X + nb * font_big.w;
    for (int i = ns - 1; i >= 0; --i) {
        if (sml[i] == '.') continue;
        if (v == p) { *x = sx + i * font_med.w; *w = font_med.w; return true; }
        v *= 10u;
    }
    for (int i = nb - 1; i >= 0; --i) {
        if (big[i] == '.') continue;
        if (v == p) { *x = FQ_X + i * font_big.w; *w = font_big.w; return true; }
        v *= 10u;
    }
    return false;
}
static uint32_t step_place(void)
{
    uint32_t st = ui_steps[S->step_i], p = 1u;       /* the digit it moves most: 5k, 9k -> 1k; 12.5k, 25k -> 10k */
    while (p * 10u <= st) p *= 10u;
    return p;
}

static void draw_freq(void)
{
    char big[16], sml[16], b[48];
    freq_text(S->freq_hz, big, sml);
    snprintf(b, sizeof b, "%s%s|%d", big, sml, S->step_i);
    if (!changed(E_FREQ, b)) return;
    gfx_fill(CX, 0, SM_X - 4 - CX, CHIP_Y - 1, BG);
    gfx_text(FQ_X, FQ_Y, &font_big, big, FREQ_C, BG);
    gfx_text(FQ_X + (int)strlen(big) * font_big.w, FQ_SY, &font_med, sml, FG, BG);
    int ux, uw;
    if (freq_digit_pos(step_place(), &ux, &uw)) gfx_fill(ux + 1, FQ_UL, uw - 2, 2, ACC);
}

/* NR has no chip: the rail's NR box shows and steps it */
enum { CH_MODE, CH_FLT, CH_AGC, CH_NB, CH_SQL, CH_NOTCH, CH_PRE, CH_ANT, CH_ATT, CH_N };
static int s_chip_x[CH_N], s_chip_w[CH_N];        /* hit boxes, w 0 = not shown */

static void draw_chips(void)
{
    static const char *const AGCS[] = { "AGC OFF", "AGC F", "AGC M", "AGC S", "AGC L" };
    char t[CH_N][16];
    bool show[CH_N];
    snprintf(t[CH_MODE], 16, "%s", mode_text());
    snprintf(t[CH_FLT], 16, "%d-%d", S->bw_lo[S->mode], S->bw_hi[S->mode]);
    snprintf(t[CH_AGC], 16, "%s", AGCS[S->agc_mode < AGC_COUNT ? S->agc_mode : 0]);
    snprintf(t[CH_NB], 16, "NB"); snprintf(t[CH_SQL], 16, "SQL");
    snprintf(t[CH_NOTCH], 16, "NOTCH"); snprintf(t[CH_PRE], 16, "PRE"); snprintf(t[CH_ANT], 16, "HI-Z");
    snprintf(t[CH_ATT], 16, "ATT %d", S->att_db);
    show[CH_MODE] = show[CH_FLT] = show[CH_AGC] = true;
    show[CH_NB] = S->nb_on; show[CH_SQL] = S->sql_on; show[CH_NOTCH] = S->notch_on;
    show[CH_PRE] = S->preamp; show[CH_ANT] = S->ant_hiz; show[CH_ATT] = S->att_db > 0;
    char key[96]; int k = 0;
    for (int i = 0; i < CH_N; ++i) if (show[i]) k += snprintf(key + k, sizeof key - (size_t)k, "%s,", t[i]);
    k += snprintf(key + k, sizeof key - (size_t)k, "%d", S->sql_on && !ST->squelch_open);
    if (!changed(E_CHIPS, key)) return;
    gfx_fill(CX, CHIP_Y - 1, SM_X + SM_W - 76 - CX, CHIP_H + 2, BG);
    int x = FQ_X;
    for (int i = 0; i < CH_N; ++i) {
        s_chip_w[i] = 0;
        if (!show[i]) continue;
        int w = tiny_w(t[i]) + 8;
        if (x + w > SM_X + SM_W - 76) continue;        /* no room (the SNR is at the right): not shown */
        gfx_color_t fg = FG, bg = BG, br = LINE;
        if (i == CH_MODE) { fg = ACC_DK; bg = ACC; br = ACC; }
        else if (i >= CH_NB) { fg = ACC; br = ACC; }
        if (i == CH_SQL && !ST->squelch_open) { fg = AMBER; br = AMBER; }   /* squelch closed */
        gfx_fill(x, CHIP_Y, w, CHIP_H, bg); gfx_rect(x, CHIP_Y, w, CHIP_H, br);
        gfx_text(x + 4, CHIP_Y + 1, &font_tiny, t[i], fg, bg);
        s_chip_x[i] = x; s_chip_w[i] = w;
        x += w + 4;
    }
}

static float sm_frac(float dbm)                  /* S-meter scale: S0 = -127 dBm .. S9+60 = -13 dBm */
{
    float v = (dbm + 127.0f) / (127.0f - 13.0f);
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* S-meter: the S reading (over S9 in amber) and dBm on top, a bar of segments (teal
 * to S9, amber above), the scale under it; the SNR at the right of the chip row. */
static void draw_smeter(void)
{
    char b[48];
    if (s_full) {
        gfx_fill(SM_X - 2, 0, CX1 - SM_X + 2, CHIP_Y - 1, BG);
        static const struct { const char *t; float dbm; } L[] = {
            { "1", -121 }, { "3", -109 }, { "5", -97 }, { "7", -85 }, { "9", -73 }, { "+20", -53 }, { "40", -33 }, { "60", -13 } };
        for (unsigned i = 0; i < sizeof L / sizeof L[0]; ++i) {
            int x = SM_X + (int)(sm_frac(L[i].dbm) * SM_W) - tiny_w(L[i].t) / 2;
            if (x + tiny_w(L[i].t) > SM_X + SM_W) x = SM_X + SM_W - tiny_w(L[i].t);
            gfx_text(x, 30, &font_tiny, L[i].t, L[i].dbm > -73 ? AMBER : FG, BG);
        }
    }
    float dbm = ST->smeter_dbm;
    char s[16], over[16] = "";
    if (dbm >= -73.0f) { snprintf(s, sizeof s, "S9"); int o = (int)(dbm + 73.0f + 0.5f); if (o > 0) snprintf(over, sizeof over, "+%d", o); }
    else { int su = (int)((dbm + 127.0f) / 6.0f); snprintf(s, sizeof s, "S%d", su < 0 ? 0 : su); }
    char db[16]; snprintf(db, sizeof db, "%d dBm", (int)(dbm < 0 ? dbm - 0.5f : dbm + 0.5f));
    snprintf(b, sizeof b, "%s%s|%s", s, over, db);
    if (changed(E_SLAB, b)) {
        gfx_fill(SM_X - 2, 2, CX1 - SM_X + 2, font_small.h, BG);
        gfx_text(SM_X, 2, &font_small, s, FG, BG);
        if (over[0]) gfx_text(SM_X + small_w(s), 2, &font_small, over, AMBER, BG);
        gfx_text(SM_X + SM_W - small_w(db), 2, &font_small, db, FG, BG);
    }
    int lit = (int)(sm_frac(dbm) * SM_SEGS + 0.5f), s9 = (int)(sm_frac(-73) * SM_SEGS + 0.5f);
    snprintf(b, sizeof b, "%d", lit);
    if (changed(E_SMETER, b)) {
        int sw = SM_W / SM_SEGS;
        for (int i = 0; i < SM_SEGS; ++i)
            gfx_fill(SM_X + i * sw, 22, sw - 1, 6, i < lit ? (i < s9 ? ACC : AMBER) : LINE);
    }
    /* "SNR" and "dB" at fixed places, the number right-aligned between them (room for "-99") */
    snprintf(b, sizeof b, "%d", (int)(ST->snr_db + 0.5f));
    if (changed(E_SNR, b)) {
        const int x1 = SM_X + SM_W, xdb = x1 - tiny_w("dB"), xs = x1 - 72;
        gfx_fill(xs, CHIP_Y, x1 - xs + 2, CHIP_H, BG);
        gfx_text(xs, CHIP_Y + 1, &font_tiny, "SNR", FG, BG);
        gfx_text(xdb - tiny_w(" ") - tiny_w(b), CHIP_Y + 1, &font_tiny, b, FG, BG);
        gfx_text(xdb, CHIP_Y + 1, &font_tiny, "dB", FG, BG);
    }
}

/* ---------------------------------------------------------------- navigation rail */
static const char *const NAV_T[6] = { "BAND", "MODE", "FILTER", "DSP", "DECODE", "MENU" };
static const char *const ICONS[6][16] = {
    { "................", "...##########...", "..#..........#..", ".#...######...#.", "....#......#....", "......####......",
      ".......##.......", ".......##.......", "......#..#......", "......#..#......", ".....#....#.....", ".....#....#.....",
      "....#......#....", "....#......#....", "...#........#...", "................" },
    { "................", "................", "................", "..##........##..", ".#..#......#..#.", "#....#....#....#",
      "#....#....#....#", ".....#....#.....", "......#..#......", "......#..#......", ".......##.......", "................",
      "................", "................", "................", "................" },
    { "................", ".##############.", "..#..........#..", "...#........#...", "....#......#....", ".....#....#.....",
      "......#..#......", "......#..#......", "......#..#......", "......#..#......", "......#..#......", "......####......",
      "................", "................", "................", "................" },
    { "................", "...#....#....#..", "...#....#....#..", "...#...###...#..", "...#...###...#..", "...#...###...#..",
      "...#....#...###.", "...#....#...###.", "..###...#...###.", "..###...#....#..", "..###...#....#..", "...#....#....#..",
      "...#....#....#..", "...#....#....#..", "................", "................" },
    { "................", "................", ".##############.", ".##############.", "................", "................",
      ".##########.....", ".##########.....", "................", "................", ".############...", ".############...",
      "................", "................", "................", "................" },
    { "................", ".......##.......", "...#..####..#...", "..###.####.###..", "...##########...", "....###..###....",
      ".####......####.", ".###........###.", ".###........###.", ".####......####.", "....###..###....", "...##########...",
      "..###.####.###..", "...#..####..#...", ".......##.......", "................" },
};
static int nav_y(int i) { return i * 320 / 6; }
static int nav_active(void)
{
    switch (s_view) {
    case V_BAND: return 0;
    case V_MODE: return 1;
    case V_FILTER: return 2;
    case V_DSP: return 3;
    case V_DECODER: case V_SONDE: return 4;
    case V_SETUP: case V_CLOCK: case V_GRID: case V_HW: return 5;
    default: return -1;
    }
}
static void draw_nav(void)
{
    char b[8]; snprintf(b, sizeof b, "%d", nav_active());
    if (!changed(E_NAV, b)) return;
    int act = nav_active();
    for (int i = 0; i < 6; ++i) {
        int y = nav_y(i), h = nav_y(i + 1) - y;
        bool on = i == act;
        gfx_color_t bg = on ? ACC_BG : SURF, fg = on ? ACC : FG;
        gfx_fill(0, y, NAV_W - 1, h, bg);
        icon((NAV_W - 1 - 16) / 2, y + 10, ICONS[i], fg);
        gfx_text((NAV_W - 1 - tiny_w(NAV_T[i])) / 2, y + 31, &font_tiny, NAV_T[i], fg, bg);
    }
    gfx_fill(NAV_W - 1, 0, 1, 320, LINE2);
}

/* ---------------------------------------------------------------- knob rail
 * Beside the two knobs: what each does now and what its push does. Above them the
 * UTC clock and the battery (tap: its voltage for 2 s); below, the audio output (tap
 * cycles) and the settings-saved dot. */
#define KB_X   (RAIL_X + 4)
#define KB_W   44
#define KB1_Y  70
#define KB2_Y  176
#define KB_H   44
bool ui_batt_volts_shown(void)
{
    if (s_batt_until && (int32_t)(s_batt_until - ST->now_ms) <= 0) s_batt_until = 0;
    return s_batt_until != 0;
}

static void knob_jobs(char *l1, char *v1, char *p1, char *l2, char *v2, char *p2)   /* 16 bytes each */
{
    uint32_t st = ui_steps[S->step_i];
    snprintf(l1, 16, "TUNE");
    if (st >= 1000 && st % 1000) snprintf(v1, 16, "%lu.%luk", (unsigned long)(st / 1000), (unsigned long)(st % 1000 / 100));
    else if (st >= 1000) snprintf(v1, 16, "%luk", (unsigned long)(st / 1000)); else snprintf(v1, 16, "%lu Hz", (unsigned long)st);
    snprintf(p1, 16, "step"); snprintf(l2, 16, "VOL"); snprintf(v2, 16, "%d", S->volume); snprintf(p2, 16, "output");
    int wstep = S->mode == DM_WFM ? 500 : 50;
    switch (s_view) {
    case V_FILTER:
        snprintf(l1, 16, "LOW"); snprintf(v1, 16, "+-%d", 50); snprintf(p1, 16, "done");
        snprintf(l2, 16, "HIGH"); snprintf(v2, 16, "+-%d", wstep); snprintf(p2, 16, "done");
        break;
    case V_SETUP: case V_DSP:
        snprintf(l1, 16, "SELECT"); snprintf(v1, 16, "row"); snprintf(p1, 16, "back");
        snprintf(l2, 16, s_sel >= 0 ? "ADJUST" : "VOL"); if (s_sel >= 0) snprintf(v2, 16, "value");
        snprintf(p2, 16, "back");
        if (!cur_cat()->n) { snprintf(l1, 16, "SCROLL"); snprintf(v1, 16, "text"); snprintf(l2, 16, "VOL"); snprintf(v2, 16, "%d", S->volume); }   /* Credits */
        break;
    case V_BAND:
        snprintf(l1, 16, "PAGE"); snprintf(v1, 16, "tab"); snprintf(p1, 16, "back"); snprintf(p2, 16, "back");
        break;
    case V_DECODER: case V_SONDE:
        snprintf(l2, 16, "SELECT"); snprintf(v2, 16, "decoder"); snprintf(p1, 16, "back"); snprintf(p2, 16, "back");
        break;
    case V_CLOCK: case V_GRID:
        snprintf(l1, 16, "FIELD"); snprintf(v1, 16, "<- ->"); snprintf(p1, 16, "back");
        snprintf(l2, 16, "VALUE"); snprintf(v2, 16, "+ -"); snprintf(p2, 16, "back");
        break;
    case V_MODE: case V_KEYPAD: case V_HW:
        snprintf(p1, 16, "back"); snprintf(p2, 16, "back");
        break;
    default: break;
    }
}

static void knob_box(int e, int y, const char *l, const char *v, const char *p, bool acc)
{
    char key[64]; snprintf(key, sizeof key, "%s|%s|%s", l, v, p);
    if (!changed(e, key)) return;
    gfx_color_t bg = acc ? ACC_BG : RAISE, vc = acc ? ACC : FG;
    gfx_fill(RAIL_X + 1, y - 2, RAIL_W - 1, KB_H + 22, SURF);
    gfx_fill(KB_X, y, KB_W, KB_H, bg);
    gfx_text(KB_X + (KB_W - tiny_w(l)) / 2, y + 5, &font_tiny, l, FG, bg);
    const gfx_font_t *f = small_w(v) <= KB_W - 2 ? &font_small : &font_tiny;
    gfx_text(KB_X + (KB_W - gfx_text_width(f, v)) / 2, y + 22, f, v, vc, bg);
    int pw = tiny_w(p) + 6, px = RAIL_X + 1 + (RAIL_W - 1 - pw) / 2;
    gfx_fill(px, y + KB_H + 8, 3, 3, DIM);                       /* a push: dot, then what it does */
    gfx_text(px + 6, y + KB_H + 3, &font_tiny, p, FG, SURF);
}

static void draw_rail(void)
{
    char b[32];
    if (s_full) { gfx_fill(RAIL_X, 0, 1, 320, LINE2); gfx_fill(RAIL_X + 1, 0, RAIL_W - 1, 320, SURF); }
    int64_t t = ST->utc_ms / 1000;
    snprintf(b, sizeof b, "%02d:%02d", (int)((t / 3600) % 24), (int)((t / 60) % 60));
    if (changed(E_CLOCK, b)) {
        gfx_fill(RAIL_X + 1, 2, RAIL_W - 1, 34, SURF);
        gfx_text(RAIL_X + 1 + (RAIL_W - 1 - small_w(b)) / 2, 4, &font_small, b, FG, SURF);
        gfx_text(RAIL_X + 1 + (RAIL_W - 1 - tiny_w("UTC")) / 2, 21, &font_tiny, "UTC", FG, SURF);
    }
    bool volts = ui_batt_volts_shown();
    unsigned long cv = (ST->batt_mv + 5u) / 10u;
    if (volts) { if (ST->batt_mv) snprintf(b, sizeof b, "%lu.%02luV", cv / 100u, cv % 100u); else snprintf(b, sizeof b, "-.--V"); }
    else if (ST->batt_pct >= 0) snprintf(b, sizeof b, "%d%%", ST->batt_pct > 100 ? 100 : ST->batt_pct);
    else snprintf(b, sizeof b, "--");
    char key[40]; snprintf(key, sizeof key, "%s%d%d", b, ST->charging, volts);
    if (changed(E_BAT, key)) {
        gfx_fill(RAIL_X + 1, 40, RAIL_W - 1, 16, SURF);
        int p = ST->batt_pct < 0 ? 0 : ST->batt_pct > 100 ? 100 : ST->batt_pct;
        gfx_color_t c = ST->charging ? ACC : p > 15 ? FG : AMBER;
        if (volts) gfx_text(RAIL_X + 1 + (RAIL_W - 1 - tiny_w(b)) / 2, 41, &font_tiny, b, FG, SURF);
        else {
            int x = RAIL_X + 4;
            gfx_rect(x, 43, 14, 9, DIM); gfx_fill(x + 14, 45, 2, 5, DIM);
            gfx_fill(x + 2, 45, 10 * p / 100, 5, c);
            gfx_text(x + 19, 41, &font_tiny, b, FG, SURF);
        }
    }
    char l1[16], v1[16], p1[16], l2[16], v2[16], p2[16];
    knob_jobs(l1, v1, p1, l2, v2, p2);
    knob_box(E_KNOB1, KB1_Y, l1, v1, p1, true);
    knob_box(E_KNOB2, KB2_Y, l2, v2, p2, s_view == V_FILTER || (list_view() && s_sel >= 0));
    /* the noise-reduction box: NR OFF / NR (spectral) / NR N (neural); a tap steps it */
    const char *o = !S->nr_on ? "NR OFF" : S->nr_type == NR_TYPE_NEURAL ? "NR N" : "NR";
    if (changed(E_OUT, o)) {
        gfx_fill(RAIL_X + 1, 270, RAIL_W - 1, 20, SURF);
        gfx_rect(KB_X, 272, KB_W, 16, S->nr_on ? ACC : LINE);
        gfx_text(KB_X + (KB_W - tiny_w(o)) / 2, 273, &font_tiny, o, S->nr_on ? ACC : DIM, SURF);
    }
    bool flash = (int32_t)(ST->saved_flash_ms - ST->now_ms) > 0;
    snprintf(b, sizeof b, "%d%d", ST->dirty_settings, flash);
    if (changed(E_DOT, b)) gfx_fill(RAIL_X + 1 + (RAIL_W - 1 - 8) / 2, 300, 8, 8, ST->dirty_settings ? AMBER : flash ? ACC : SURF);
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
    case V_SETUP: case V_DSP: draw_list(); return;
    case V_MODE:    draw_mode(); return;
    case V_BAND:    draw_band(); return;
    case V_CLOCK:   draw_clock(); return;
    case V_GRID:    draw_grid(); return;
    case V_HW:      draw_hw(); return;
    case V_FILTER:  draw_filter(); return;
    case V_KEYPAD:  draw_keypad(); return;
    case V_DECODER: draw_decoders(); return;
    case V_SONDE:   draw_sondes(); return;
    default: return;
    }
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
    gfx_text((480 - gfx_text_width(&font_title, t1)) / 2, y, &font_title, t1, FREQ_C, BG);   /* orange, as the frequency */
    gfx_text((480 - gfx_text_width(&font_sub, t2)) / 2, y + font_title.h + 8, &font_sub, t2, FG, BG);
}

void ui_splash_end(void)
{
    if (!s_splash) return;
    s_splash = false;
    ui_full_redraw();
}

/* ---------------------------------------------------------------- azimuth view
 * Title line: the decoder and the frequency (tap: keypad), SCOPE / MAP at the right.
 * Panel: the selected spot (call, locator, SNR, distance, bearing, when heard), then
 * the spot count and home. */
static void draw_az_head(void)
{
    char big[16], sml[16], b[64];
    freq_text(S->freq_hz, big, sml);
    snprintf(b, sizeof b, "AZ|%s|%s%s|%d", dec_name(), big, sml, s_map_view);
    if (!changed(E_FREQ, b)) return;
    gfx_fill(CX, 0, CW, AZ_Y - 1, BG);
    int x = CX + 8, y = (AZ_Y - 2 - font_med.h) / 2;
    gfx_text(x, y, &font_med, dec_name(), ACC, BG); x += gfx_text_width(&font_med, dec_name()) + 12;
    gfx_text(x, y, &font_med, big, FREQ_C, BG); x += gfx_text_width(&font_med, big);
    gfx_text(x, y, &font_med, sml, FG, BG);
    draw_view_switch((AZ_Y - 2 - (INFO_H - 1)) / 2);
    gfx_fill(CX, AZ_Y - 2, CW, 1, LINE2);
}

static int az_line(int y, const gfx_font_t *f, const char *t, gfx_color_t c, gfx_color_t bg)
{
    if (gfx_text_width(f, t) > AZP_W - 8) f = &font_tiny;      /* a long call: smaller */
    gfx_text(AZP_X + 4, y, f, t, c, bg);
    return y + f->h + 3;
}

static void draw_az_panel(bool all)
{
    wm_sel_t s; bool sel = wm_sel_info(&s);
    char key[96], b[32];
    snprintf(key, sizeof key, "%d|%d|%s|%.0f|%ld|%s|%d", wm_spots(), wm_shown(), sel ? s.call : "", sel ? (double)s.snr : 0.0,
             sel ? (long)(s.t_ms / 60000) : 0L, S->qth, wm_home_ok());   /* no %lld: newlib-nano lacks it */
    static char last[96];
    if (!all && !strcmp(key, last)) return;
    snprintf(last, sizeof last, "%s", key);
    gfx_fill(AZP_X, AZ_Y, AZP_W, AZ_S, BG);
    const int ch = 4 * (font_tiny.h + 3) + font_small.h * 2 + 2 * 3 + 10;   /* the SELECTED card */
    int y = AZ_Y + 2;
    gfx_fill(AZP_X, y, AZP_W, ch, SURF); gfx_rect(AZP_X, y, AZP_W, ch, LINE);
    int ty = az_line(y + 4, &font_tiny, "SELECTED", FG, SURF);
    if (sel) {
        ty = az_line(ty, &font_small, s.call, FG, SURF);
        snprintf(b, sizeof b, "%.4s %+.0f dB", s.loc, (double)s.snr); ty = az_line(ty, &font_tiny, b, FG, SURF);
        snprintf(b, sizeof b, "%.0f km", (double)s.km); ty = az_line(ty, &font_small, b, ACC, SURF);
        snprintf(b, sizeof b, "bearing %.0f", (double)s.bearing); ty = az_line(ty, &font_tiny, b, FG, SURF);
        int64_t d = s.t_ms % 86400000LL; if (d < 0) d += 86400000LL;
        snprintf(b, sizeof b, "heard %02d:%02d", (int)(d / 3600000), (int)(d / 60000 % 60));
        az_line(ty, &font_tiny, b, FG, SURF);
    } else {
        ty = az_line(ty + 2, &font_tiny, "Tap a spot", FG, SURF);
        az_line(ty, &font_tiny, "on the map.", FG, SURF);
    }
    y += ch + 8;
    snprintf(b, sizeof b, "%d station%s", wm_spots(), wm_spots() == 1 ? "" : "s"); y = az_line(y, &font_tiny, b, FG, BG);
    y = az_line(y, &font_tiny, "last hour", FG, BG);
    if (wm_spots() > wm_shown()) { snprintf(b, sizeof b, "newest %d shown", wm_shown()); y = az_line(y, &font_tiny, b, FG, BG); }
    y += 4;
    snprintf(b, sizeof b, "home %.6s", wm_home_ok() ? S->qth : "not set"); y = az_line(y, &font_tiny, b, wm_home_ok() ? FG : AMBER, BG);
    y = az_line(y, &font_tiny, "rings every", FG, BG);
    az_line(y, &font_tiny, "5000 km", FG, BG);
}

void ui_draw(void)
{
    if (s_splash) return;
    if (S->font != gfx_font_get()) { gfx_font_set(S->font); s_need_full = true; s_map_dirty = true; }   /* MENU > Display > Font */
    if (s_view == V_SSTV) { draw_sstv_full(); return; }
    if (s_view == V_TCAL) { draw_tcal(); return; }
    if (s_need_full) { s_need_full = false; ui_full_redraw(); return; }
    static bool az_on;
    bool az = az_layout();
    if (az != az_on) { az_on = az; ui_full_redraw(); return; }   /* the azimuth view has its own header */
    if (s_full && !az) gfx_fill(CX, CONT_Y - 1, CW, 1, LINE2);
    draw_nav();
    if (az) draw_az_head();
    else { draw_freq(); draw_smeter(); draw_chips(); }
    draw_content();
    draw_rail();
    s_full = false;
}

void ui_full_redraw(void)
{
    s_full = true; s_content_dirty = true;
    if (s_view == V_SSTV) s_img_full_dirty = true;   /* the full-size picture too */
    if (s_view == V_TCAL) s_tc_full = true;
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
    if (s_ndec == DEC_MAX) { memmove(s_dec[0], s_dec[1], sizeof s_dec[0] * (DEC_MAX - 1)); s_ndec--; }
    snprintf(s_dec[s_ndec++], sizeof s_dec[0], "%s", line);
    s_dec_dirty = true;
}
bool ui_decoder_enlarged(void) { return dec_big(); }
const char *ui_decode_at(int i) { return i >= 0 && i < s_ndec ? s_dec[i] : NULL; }
void ui_decode_line_replace(const char *key, const char *line)
{
    for (int i = 0; i < s_ndec; ++i)
        if (strstr(s_dec[i], key)) {                     /* the sender's last line goes; the new one comes last */
            memmove(s_dec[i], s_dec[i + 1], sizeof s_dec[0] * (size_t)(s_ndec - 1 - i));
            s_ndec--;
            break;
        }
    ui_decode_line(line);
}
void ui_decode_text(const char *t)
{
    const size_t W = DEC_W;                              /* characters per decode line */
    if (s_ndec == 0) { s_ndec = 1; s_dec[0][0] = 0; }
    for (; *t; ++t) {
        char *l = s_dec[s_ndec - 1];
        size_t n = strlen(l);
        if (*t == '\n' || n >= W) {
            if (s_ndec == DEC_MAX) { memmove(s_dec[0], s_dec[1], sizeof s_dec[0] * (DEC_MAX - 1)); s_ndec--; }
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
    s_sel = -1;
    s_content_dirty = true;
    if (s_view == V_CLOCK) {
        int64_t t = ST->utc_ms / 1000;
        s_clock[0] = (int)((t / 3600) % 24); s_clock[1] = (int)((t / 60) % 60); s_clock[2] = (int)(t % 60);
        s_clock_f = 0;
    }
    if (s_view == V_GRID) { grid_from_qth(); s_grid_f = 0; }
    if (s_view == V_BAND) { s_band_tab = band_of(S->freq_hz) || S->freq_hz >= 144000000u ? 0 : 1; s_band_page = 0; }
    if (s_view == V_KEYPAD) s_keys[0] = 0;
}

static void to_main(void)                        /* a mode, band, decoder or memory chosen: back to the main screen */
{
    s_view = V_MAIN; s_sel = -1; s_content_dirty = true;
}

static ui_action_t tap_keypad(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    for (int i = 0; i < 16; ++i) {
        int kx, ky; key_rect(i, &kx, &ky);
        if (!in(x, y, kx, ky, GB_W, KP_H)) continue;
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
        draw_keys_line();
        return a;
    }
    return a;
}

static ui_action_t tap_chip(int x)
{
    ui_action_t a = { UIA_NONE, 0 };
    for (int i = 0; i < CH_N; ++i) {
        if (!s_chip_w[i] || x < s_chip_x[i] || x >= s_chip_x[i] + s_chip_w[i]) continue;
        s_haptic = true;
        switch (i) {
        case CH_MODE: go(V_MODE); break;
        case CH_FLT:  go(V_FILTER); break;
        case CH_AGC:  S->agc_mode = (uint8_t)((S->agc_mode + 1) % AGC_COUNT); break;
        case CH_NB:   S->nb_on = 0; break;
        case CH_SQL:  S->sql_on = 0; break;
        case CH_NOTCH: S->notch_on = 0; break;
        case CH_PRE:  S->preamp = 0; break;
        case CH_ANT:  S->ant_hiz = 0; break;
        case CH_ATT:  S->att_db = 0; break;
        default: break;
        }
        return a;
    }
    return a;
}

static ui_action_t tap(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (s_view == V_SSTV) { s_view = V_MAIN; ui_full_redraw(); return a; }
    if (x < NAV_W) {                                     /* the navigation rail */
        static const view_t NV[6] = { V_BAND, V_MODE, V_FILTER, V_DSP, V_DECODER, V_SETUP };
        int i = 0; while (i < 5 && y >= nav_y(i + 1)) ++i;
        s_haptic = true;
        if (i == 4 && s_view == V_SONDE) { to_main(); return a; }
        if (i == 5 && (s_view == V_CLOCK || s_view == V_GRID || s_view == V_HW)) { to_main(); return a; }
        go(NV[i]);
        return a;
    }
    if (x >= RAIL_X) {                                   /* the knob rail */
        if (y >= 38 && y < 58) { s_batt_until = (ST->now_ms + BATT_SHOW_MS) | 1u; return a; }   /* battery: voltage */
        if (y >= 266 && y < 294) { s_haptic = true; nr_step(); return a; }   /* noise reduction */
        return a;
    }
    if (az_layout()) {                                   /* AZIMUTH: title line, map, panel */
        if (y < AZ_Y) { if (!mv_tap(x) && x < AZP_X) { s_haptic = true; go(V_KEYPAD); } return a; }
        if (x >= AZ_X && x < AZ_X + AZ_S && y < AZ_Y + AZ_S) { wm_tap(x - AZ_X, y - AZ_Y, AZ_S, AZ_S); s_map_dirty = true; s_haptic = true; }
        return a;
    }
    if (y < CHIP_Y - 1) {                                /* frequency -> keypad, S-meter -> MENU > Radio */
        s_haptic = true;
        if (x < SM_X - 4) go(V_KEYPAD);
        else { s_cat[0] = CAT_RADIO; if (s_view != V_SETUP) go(V_SETUP); else { s_sel = -1; s_content_dirty = true; } }
        return a;
    }
    if (y < CONT_Y) return tap_chip(x);
    switch (s_view) {
    case V_MAIN: {
        if (y < CONT_Y + INFO_H && scope_sw_tap(x)) return a;               /* AUDIO / RF */
        if (map_decoder() && y < CONT_Y + INFO_H && mv_tap(x)) return a;   /* SCOPE / MAP / AZIMUTH */
        if (sstv_layout()) {                           /* picture: full size */
            if (x < SSTV_PX) { s_view = V_SSTV; s_img_full_dirty = true; }
            return a;
        }
        if (map_layout()) {                            /* spot map: a tap zooms in or out */
            if (y >= MAP_Y && y < MAP_Y + MAP_H) { wm_tap(x - CX, y - MAP_Y, CW, MAP_H); s_map_dirty = true; s_haptic = true; }
            return a;
        }
        int hs, hw, ys, ysc, yw, yd;
        int dec = spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd);
        if (dec && y >= yd) { s_dec_big = !dec_big(); s_content_dirty = true; s_haptic = true; }   /* enlarge / back */
        else if (y >= ys && y < yd && ST->hz_per_col > 0 && !ST->audio_scope) {   /* tune to the tapped spot, nearest kHz */
            double f = ST->centre_hz + (x - CX - SPEC_W / 2) * (double)ST->hz_per_col;
            if (f > 50000) S->freq_hz = (uint32_t)(f / 1000.0 + 0.5) * 1000u;
        }
        return a; }
    case V_SETUP: case V_DSP: return tap_list(x, y);
    case V_MODE:   return tap_mode(x, y);
    case V_BAND:   return tap_band(x, y);
    case V_KEYPAD: return tap_keypad(x, y);
    case V_CLOCK:  return tap_clock(x, y);
    case V_GRID:   return tap_grid(x, y);
    case V_FILTER: return tap_filter(x, y);
    case V_HW:     s_haptic = true; s_view = V_SETUP; s_sel = -1; s_content_dirty = true; return a;
    case V_DECODER:
        for (int k = 0; k < NSLOT; ++k) {
            int bx, by; dec_rect(k, &bx, &by);
            if (!in(x, y, bx, by, GB_W, DB_H)) continue;
            s_haptic = true;
            int i = DEC_SLOT[k];
            if (i == DEC_SONDE) { s_view = V_SONDE; s_content_dirty = true; break; }   /* choose the type first */
#if COOEE_NN
            if (i == DEC_CW && S->decoder == DEC_CW) S->cw_deep ^= 1;                    /* CW <-> CW-DEEP */
            if (i == DEC_RTTY && S->decoder == DEC_RTTY) S->rtty_deep ^= 1;              /* RTTY <-> RTTY-DEEP */
#endif
            S->decoder = (uint8_t)i;
            to_main();
            break;
        }
        return a;
    case V_SONDE:
        for (int i = 0; i <= SONDE_BACK; ++i) {
            int bx, by; sonde_rect(i, &bx, &by);
            if (!in(x, y, bx, by, SN_W, DB_H)) continue;
            s_haptic = true;
            if (i == SONDE_BACK) { s_view = V_DECODER; s_content_dirty = true; break; }
            if (i == SB_HORUS) S->decoder = DEC_HORUS;
            else { S->decoder = DEC_SONDE; S->sonde_type = (uint8_t)i; }
            to_main();
            break;
        }
        return a;
    default: return a;
    }
}

static bool in_spectrum(int x, int y)            /* main view, spectrum + scale + waterfall */
{
    if (s_view != V_MAIN || x < CX || x >= CX1 || y < CONT_Y + INFO_H || sstv_layout() || geo_layout() || map_layout()) return false;
    int hs, hw, ys, ysc, yw, yd;
    spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd);
    return y >= ys && y < yd;
}

static ui_action_t long_press(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (x < NAV_W) {
        if (y >= nav_y(5)) { S->invert ^= 1; s_haptic = true; }          /* MENU held: inverted colours */
        else if (y >= nav_y(3) && y < nav_y(4)) { S->nr_on ^= 1; s_haptic = true; }   /* DSP held: noise reduction */
        return a;
    }
    if (s_view == V_BAND && s_band_tab == 2) {                               /* a memory held: store */
        int i = hit_band(x, y);
        int cell = s_band_page * MEM_PER_PAGE + i;
        if (i >= 0 && cell < (int)SET_NMEM) { a.kind = UIA_SAVE_MEM; a.arg = cell; s_content_dirty = true; s_haptic = true; }
        return a;
    }
    if (az_layout()) {                                                          /* azimuth map -> audio scope */
        if (y >= AZ_Y && x >= AZ_X && x < AZ_X + AZ_S) { set_map_view(MV_SCOPE); s_content_dirty = true; s_haptic = true; }
        return a;
    }
    if (s_view == V_MAIN && map_layout() && y >= MAP_Y && y < MAP_Y + MAP_H) {   /* map -> audio scope */
        set_map_view(MV_SCOPE); s_content_dirty = true; s_haptic = true;
        return a;
    }
    if (s_view == V_MAIN && x >= CX && x < CX1 && !sstv_layout() && !geo_layout() && !map_layout() && !az_layout()) {
        int hs, hw, ys, ysc, yw, yd;
        if (spec_heights(&hs, &hw, &ys, &ysc, &yw, &yd) && y >= yd) {          /* decoder text held: clear it */
            ui_clear_decodes(); s_haptic = true; a.kind = UIA_CLEAR_DECODES;
            return a;
        }
    }
    if (map_decoder() && in_spectrum(x, y)) {                                  /* audio scope -> map */
        set_map_view(MV_MAP); s_content_dirty = true; s_haptic = true;
        return a;
    }
    if (in_spectrum(x, y)) { S->zoom = S->zoom == 4 ? 1 : (uint8_t)(S->zoom * 2); s_content_dirty = true; }  /* 1x 2x 4x */
    return a;
}

/* ---------------------------------------------------------------- touch calibration
 * MENU > Touch > Touch calibration. The FT6336U comes calibrated from the factory, but
 * not every Malahit's panel matches the screen (a report 2026-12-23: the side tiles took a
 * tap only at their left edge, Squelch only at its top edge). Four crosses near the
 * corners, each tapped with a fingertip, give the raw position the panel reports there
 * (the mean of the press's samples); a least-squares fit per axis gives
 * screen = raw * k / 4096 + o (k < 0: the axis is mirrored). A fit with |k| outside
 * 0.7 .. 1.4 or a cross more than TC_TOL px from its line is refused (a cross missed),
 * and the crosses start again. Then a check screen marks where each touch lands, with
 * Done (saves), Retry and Reset (no correction). A knob turn or press cancels and keeps
 * the old values. */
#define TC_IN    40                                /* crosses: this far in from the edges */
#define TC_TOL   24
#define TC_BW    112
#define TC_BH    52
#define TC_BY    196
#define TC_BX(i) (52 + (i) * (TC_BW + 20))
static const int16_t TC_T[4][2] = { { TC_IN, TC_IN }, { 480 - TC_IN, TC_IN }, { 480 - TC_IN, 320 - TC_IN }, { TC_IN, 320 - TC_IN } };
static const char *const TC_BN[3] = { "Done", "Retry", "Reset" };
static int     s_tc_step;                          /* 0..3: the cross being taken, 4: the check screen */
static int32_t s_tc_sx, s_tc_sy, s_tc_n;           /* this press: its raw samples summed */
static int16_t s_tc_raw[4][2];
static int16_t s_tc_old[4];                        /* kx ox ky oy on entry, for a cancel */
static int     s_tc_mx = -1, s_tc_my, s_tc_px, s_tc_py;   /* check: the mark; where the press began */
static bool    s_tc_down, s_tc_bad, s_tc_dirty;

bool ui_touch_raw(void) { return s_view == V_TCAL && s_tc_step < 4; }

void ui_touch_map(int *x, int *y)
{
    int sx = (int)(((int32_t)*x * S->tc_kx + 2048) >> 12) + S->tc_ox;
    int sy = (int)(((int32_t)*y * S->tc_ky + 2048) >> 12) + S->tc_oy;
    *x = sx < 0 ? 0 : sx > 479 ? 479 : sx;
    *y = sy < 0 ? 0 : sy > 319 ? 319 : sy;
}

static bool tc_fit(int ax, int16_t *k, int16_t *o)
{
    float mr = 0, mt = 0, srt = 0, srr = 0;
    for (int i = 0; i < 4; ++i) { mr += s_tc_raw[i][ax]; mt += TC_T[i][ax]; }
    mr /= 4; mt /= 4;
    for (int i = 0; i < 4; ++i) { float dr = s_tc_raw[i][ax] - mr; srt += dr * (TC_T[i][ax] - mt); srr += dr * dr; }
    if (srr < 1.0f) return false;
    float a = srt / srr, b = mt - a * mr, fa = a < 0 ? -a : a;
    if (fa * 4096 < TC_K_MIN || fa * 4096 > TC_K_MAX || b < -TC_O_MAX || b > TC_O_MAX) return false;
    for (int i = 0; i < 4; ++i) {
        float e = a * s_tc_raw[i][ax] + b - TC_T[i][ax];
        if (e > TC_TOL || e < -TC_TOL) return false;
    }
    *k = (int16_t)(a * 4096 + (a < 0 ? -0.5f : 0.5f));
    *o = (int16_t)(b + (b < 0 ? -0.5f : 0.5f));
    return true;
}

static void tcal_start(void)
{
    s_tc_old[0] = S->tc_kx; s_tc_old[1] = S->tc_ox; s_tc_old[2] = S->tc_ky; s_tc_old[3] = S->tc_oy;
    s_tc_step = 0; s_tc_n = s_tc_sx = s_tc_sy = 0; s_tc_bad = false; s_tc_down = false; s_tc_mx = -1;
    s_view = V_TCAL; s_sel = -1;
    s_tc_full = true;
}

static void tcal_leave(bool keep)
{
    if (!keep) { S->tc_kx = s_tc_old[0]; S->tc_ox = s_tc_old[1]; S->tc_ky = s_tc_old[2]; S->tc_oy = s_tc_old[3]; }
    s_view = V_SETUP; s_sel = -1; s_content_dirty = true; s_need_full = true;
}

static void tc_cross(int x, int y, gfx_color_t c)
{
    gfx_fill(x - 16, y, 33, 1, c);
    gfx_fill(x, y - 16, 1, 33, c);
    gfx_rect(x - 5, y - 5, 11, 11, c);
}
static void tc_ctext(int y, const gfx_font_t *f, const char *t, gfx_color_t c)
{
    gfx_text((480 - gfx_text_width(f, t)) / 2, y, f, t, c, BG);
}
static void tc_scale(char *b, size_t n, const char *ax, int k, int o)
{
    int m = (k * 1000 + (k < 0 ? -2048 : 2048)) / 4096, am = m < 0 ? -m : m;
    snprintf(b, n, "%s %s%d.%03d %+d", ax, m < 0 ? "-" : "", am / 1000, am % 1000, o);
}

static void draw_tcal(void)
{
    if (!s_tc_full && !s_tc_dirty) return;
    char b[64];
    if (s_tc_full) gfx_fill(0, 0, 480, 320, BG);
    s_tc_full = s_tc_dirty = false;
    if (s_tc_step < 4) {
        for (int i = 0; i < 4; ++i) tc_cross(TC_T[i][0], TC_T[i][1], i == s_tc_step ? ACC : i < s_tc_step ? LINE2 : LINE);
        tc_ctext(96, &font_small, "Touch calibration", FG);
        snprintf(b, sizeof b, "Tap the centre of the bright cross (%d of 4)", s_tc_step + 1);
        tc_ctext(140, &font_tiny, b, FG);
        tc_ctext(160, &font_tiny, "with the pad of a fingertip, as you would a button", FG);
        if (s_tc_bad) tc_ctext(196, &font_tiny, "Those taps did not fit: once more, each cross", AMBER);
        tc_ctext(224, &font_tiny, "Turn or press a knob to cancel", FG);
        return;
    }
    tc_ctext(52, &font_small, "Touch check", FG);
    tc_ctext(92, &font_tiny, "Tap anywhere: the cross shows where the touch lands", FG);
    char bx[24], by[24];
    tc_scale(bx, sizeof bx, "x", S->tc_kx, S->tc_ox);
    tc_scale(by, sizeof by, "y", S->tc_ky, S->tc_oy);
    snprintf(b, sizeof b, "%s    %s", bx, by);
    tc_ctext(116, &font_tiny, b, FG);
    for (int i = 0; i < 3; ++i) button(TC_BX(i), TC_BY, TC_BW, TC_BH, &font_small, TC_BN[i], false);
    if (s_tc_mx >= 0) tc_cross(s_tc_mx, s_tc_my, AMBER);
}

static ui_action_t tcal_touch(int x, int y, bool down)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (s_tc_step < 4) {                                         /* raw positions */
        if (down) { s_tc_sx += x; s_tc_sy += y; s_tc_n++; return a; }
        if (!s_tc_n) return a;
        s_tc_raw[s_tc_step][0] = (int16_t)(s_tc_sx / s_tc_n);
        s_tc_raw[s_tc_step][1] = (int16_t)(s_tc_sy / s_tc_n);
        s_tc_n = s_tc_sx = s_tc_sy = 0;
        s_haptic = true;
        if (++s_tc_step == 4) {
            int16_t kx, ox, ky, oy;
            if (tc_fit(0, &kx, &ox) && tc_fit(1, &ky, &oy)) {
                S->tc_kx = kx; S->tc_ox = ox; S->tc_ky = ky; S->tc_oy = oy;
                s_tc_bad = false; s_tc_mx = -1;
            } else { s_tc_step = 0; s_tc_bad = true; }
        }
        s_tc_full = true;
        return a;
    }
    if (down) {                                                  /* the check screen: calibrated */
        if (!s_tc_down) { s_tc_down = true; s_tc_px = x; s_tc_py = y; }
        if (x != s_tc_mx || y != s_tc_my) {
            if (s_tc_mx >= 0) tc_cross(s_tc_mx, s_tc_my, BG);  /* the old mark off, then the screen over it */
            s_tc_mx = x; s_tc_my = y; s_tc_dirty = true;
        }
        return a;
    }
    if (!s_tc_down) return a;
    s_tc_down = false;
    for (int i = 0; i < 3; ++i) {
        if (!in(s_tc_px, s_tc_py, TC_BX(i), TC_BY, TC_BW, TC_BH)) continue;
        s_haptic = true;
        if (i == 0) { tcal_leave(true); a.kind = UIA_TOUCH_CAL; }
        else if (i == 1) { s_tc_step = 0; s_tc_bad = false; s_tc_full = true; }
        else { S->tc_kx = S->tc_ky = 4096; S->tc_ox = S->tc_oy = 0; s_tc_mx = -1; s_tc_full = true; }
        break;
    }
    return a;
}

ui_action_t ui_touch(int x, int y, bool down)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (s_view == V_TCAL) return tcal_touch(x, y, down);
    if (down && !s_down) {
        s_down = true; s_dx = x; s_dy = y; s_down_ms = ST->now_ms; s_long_done = false; s_map_drag = false;
    } else if (down && s_down) {
        /* the zoomed spot map follows the finger; no tap or long press after a drag */
        if (s_view == V_MAIN && map_layout() && wm_zoomed() && s_dy >= MAP_Y && s_dy < MAP_Y + MAP_H) {
            if (!s_map_drag && (abs(x - s_dx) >= DRAG_PX || abs(y - s_dy) >= DRAG_PX)) { s_map_drag = true; s_long_done = true; s_mx = s_dx; s_my = s_dy; }
            if (s_map_drag && (x != s_mx || y != s_my)) { wm_drag(x - s_mx, y - s_my, CW, MAP_H); s_mx = x; s_my = y; s_map_dirty = true; }
        }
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

static void tune(int dt)
{
    int32_t mult = (dt > 2 || dt < -2) ? 10 : 1;             /* acceleration */
    int64_t st = ui_steps[S->step_i];
    int64_t f = (int64_t)S->freq_hz + (int64_t)dt * mult * st;
    f -= f % st;
    if (f < 50000) f = 50000;
    if (f > 2000000000) f = 2000000000;
    S->freq_hz = (uint32_t)f;
}
static void volume(int dv) { int v = S->volume + dv; S->volume = (uint8_t)(v < 0 ? 0 : v > 63 ? 63 : v); }

ui_action_t ui_encoders(int dt, int dv)
{
    ui_action_t a = { UIA_NONE, 0 };
    if (s_view == V_TCAL) { if (dt || dv) tcal_leave(false); return a; }   /* a knob turn cancels */
    switch (s_view) {
    case V_KEYPAD: return a;
    case V_FILTER: {                                   /* tuning: the low edge, volume: the high edge */
        int m = S->mode, stepw = m == DM_WFM ? 500 : 50;
        S->bw_hi[m] = (int16_t)(S->bw_hi[m] + dv * stepw);
        S->bw_lo[m] = (int16_t)(S->bw_lo[m] + dt * 50);
        settings_sanitize(S);
        return a; }
    case V_SETUP: case V_DSP: {                        /* tuning: the row, volume: its value */
        const cat_t *c = cur_cat();
        if (!c->n) {                                   /* Credits: tuning scrolls, volume is the volume */
            if (dt) {
                int t = s_cred_top + dt, mt = cred_max_top();
                t = t < 0 ? 0 : t > mt ? mt : t;
                if (t != s_cred_top) { s_cred_top = t; draw_credits(); }
            }
            if (dv) volume(dv);
            return a;
        }
        if (dt) {
            int i = s_sel < 0 ? (dt > 0 ? 0 : c->n - 1) : s_sel + (dt > 0 ? 1 : -1);
            if (i < 0) i = 0;
            if (i >= c->n) i = c->n - 1;
            list_select(i);
        }
        if (dv) {
            if (s_sel < 0 || s_sel >= c->n) { volume(dv); return a; }
            const row_t *t = &c->rows[s_sel];
            if (t->kind == T_ACTION) return a;
            int32_t v = tget(t) + dv * t->step;
            if (t->kind == T_ENUM) { int32_t span = t->mx - t->mn + 1; v = t->mn + ((v - t->mn) % span + span) % span; }
            tset(t, v);
            draw_row(s_sel);
        }
        return a; }
    case V_CLOCK: case V_GRID: {                       /* tuning: the field, volume: its value */
        bool clk = s_view == V_CLOCK;
        int *f = clk ? &s_clock_f : &s_grid_f, nf = clk ? 3 : 6;
        if (dt) {
            int old = *f; *f = ((*f + (dt > 0 ? 1 : -1)) % nf + nf) % nf;
            if (clk) { draw_clock_field(old); draw_clock_field(*f); } else { draw_grid_field(old); draw_grid_field(*f); }
        }
        if (dv) {
            if (clk) { clock_step(s_clock_f, dv > 0 ? 1 : -1); draw_clock_field(s_clock_f); }
            else { grid_step(s_grid_f, dv > 0 ? 1 : -1); draw_grid_field(s_grid_f); draw_grid_centre(); }
        }
        return a; }
    case V_DECODER:                                    /* volume steps through the buttons */
        if (dv) {
            int old = slot_of(S->decoder), now = (old + NSLOT + (dv > 0 ? 1 : -1)) % NSLOT;
            S->decoder = DEC_SLOT[now];
            draw_decbtn(old); draw_decbtn(now);
        }
        if (dt) tune(dt);
        return a;
    case V_SONDE:                                      /* step through the types and HORUS (selects it) */
        if (dv) {
            int old = S->decoder == DEC_HORUS ? SB_HORUS : S->decoder == DEC_SONDE ? S->sonde_type : -1;
            int now = old < 0 ? S->sonde_type : (old + SB_HORUS + 1 + (dv > 0 ? 1 : -1)) % (SB_HORUS + 1);
            if (now == SB_HORUS) S->decoder = DEC_HORUS;
            else { S->decoder = DEC_SONDE; S->sonde_type = (uint8_t)now; }
            if (old >= 0) draw_sondebtn(old);
            draw_sondebtn(now);
        }
        if (dt) tune(dt);
        return a;
    case V_BAND:                                       /* tuning: tabs, then the memory pages */
        if (dt) {
            int pos = s_band_tab < 2 ? s_band_tab : 2 + s_band_page, np = 2 + (int)MEM_PAGES;
            pos = ((pos + (dt > 0 ? 1 : -1)) % np + np) % np;
            s_band_tab = pos < 2 ? pos : 2; s_band_page = pos < 2 ? 0 : pos - 2;
            s_content_dirty = true;
        }
        if (dv) volume(dv);
        return a;
    default:
        if (dv) volume(dv);
        if (dt) tune(dt);
        return a;
    }
}

/* The place value (Hz) of the frequency digit at screen (x, y), or 0 if none there. */
static uint32_t freq_digit_at(int x, int y)
{
    if (s_splash || s_view == V_SSTV || s_view == V_KEYPAD || s_view == V_TCAL) return 0;
    if (y < FQ_Y || y >= FQ_Y + font_big.h) return 0;
    for (uint32_t p = S->freq_hz >= 1000000000u ? 10u : 1u; p <= 1000000000u; p *= 10u) {
        int dx, dw;
        if (freq_digit_pos(p, &dx, &dw) && x >= dx && x < dx + dw) return p;
        if (p == 1000000000u) break;
    }
    return 0;
}

ui_action_t ui_wheel_at(int x, int y, int detents)
{
    uint32_t p = az_layout() ? 0 : freq_digit_at(x, y);   /* the azimuth view: no frequency digits there */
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
    if (s_view == V_TCAL) { if (ev == UIB_SHORT) tcal_leave(false); return a; }   /* cancel */
    if (knob == 3 && ev == UIB_LONG && s_view == V_MAIN) { a.kind = UIA_RESET_SETTINGS; return a; }   /* manual §6.1 */
    if (s_view != V_MAIN) {                                            /* a knob press leaves a screen */
        if (ev == UIB_SHORT) to_main();
        return a;
    }
    if (knob == 1) {
        if (ev == UIB_SHORT) S->step_i = (uint8_t)((S->step_i + 1) % UI_NSTEPS);
        else if (ev == UIB_LONG) {                                     /* AM -> USB -> LSB -> AM (bench) */
            S->mode = S->mode == DM_AM ? DM_USB : S->mode == DM_USB ? DM_LSB : DM_AM;
        }
    } else if (knob == 2) {
        if (ev == UIB_SHORT) S->out = (uint8_t)((S->out + 2) % 3);   /* SPK -> HP -> BOTH */
        else if (ev == UIB_LONG) a.kind = UIA_SAVE_NOW;
    }
    return a;
}
