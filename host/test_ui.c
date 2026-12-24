/* test_ui.c — the UI on a fake panel: renders every view to PPM
 * (host/ui_*.ppm) and checks the touch/knob grammar edits settings as intended. */
#include "ili9488.h"
#include "gfx.h"
#include "spectrum.h"
#include "ui.h"
#include "settings.h"
#include "wspr_map.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t fb[LCD_H][LCD_W][3];
static int cx0, cx1, cy0, cy1, px, py, sub;
static uint8_t cur[3];
void lcd_bus_reset_pin(bool h) { (void)h; }
void lcd_bus_delay_ms(uint32_t ms) { (void)ms; }
void lcd_bus_cmd(uint8_t c, const uint8_t *d, size_t n)
{
    (void)n;
    if (c == 0x2A) { cx0 = d[0] << 8 | d[1]; cx1 = d[2] << 8 | d[3]; }
    if (c == 0x2B) { cy0 = d[0] << 8 | d[1]; cy1 = d[2] << 8 | d[3]; }
    if (c == 0x2C) { px = cx0; py = cy0; sub = 0; }
}
void lcd_bus_pixels_begin(void) {}
void lcd_bus_pixels(const uint8_t *rgb, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        cur[sub++] = rgb[i];
        if (sub == 3) {
            sub = 0;
            if (py > cy1 || px >= LCD_W || py >= LCD_H) { printf("FAIL: pixel outside window\n"); exit(1); }
            memcpy(fb[py][px], cur, 3);
            if (++px > cx1) { px = cx0; py++; }
        }
    }
}
void lcd_bus_pixels_end(void) {}

static void ppm(const char *name)
{
    char p[64]; snprintf(p, sizeof p, "ui_%s.ppm", name);
    FILE *f = fopen(p, "wb"); fprintf(f, "P6\n%d %d\n255\n", LCD_W, LCD_H); fwrite(fb, 1, sizeof fb, f); fclose(f);
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)
static settings_t S; static ui_status_t ST; static spec_t SP;

static ui_action_t tapxy(int x, int y)
{
    ui_touch(x, y, true); ST.now_ms += 50; ui_touch(x, y, true); ST.now_ms += 50;
    ui_action_t a = ui_touch(x, y, false); ui_draw(); return a;
}
static ui_action_t holdxy_ms(int x, int y, int ms)
{
    ui_action_t a = { UIA_NONE, 0 }, b;
    for (int i = 0; i < ms / 50; ++i) { b = ui_touch(x, y, true); if (b.kind) a = b; ST.now_ms += 50; }
    b = ui_touch(x, y, false); if (b.kind) a = b;
    ui_draw(); return a;
}
static ui_action_t holdxy(int x, int y)
{
    ui_action_t a = { UIA_NONE, 0 }, b;
    for (int i = 0; i < 20; ++i) { b = ui_touch(x, y, true); if (b.kind) a = b; ST.now_ms += 50; }
    b = ui_touch(x, y, false); if (b.kind) a = b;
    ui_draw(); return a;
}


/* the map pixel at (lat, lon) has palette colour c, or most of the 8 around it do
 * (borders cross the land); WMC_LAND: any country colour */
static bool at_(double lat, double lon, int c, int x0, int y0, int w, int h)
{
    int x, y;
    if (!wm_project(lat, lon, w, h, &x, &y)) return false;
    uint32_t v = wm_color(c);
    int hits = 0;
    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
        const uint8_t *p = fb[y0 + y + dy][x0 + x + dx];
        hits += p[0] == ((v >> 16) & 255) && p[1] == ((v >> 8) & 255) && p[2] == (v & 255);
        for (int k = WMC_C1; c == WMC_LAND && k <= WMC_C7; ++k) {
            uint32_t u = wm_color(k);
            hits += p[0] == ((u >> 16) & 255) && p[1] == ((u >> 8) & 255) && p[2] == (u & 255);
        }
    }
    return hits >= 5;
}

int main(void)
{
    settings_defaults(&S);
    S.freq_hz = 7107300; S.mode = DM_LSB; S.decoder = DEC_FT8; S.nr_on = 1; S.agc_mode = AGC_MEDIUM;
    ST.smeter_dbm = -90; ST.snr_db = 12; ST.utc_ms = (4 * 3600 + 15 * 60 + 9) * 1000LL; ST.sync_state = 2;
    ST.batt_pct = 70; ST.agc_gain_db = 20; ST.centre_hz = 7095300; ST.hz_per_col = 160000.0f / SPEC_W / 2;
    ST.now_ms = 1000;
    spec_init(&SP);
    float col[SPEC_W];
    for (int r = 0; r < 140; ++r) {
        for (int i = 0; i < SPEC_W; ++i) col[i] = -100 + 8 * sinf(i * 0.3f + r) + ((i % 97) == 0 ? 50 : 0) + (abs(i - 300) < 3 ? 40 : 0);
        spec_push(&SP, col);
    }
    SP.marker_x = 312; SP.band_x0 = 300; SP.band_x1 = 330;
    ui_init(&S, &ST, &SP);
    ui_decode_line("041500 -12 +0.1 1234 ~ CQ VK3TR QF22");
    ui_decode_line("041500  -3 -0.2  987 ~ JA1XYZ K1ABC FN42");
    ui_spectrum_updated(); ui_draw();
    ppm("main");

    /* the decoder text: a tap enlarges it (waterfall on the top 20 %, 12 lines), another tap
     * anywhere on it puts the normal layout back; held, it clears */
    {
        tapxy(200, 300);
        CHECK(ui_decoder_enlarged(), "a tap on the decoder text enlarges it");
        for (int i = 0; i < 9; ++i) { char l[48]; snprintf(l, sizeof l, "0415%02d  -%d +0.1 %4d ~ CQ DX%d", 15 + i, i, 1000 + 100 * i, i); ui_decode_line(l); }
        ui_spectrum_updated(); ui_draw(); ppm("dec_big");
        CHECK(fb[64 + 16 + 20][200][0] + fb[64 + 16 + 20][200][1] + fb[64 + 16 + 20][200][2] > 0, "waterfall at the top");
        tapxy(200, 140);                                  /* the text starts at y 128 now */
        CHECK(!ui_decoder_enlarged(), "a tap on the enlarged text puts the normal layout back");
        tapxy(200, 100);                                  /* the spectrum: tunes, does not enlarge */
        CHECK(!ui_decoder_enlarged(), "a tap on the spectrum does not enlarge the text");
        holdxy(200, 300);
        CHECK(!ui_decode_at(0), "the decoder text held: cleared");
        S.decoder = DEC_OFF; tapxy(200, 300);
        CHECK(!ui_decoder_enlarged(), "no decoder: nothing to enlarge");
        /* AUDIO / RF at the right of the info strip (no MAP / AZIMUTH without a map decoder) */
        ui_full_redraw(); ui_draw();
        tapxy(410, 72);
        CHECK(S.scope_flip == 1, "AUDIO / RF: a tap switches the scope");
        ui_draw(); tapxy(410, 72);
        CHECK(S.scope_flip == 0, "AUDIO / RF: a second tap switches back");
        S.freq_hz = 7107300; S.decoder = DEC_FT8;
        ui_decode_line("041500 -12 +0.1 1234 ~ CQ VK3TR QF22");
        ui_decode_line("041500  -3 -0.2  987 ~ JA1XYZ K1ABC FN42");
        ui_full_redraw(); ui_draw();
    }

    /* RTTY on the audio scope: dashed guides on the mark (orange) and space (blue) columns,
     * an M and an S on the scale, and nothing once they are off */
    {
        uint8_t mk[3], spc[3]; gfx_put(mk, SPEC_GUIDE_MARK); gfx_put(spc, SPEC_GUIDE_SPACE);
        const bool audio0 = ST.audio_scope; const uint32_t c0 = ST.centre_hz; const float h0 = ST.hz_per_col;
        ST.audio_scope = true; ST.centre_hz = 1500; ST.hz_per_col = 3000.0f / SPEC_W;
        SP.guide_x[0] = 269; SP.guide_x[1] = 290;
        ui_full_redraw(); ui_spectrum_updated(); ui_draw();
        int nm = 0, ns = 0, other = 0, scale_m = 0, scale_s = 0;
        for (int y = 64; y < LCD_H; ++y) {
            if (!memcmp(fb[y][48 + 269], mk, 3)) nm++;
            if (!memcmp(fb[y][48 + 290], spc, 3)) ns++;
            if (!memcmp(fb[y][48 + 279], mk, 3) || !memcmp(fb[y][48 + 279], spc, 3)) other++;
            for (int x = 48 + 262; x < 48 + 276; ++x) { const uint8_t *p = fb[y][x]; if (x != 48 + 269 && p[0] > 120 && p[0] > p[2] + 60) scale_m++; }   /* the letters are anti-aliased */
            for (int x = 48 + 283; x < 48 + 297; ++x) { const uint8_t *p = fb[y][x]; if (x != 48 + 290 && p[2] > 120 && p[2] > p[0] + 60) scale_s++; }
        }
        CHECK(nm >= 20 && ns >= 20, "RTTY guides: dashed lines on the mark and space columns");
        CHECK(other == 0, "RTTY guides: nothing between them");
        CHECK(scale_m > 3 && scale_s > 3, "RTTY guides: M and S on the scale");
        ppm("rtty_guides");
        SP.guide_x[0] = SP.guide_x[1] = -1;
        ui_spectrum_updated(); ui_draw();
        nm = 0; for (int y = 64; y < LCD_H; ++y) for (int x = 48; x < 48 + SPEC_W; ++x) if (!memcmp(fb[y][x], mk, 3)) nm++;
        CHECK(nm == 0, "RTTY guides: gone when cleared (scale redrawn too)");
        ST.audio_scope = audio0; ST.centre_hz = c0; ST.hz_per_col = h0;
        ui_full_redraw(); ui_spectrum_updated(); ui_draw();
    }

    /* screen positions (ui/ui.c) */
    #define NAV(i)      tapxy(24, (i) * 320 / 6 + 26)            /* 0 BAND 1 MODE 2 FILTER 3 DSP 4 DECODE 5 MENU */
    #define NAVHOLD(i)  holdxy(24, (i) * 320 / 6 + 26)
    #define CAT(i)      tapxy(96, 68 + (i) * 32 + 15)            /* MENU / DSP category */
    #define ROWT(i)     tapxy(280, 66 + (i) * 31 + 15)           /* MENU / DSP row */
    #define GBX(c)      (52 + (c) * 95 + 44)                     /* four-column grids */
    #define MODEB(i)    tapxy(GBX((i) % 4), 86 + ((i) / 4) * 52 + 23)   /* USB LSB AM SAM / CW NFM WFM */
    #define DECB(k)     tapxy(GBX((k) % 4), 86 + ((k) / 4) * 50 + 22)   /* decoder slots */
    #define SONDEB(i)   tapxy(52 + (i) * 76 + 35, 86 + 22)       /* RS41 iMet-4 C50 HORUS Back */
    #define BANDC(i)    (98 + ((i) / 4) * 50 + 22)
    #define KEY(i)      tapxy(GBX((i) % 4), 90 + ((i) / 4) * 52 + 23)
    enum { MENU_RADIO, MENU_DISPLAY, MENU_SPECTRUM, MENU_DECODERS, MENU_SYSTEM, MENU_TOUCH, MENU_CREDITS };
    const int SET_X = 382, SET_Y = 114, BACK_Y = 214, F_UP = 112, F_VAL = 164, F_DN = 216;

    /* the rail opens and closes screens */
    NAV(5); CHECK(ui_in_menu(), "MENU opens"); ppm("menu");
    ROWT(1); CHECK(S.preamp == 1, "Preamp switch toggled");
    ROWT(2); ui_encoders(0, 7); CHECK(S.att_db == 7, "Attenuator 7 dB via the volume knob (%d)", S.att_db);
    ui_encoders(0, 40); CHECK(S.att_db == 30, "Attenuator clamps at 30");
    ui_encoders(1, 0); ui_encoders(0, 1); CHECK(S.rf_gain == 31, "tuning knob: next row (RF gain) (%d)", S.rf_gain);
    ui_encoders(0, -1);
    ppm("menu2");
    NAV(5); CHECK(!ui_in_menu(), "MENU closes");
    NAV(3); CHECK(ui_in_menu(), "DSP opens"); ppm("dsp");
    CAT(1); ppm("dsp_noise");
    { uint8_t nb = S.nb_on; ROWT(3); CHECK(S.nb_on == !nb, "Noise blanker switch"); ROWT(3); }
    {   /* NR type: a tap steps Spectral -> Neural -> Spectral; the volume knob too (wraps) */
        uint8_t t0 = S.nr_type;
        S.nr_type = NR_TYPE_SPECTRAL;
        ROWT(1); CHECK(S.nr_type == NR_TYPE_NEURAL, "NR type: tap -> Neural (%d)", S.nr_type);
        ppm("dsp_noise_neural");
        ROWT(1); CHECK(S.nr_type == NR_TYPE_SPECTRAL, "NR type: tap -> Spectral (%d)", S.nr_type);
        ui_encoders(0, 1); CHECK(S.nr_type == NR_TYPE_NEURAL, "NR type: knob -> Neural (%d)", S.nr_type);
        ui_encoders(0, 1); CHECK(S.nr_type == NR_TYPE_SPECTRAL, "NR type: knob wraps to Spectral (%d)", S.nr_type);
        S.nr_type = t0;
    }
    {   /* DSP > Tone > Auto notch (row 4): Off, Light, Strong, Off */
        CAT(3); uint8_t a0 = S.anf_mode;
        for (int i = 1; i <= 3; ++i) { ROWT(4); CHECK(S.anf_mode == (a0 + i) % 3, "Auto notch tap %d: %d", i, S.anf_mode); }
        ppm("dsp_tone");
        S.anf_mode = a0; CAT(1);
    }
    {   /* DSP > Noise > NB config (row 5): 1..4, 5 cubic, 6 cubic, back to 1 */
        uint8_t c0 = S.nb_config;
        for (int i = 1; i <= 6; ++i) { ROWT(5); CHECK(S.nb_config == (c0 + i) % 6, "NB config tap %d: %d", i, S.nb_config); }
        while (S.nb_config != 4) ROWT(5);                  /* "5 cubic" */
        ppm("dsp_noise_cubic");
        S.nb_config = c0;
    }
    {   /* DSP > AGC > Manual gain (row 3): default +20 dB; the volume knob down to -60 and no further */
        CAT(0);
        CHECK(S.man_gain == 20, "Manual gain default +20 dB (%d)", S.man_gain);
        ROWT(3); ui_encoders(0, -100); CHECK(S.man_gain == -60, "Manual gain stops at -60 dB (%d)", S.man_gain);
        ui_encoders(0, 80); CHECK(S.man_gain == 20, "Manual gain back to +20 dB (%d)", S.man_gain);
        ppm("dsp_agc");
        CAT(1);
    }
    NAV(3);
    {   /* FILTER: the knobs move the edges 50 Hz; a tap on the axis moves the nearer edge; presets */
        int m = S.mode; int16_t lo0 = S.bw_lo[m], hi0 = S.bw_hi[m];
        NAV(2); CHECK(ui_in_menu(), "FILTER opens"); ppm("filter");
        ui_encoders(2, 0); CHECK(S.bw_lo[m] == lo0 + 100 && ui_in_menu(), "tuning knob: low edge (%d)", S.bw_lo[m]);
        ui_encoders(0, -3); CHECK(S.bw_hi[m] == hi0 - 150 && S.freq_hz == 7107300, "volume knob: high edge (%d), no retune", S.bw_hi[m]);
        ui_draw(); ppm("filter2");
        ui_encoders(-400, 0); CHECK(S.bw_lo[m] == 0, "low stops at 0 (%d)", S.bw_lo[m]);
        ui_encoders(0, -400); CHECK(S.bw_hi[m] > S.bw_lo[m], "high stays above low (%d %d)", S.bw_lo[m], S.bw_hi[m]);
        tapxy(52 + 3 * 75 + 35, 250 + 18);                       /* preset 4: 3.0k */
        CHECK(S.bw_lo[m] == 100 && S.bw_hi[m] == 3100, "SSB preset 3.0k: 100-3100 (%d %d)", S.bw_lo[m], S.bw_hi[m]);
        tapxy(58 + 360 * 2000 / 4000, 100);                       /* axis at 2000 Hz: the high edge (nearer) */
        CHECK(S.bw_hi[m] == 2000 && S.bw_lo[m] == 100, "axis tap moves the nearer edge (%d %d)", S.bw_lo[m], S.bw_hi[m]);
        S.bw_lo[m] = lo0; S.bw_hi[m] = hi0;
        NAV(2); CHECK(!ui_in_menu(), "FILTER closes");
    }
    NAV(5); CAT(MENU_SPECTRUM); ppm("menu_spectrum");
    {   /* Colours: a tap steps Inferno -> Turbo -> Rainbow -> Magma -> Okabe-Ito -> Inferno */
        uint8_t c0 = S.fft_color;
        for (int i = 1; i <= 5; ++i) { ROWT(2); CHECK(S.fft_color == (c0 + i) % 5, "Colours step %d: %d", i, S.fft_color); }
    }
    CAT(MENU_DISPLAY);
    {   /* Font: a tap toggles Default <-> Cooee; the main screen redraws in it */
        uint8_t f0 = S.font;
        ROWT(5); CHECK(S.font == GFX_FONT_COOEE && ui_in_menu(), "Font row: Cooee (%d)", S.font);
        ui_draw(); CHECK(gfx_font_get() == GFX_FONT_COOEE, "the Cooee glyphs in use");
        CHECK(gfx_font(&font_med) != &font_med && gfx_font(&font_med)->w == font_med.w && gfx_font(&font_med)->h == font_med.h,
              "Cooee font_med: other glyphs, same cell");
        ui_draw(); ppm("menu_cooee");
        NAV(5); ui_draw(); ui_draw(); ppm("main_cooee");
        NAV(5); ROWT(5); ui_draw();
        CHECK(S.font == GFX_FONT_DEFAULT && gfx_font_get() == GFX_FONT_DEFAULT && gfx_font(&font_med) == &font_med, "Font row again: Default");
        S.font = GFX_FONT_COOEE; ui_draw(); ui_splash_show(); ppm("splash_cooee"); ui_splash_end();
        S.font = f0; ui_draw(); ui_splash_show(); ppm("splash"); ui_splash_end(); ui_draw();
        CHECK(gfx_font_get() == f0, "font back to %d", f0);
    }
    {   /* MENU > Touch > Touch filter (row 0): Low (default), Mid, High, Off, Low */
        CAT(MENU_TOUCH); CHECK(S.touch_filter == 1, "Touch filter default Low (%d)", S.touch_filter);
        for (int i = 1; i <= 4; ++i) { ROWT(0); CHECK(S.touch_filter == (1 + i) % 4, "Touch filter tap %d: %d", i, S.touch_filter); }
        ppm("menu_touch");
    }
    {   /* Touch calibration (MENU > Touch, row 1): a panel that reads x 0.9 x + 30, y 1.1 y - 20 */
        #define RAWX(x) ((x) * 9 / 10 + 30)
        #define RAWY(y) ((y) * 11 / 10 - 20)
        static const int TX[4] = { 40, 440, 440, 40 }, TY[4] = { 40, 40, 280, 280 };
        #define TCB(i)  tapxy(52 + (i) * 132 + 56, 196 + 26)       /* Done Retry Reset */
        ROWT(1); CHECK(ui_touch_raw(), "Touch calibration opens: raw positions"); ppm("touch_cal");
        for (int i = 0; i < 4; ++i) tapxy(RAWX(TX[i]) + (i == 2 ? 80 : 0), RAWY(TY[i]));
        CHECK(ui_touch_raw() && S.tc_kx == 4096 && S.tc_ox == 0, "a cross missed: refused, the crosses again"); ppm("touch_cal_bad");
        for (int i = 0; i < 4; ++i) tapxy(RAWX(TX[i]), RAWY(TY[i]));
        CHECK(!ui_touch_raw(), "four crosses: the check screen (k %d %d, o %d %d)", S.tc_kx, S.tc_ky, S.tc_ox, S.tc_oy);
        int worst = 0;
        for (int y = 0; y < 320; y += 7) for (int x = 0; x < 480; x += 7) {
            int mx = RAWX(x), my = RAWY(y); ui_touch_map(&mx, &my);
            int e = abs(mx - x) > abs(my - y) ? abs(mx - x) : abs(my - y); if (e > worst) worst = e;
        }
        CHECK(worst <= 2, "the panel's positions mapped back to the screen: worst %d px", worst);
        { int mx = RAWX(30), my = RAWY(200); ui_touch_map(&mx, &my); CHECK(mx < 48, "a side tile at its centre (x 30): x %d", mx); }
        tapxy(300, 150); ppm("touch_check");
        TCB(1); CHECK(ui_touch_raw(), "Retry: the crosses again");
        ui_knob_button(1, UIB_SHORT); ui_draw();
        CHECK(!ui_touch_raw() && ui_in_menu() && S.tc_kx == 4096 && S.tc_ox == 0 && S.tc_ky == 4096 && S.tc_oy == 0,
              "a knob press cancels: the old values, back to MENU");
        ROWT(1);
        for (int i = 0; i < 4; ++i) tapxy(RAWX(TX[i]), RAWY(TY[i]));
        TCB(2); CHECK(S.tc_kx == 4096 && S.tc_oy == 0 && !ui_touch_raw(), "Reset: no correction, still checking");
        TCB(1); for (int i = 0; i < 4; ++i) tapxy(RAWX(TX[i]), RAWY(TY[i]));
        ui_action_t d = TCB(0);
        CHECK(d.kind == UIA_TOUCH_CAL && ui_in_menu() && !ui_touch_raw() && S.tc_kx > 4500 && S.tc_kx < 4600,
              "Done: saved (action %d), back to MENU, kx %d", d.kind, S.tc_kx);
        CAT(MENU_DISPLAY); ui_draw(); ppm("menu_display");
        S.tc_kx = S.tc_ky = 4096; S.tc_ox = S.tc_oy = 0;
    }
    CAT(MENU_DECODERS);
    {   /* RTTY baud, shift, reverse: a tap steps through, Auto last, wraps */
        S.rtty_baud_i = 0; S.rtty_shift_i = 0; S.rtty_rev = 0;
        for (int i = 1; i <= 4; ++i) { ROWT(1); CHECK(S.rtty_baud_i == i % 4, "RTTY baud tap %d: %d", i, S.rtty_baud_i); }
        for (int i = 1; i <= 6; ++i) { ROWT(2); CHECK(S.rtty_shift_i == i % 6, "RTTY shift tap %d: %d", i, S.rtty_shift_i); }
        for (int i = 1; i <= 3; ++i) { ROWT(3); CHECK(S.rtty_rev == i % 3, "RTTY reverse tap %d: %d", i, S.rtty_rev); }
        ui_encoders(0, -1); CHECK(S.rtty_rev == 2, "knob: reverse back to Auto (wraps) (%d)", S.rtty_rev);
        for (int i = 0; i < 3; ++i) ROWT(1);
        for (int i = 0; i < 5; ++i) ROWT(2);
        CHECK(S.rtty_baud_i == 3 && S.rtty_shift_i == 5, "all three on Auto"); ppm("menu_decoders");
        /* the main screen shows what was found after the decoder's name */
        uint8_t d0 = S.decoder; S.decoder = DEC_RTTY; snprintf(ST.dec_info, sizeof ST.dec_info, "45/170 rev");
        NAV(5); ui_draw(); ppm("main_rtty_info");
        S.decoder = d0; ST.dec_info[0] = 0;
    }
    NAV(1); CHECK(ui_in_menu(), "MODE opens"); ppm("mode");
    MODEB(6); CHECK(S.mode == DM_WFM && !ui_in_menu(), "MODE: WFM, back to the main screen");
    NAV(1); tapxy(52 + 2 * 75 + 24, 214 + 18); CHECK(S.step_i == 2 && ui_in_menu(), "step 1k, MODE stays (%d)", S.step_i);
    NAV(1);
    #define DECSCR() NAV(4)
    DECSCR();
    CHECK(S.decoder == DEC_FT8 && ui_in_menu(), "DECODE opens the decoder choice, no change"); ppm("decoders");
    DECB(13); CHECK(S.decoder == DEC_WEFAX && !ui_in_menu(), "decoder button selects directly, back to the main screen (%d)", S.decoder);
    DECSCR();
    ui_encoders(0, 1); CHECK(S.decoder == DEC_M17 && ui_in_menu(), "volume knob steps to the next decoder, stays");
    DECB(0); CHECK(S.decoder == DEC_OFF && !ui_in_menu(), "Off");
    DECSCR();
    DECB(6); CHECK(S.decoder == DEC_OFF && ui_in_menu(), "SONDE opens the radiosonde screen, no change yet"); ppm("sondes");
    SONDEB(4); CHECK(ui_in_menu(), "Back: the decoder screen");
    DECB(6); SONDEB(1);
    CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_IMET4 && !ui_in_menu(), "iMet-4 chosen (%d %d)", S.decoder, S.sonde_type);
    ui_draw(); ppm("main_imet");
    DECSCR(); DECB(6);
    ui_encoders(0, 1); CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_C50, "knob steps to C50");
    SONDEB(0); CHECK(S.sonde_type == SONDE_RS41 && !ui_in_menu(), "RS41");
    DECSCR(); DECB(6); SONDEB(3); CHECK(S.decoder == DEC_HORUS && !ui_in_menu(), "HORUS on the SONDE screen (%d)", S.decoder);
    DECSCR(); ppm("decoders_horus");                             /* SONDE lit for HORUS */
    ui_encoders(0, 1); CHECK(S.decoder == DEC_APRS, "knob from SONDE/HORUS: APRS (%d)", S.decoder);
    ui_encoders(0, -1); CHECK(S.decoder == DEC_SONDE, "knob back: SONDE (%d)", S.decoder);
    DECB(6);
    ui_encoders(0, -1); CHECK(S.decoder == DEC_HORUS, "SONDE screen knob: RS41 -> HORUS (wraps) (%d)", S.decoder);
    ppm("sondes_horus");
    ui_encoders(0, 1); CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_RS41, "and on to RS41");
    SONDEB(0); CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_RS41, "RS41 again");
    {   /* CW button: selects CW as it was; a tap while CW is the decoder swaps CW / CW-DEEP */
        S.cw_deep = 0;
        DECSCR(); DECB(1);
        CHECK(S.decoder == DEC_CW && !S.cw_deep, "CW selects classic CW (%d %d)", S.decoder, S.cw_deep);
        DECSCR(); DECB(1);
        CHECK(S.decoder == DEC_CW && S.cw_deep, "CW again: CW-DEEP");
        ui_draw(); ppm("main_cwdeep");
        DECSCR(); ppm("decoders_cwdeep"); DECB(2);
        CHECK(S.decoder == DEC_RTTY && S.cw_deep, "RTTY keeps the CW variant");
        DECSCR(); DECB(1);
        CHECK(S.decoder == DEC_CW && S.cw_deep, "CW from another decoder: CW-DEEP as last");
        DECSCR(); DECB(1);
        CHECK(S.decoder == DEC_CW && !S.cw_deep, "and back to CW");
        S.rtty_deep = 0;
        DECSCR(); DECB(2);
        CHECK(S.decoder == DEC_RTTY && !S.rtty_deep, "RTTY selects classic RTTY");
        DECSCR(); DECB(2);
        CHECK(S.decoder == DEC_RTTY && S.rtty_deep, "RTTY again: RTTY-DEEP");
        DECSCR(); ppm("decoders_rttydeep"); DECB(1);
        CHECK(S.decoder == DEC_CW && S.rtty_deep && !S.cw_deep, "CW keeps the RTTY variant");
        DECSCR(); DECB(2);
        CHECK(S.decoder == DEC_RTTY && S.rtty_deep, "RTTY from another decoder: RTTY-DEEP as last");
        DECSCR(); DECB(2);
        CHECK(S.decoder == DEC_RTTY && !S.rtty_deep, "and back to RTTY");
    }
    #undef DECSCR
    S.decoder = DEC_FT4;
    {   /* AM: first tap selects AM (broadcast preset), taps in AM swap the presets */
        NAV(1); MODEB(2); CHECK(S.mode == DM_AM && S.am_bc == 1 && S.bw_hi[DM_AM] == AM_BC_HI && !ui_in_menu(),
                                "AM: AM BC (0..6000), back to the main screen");
        NAV(1); MODEB(2); CHECK(S.mode == DM_AM && S.am_bc == 0 && S.bw_lo[DM_AM] == AM_HAM_LO && S.bw_hi[DM_AM] == AM_HAM_HI,
                                "AM again: amateur AM (100..3000)");
        NAV(1); MODEB(2); CHECK(S.am_bc == 1 && S.bw_hi[DM_AM] == AM_BC_HI, "AM again: back to AM BC");
        NAV(1); ppm("mode_ambc");
        ui_knob_button(2, UIB_SHORT); CHECK(!ui_in_menu(), "knob press leaves a screen");
        ui_full_redraw(); ppm("main_ambc");
        S.mode = DM_WFM;
    }
    {   /* SAM: the first tap selects SAM (both sidebands), taps in SAM step SAM-U, SAM-L, SAM */
        CHECK(S.sam_sb == 0, "SAM default: both sidebands (%d)", S.sam_sb);
        NAV(1); MODEB(3); CHECK(S.mode == DM_SAM && S.sam_sb == 0 && !ui_in_menu(), "SAM: both sidebands, back to the main screen");
        NAV(1); MODEB(3); CHECK(S.mode == DM_SAM && S.sam_sb == 1, "SAM again: SAM-U (%d)", S.sam_sb);
        NAV(1); ppm("mode_samu");
        ui_knob_button(2, UIB_SHORT); ui_full_redraw(); ppm("main_samu");
        NAV(1); MODEB(3); CHECK(S.sam_sb == 2, "SAM again: SAM-L (%d)", S.sam_sb);
        NAV(1); MODEB(3); CHECK(S.sam_sb == 0, "SAM again: both sidebands (%d)", S.sam_sb);
        NAV(1); MODEB(0); NAV(1); MODEB(3); CHECK(S.mode == DM_SAM && S.sam_sb == 0, "SAM from USB keeps the sideband (%d)", S.sam_sb);
        S.mode = DM_WFM;
    }
    NAV(0); CHECK(ui_in_menu(), "BAND opens"); ppm("band");
    tapxy(52 + 1 * 125 + 61, 79); ppm("band_bc");
    tapxy(GBX(0), BANDC(0)); CHECK(S.freq_hz == 774000u && S.mode == DM_AM && !ui_in_menu(), "broadcast MW: 774 kHz AM (%lu)", (unsigned long)S.freq_hz);
    NAV(0); CHECK(ui_in_menu(), "BAND opens on the broadcast tab"); tapxy(52 + 61, 79); tapxy(GBX(1), BANDC(5));
    CHECK(S.freq_hz == 14080000u && S.mode == DM_USB, "20 m with FT4 on: the FT4 frequency 14.080 USB (%lu)", (unsigned long)S.freq_hz);
    {   uint8_t d0 = S.decoder;
        S.decoder = DEC_WSPR; NAV(0); tapxy(GBX(3), BANDC(3));
        CHECK(S.freq_hz == 7038600u && S.mode == DM_USB, "40 m with WSPR on: 7.0386 USB (%lu)", (unsigned long)S.freq_hz);
        S.decoder = DEC_OFF; NAV(0); tapxy(GBX(1), BANDC(5));
        CHECK(S.freq_hz == 14200000u && S.mode == DM_USB, "20 m, no decoder: 14.200 USB (%lu)", (unsigned long)S.freq_hz);
        S.decoder = d0; }
    NAV(0); tapxy(52 + 2 * 125 + 61, 79); ppm("band_mem");
    ui_action_t a = holdxy(GBX(2), BANDC(2));
    CHECK(a.kind == UIA_SAVE_MEM && a.arg == 2, "long press saves M3 (%d %ld)", a.kind, (long)a.arg);
    for (int i = 0; i < 3; ++i) tapxy(52 + 2 * 125 + 61, 79);   /* MEMORIES again x3: page 4 */
    ppm("band_mem4");
    a = holdxy(GBX(3), BANDC(15));
    CHECK(a.kind == UIA_SAVE_MEM && a.arg == 63, "page 4, last cell: M64 (%d %ld)", a.kind, (long)a.arg);
    tapxy(52 + 2 * 125 + 61, 79);                                /* and on round to page 1 */
    a = holdxy(GBX(0), BANDC(0)); CHECK(a.kind == UIA_SAVE_MEM && a.arg == 0, "page 1 again: M1 (%ld)", (long)a.arg);
    ui_encoders(1, 0); ui_draw(); ppm("band_mem2");
    NAV(0);
    {   /* a tap on a stored memory recalls it and returns to the main screen */
        uint8_t u = settings_mem(&S, 2)->used; settings_mem(&S, 2)->used = 1;
        NAV(0); tapxy(52 + 2 * 125 + 61, 79);
        a = tapxy(GBX(2), BANDC(2));
        CHECK(a.kind == UIA_RECALL_MEM && a.arg == 2 && !ui_in_menu(), "tap recalls M3, back to the main screen");
        settings_mem(&S, 2)->used = u;
    }
    a = NAVHOLD(0); CHECK(a.kind == UIA_NONE, "long BAND does nothing");
    if (ui_in_menu()) NAV(0);
    {   /* a long press on MENU toggles inverted colours, on DSP noise reduction; no screen opens */
        uint8_t i0 = S.invert, n0 = S.nr_on; ui_take_haptic();
        NAVHOLD(5); CHECK(S.invert == !i0 && !ui_in_menu() && ui_take_haptic(), "long MENU: inverted (%d)", S.invert);
        NAVHOLD(5); CHECK(S.invert == i0 && !ui_in_menu(), "long MENU again: normal (%d)", S.invert);
        NAVHOLD(3); CHECK(S.nr_on == !n0 && !ui_in_menu(), "long DSP: NR (%d)", S.nr_on);
        NAVHOLD(3); CHECK(S.nr_on == n0, "long DSP again");
        NAV(5); CHECK(S.invert == i0 && ui_in_menu(), "a tap still opens MENU"); NAV(5);
    }
    /* MENU > System > Set clock: the CLOCK screen; arrows above / below each field */
    NAV(5); CAT(MENU_SYSTEM);
    ROWT(0); CHECK(ui_in_menu(), "Set clock opens the CLOCK screen"); ppm("clock");
    for (int i = 0; i < 3; ++i) tapxy(100, F_UP);                        /* hours up x3: 04 -> 07 */
    tapxy(196, F_DN);                                                     /* minutes down: 15 -> 14 */
    ui_encoders(0, 1);                                                    /* knob on minutes: back to 15 */
    for (int i = 0; i < 10; ++i) tapxy(292, F_DN);                        /* seconds down x10: 09 -> 59 (wraps) */
    ui_take_haptic();
    a = tapxy(SET_X, SET_Y);
    CHECK(a.kind == UIA_SET_CLOCK && a.arg == 7 * 3600 + 15 * 60 + 59, "clock set action (%ld)", (long)a.arg);
    CHECK(ui_in_menu() && ui_take_haptic(), "Set returns to MENU (a button: haptic)");
    ROWT(0); a = tapxy(SET_X, BACK_Y); CHECK(a.kind == UIA_NONE && ui_in_menu(), "Back");
    /* MENU > System > Haptic: a tap steps Off -> Audio -> Flash -> Both -> Off */
    CHECK(S.haptic == HAPTIC_OFF, "Haptic default off");
    static const uint8_t HS[] = { HAPTIC_AUDIO, HAPTIC_FLASH, HAPTIC_BOTH, HAPTIC_OFF };
    for (int i = 0; i < 4; ++i) { ROWT(6); CHECK(S.haptic == HS[i], "Haptic step %d: %d", i, S.haptic); }
    /* MENU > System > Audio output: a tap steps Headphones -> Speaker -> Both -> Headphones */
    {
        uint8_t o0 = S.out;
        for (int i = 1; i <= 3; ++i) { ROWT(4); CHECK(S.out == (o0 + i) % 3, "Audio output tap %d: %d", i, S.out); }
        while (S.out != OUT_BOTH) ROWT(4);
        ui_draw(); ppm("menu_system_out");
        while (S.out != o0) ROWT(4);
    }
    ui_take_haptic(); tapxy(280, 317);                                    /* below the last row (8 rows end at 314) */
    CHECK(!ui_take_haptic(), "no haptic for a tap on nothing");
    ROWT(1); CHECK(ui_take_haptic(), "haptic for a row");
    ROWT(1);                                                              /* knob 1 reverse back */
    ppm("menu_system");
    /* MENU > Radio > LNA gain reduction: a tap steps Off -> On -> Auto -> Off */
    CAT(MENU_RADIO);
    {
        uint8_t l0 = S.lna_gr;
        for (int i = 1; i <= 3; ++i) { ROWT(4); CHECK(S.lna_gr == (l0 + i) % 3, "LNA GR tap %d: %d", i, S.lna_gr); }
        while (S.lna_gr != 2) ROWT(4);
        ppm("menu_lna_auto");
        while (S.lna_gr != l0) ROWT(4);
    }
    /* MENU > System > HW status: a screen the application fills; a tap goes back */
    CAT(MENU_SYSTEM);
    {
        static ui_hw_t hw;
        const char *const LV[2][UI_HW_ROWS] = {
            { "Firmware 63734ba", "MCU      STM32H743 rev V", "CPU      480 MHz", "Flash    2048 KB", "SRAM     1 MB",
              "Tuner    MSI001", "Codec    NAU88C22", "Display  ILI9488, FT6336U", "Ref osc  TCXO 22 MHz" },
            { "DSP load 29.5 %", "Heap     1 of 346 KB", "Stack    4.8 of 16.7 KB", "FW size  821 of 1024 KB", "I/Q      160 kHz, 78/s",
              "Audio    0 underruns", "Battery  4.10 V, 92 %", "USB      audio on", "Uptime   1h 02m 03s" } };
        for (int c = 0; c < 2; ++c) for (int r = 0; r < UI_HW_ROWS; ++r) snprintf(hw.line[c][r], sizeof hw.line[c][r], "%s", LV[c][r]);
        ui_hw_attach(&hw);
        CHECK(!ui_hw_shown(), "HW status not on show in MENU");
        ROWT(7);
        CHECK(ui_hw_shown() && ui_in_menu(), "HW status row opens its screen");
        ui_hw_updated(); ui_draw();
        ppm("hw_status");
        snprintf(hw.line[1][0], sizeof hw.line[1][0], "DSP load 31.0 %%"); ui_hw_updated(); ui_draw();
        tapxy(240, 180);
        CHECK(!ui_hw_shown() && ui_in_menu(), "a tap goes back to MENU");
        ui_hw_attach(NULL);
    }
    /* MENU > Decoders > My locator: the GRID screen; six characters with arrows above / below */
    CAT(MENU_DECODERS);
    {
        #define GX(f) (56 + (f) * 44 + ((f) / 2) * 8 + 20)
        #define GRIDSCR() ROWT(5)                                        /* My locator: after ISM channel */
        char keep[sizeof S.qth]; memcpy(keep, S.qth, sizeof keep);
        snprintf(S.qth, sizeof S.qth, "QF22");
        GRIDSCR(); CHECK(ui_in_menu(), "My locator opens the GRID screen");
        for (int i = 0; i < 10; ++i) tapxy(GX(5), F_DN);                 /* QF22ll: l -> b */
        tapxy(GX(0), F_UP); tapxy(GX(0), F_UP);                          /* Q -> R -> A (wraps) */
        tapxy(GX(0), F_VAL); ui_encoders(0, -1); ui_encoders(0, -1);     /* knob on it: A -> R -> Q */
        ppm("grid");
        ui_take_haptic();
        ui_action_t g = tapxy(SET_X, SET_Y);
        CHECK(g.kind == UIA_SET_GRID && !strcmp(S.qth, "QF22lb"), "grid set QF22lb (%d '%s')", g.kind, S.qth);
        CHECK(ui_in_menu() && ui_take_haptic(), "Set returns to MENU");
        snprintf(S.qth, sizeof S.qth, "QF22lb12");                       /* 8 characters, same six: kept */
        GRIDSCR(); g = tapxy(SET_X, SET_Y);
        CHECK(g.kind == UIA_SET_GRID && !strcmp(S.qth, "QF22lb12"), "8-character locator kept ('%s')", S.qth);
        GRIDSCR(); tapxy(GX(2), F_UP); tapxy(GX(4), F_DN); g = tapxy(SET_X, SET_Y);
        CHECK(!strcmp(S.qth, "QF32kb"), "square and subsquare step ('%s')", S.qth);
        GRIDSCR(); tapxy(GX(3), F_UP); g = tapxy(SET_X, BACK_Y);
        CHECK(g.kind == UIA_NONE && ui_in_menu() && !strcmp(S.qth, "QF32kb"), "Back leaves the grid ('%s')", S.qth);
        S.qth[0] = 0;
        GRIDSCR(); tapxy(GX(1), F_DN); g = tapxy(SET_X, SET_Y);
        CHECK(!strcmp(S.qth, "AR00aa"), "unset starts at AA00aa ('%s')", S.qth);
        memcpy(S.qth, keep, sizeof keep);
        #undef GX
        #undef GRIDSCR
    }
    {   /* MENU > Credits: text, no rows; taps and the knobs change nothing but the volume */
        CAT(MENU_CREDITS); ppm("credits");
        settings_t before = S;
        ROWT(0); ROWT(3); ui_encoders(2, 0);
        CHECK(!memcmp(&before, &S, sizeof S) && ui_in_menu(), "Credits: taps and the tuning knob change nothing");
        ppm("credits_scroll2");
        static uint8_t top[LCD_H][LCD_W][3]; ui_encoders(-50, 0); memcpy(top, fb, sizeof fb);
        ui_encoders(50, 0); ppm("credits_end");
        int diff = 0; for (int y = 66; y < 318; ++y) for (int x = 148; x < 424; ++x) diff += memcmp(top[y][x], fb[y][x], 3) != 0;
        CHECK(diff > 500, "the tuning knob scrolls the credits (%d px changed)", diff);
        ui_encoders(1, 0); memcpy(top, fb, sizeof fb); ui_encoders(1, 0); diff = 0;
        for (int y = 0; y < LCD_H; ++y) for (int x = 0; x < LCD_W; ++x) diff += memcmp(top[y][x], fb[y][x], 3) != 0;
        CHECK(diff == 0, "scrolling stops at the end (%d)", diff);
        ui_encoders(0, 1); CHECK(S.volume == before.volume + 1, "Credits: the volume knob is the volume");
        S.volume = before.volume; CAT(MENU_RADIO);
    }
    ui_knob_button(1, UIB_SHORT); CHECK(!ui_in_menu(), "knob press: main screen");

    /* frequency keypad: 14.074 MHz */
    tapxy(120, 20); CHECK(ui_in_menu(), "keypad opens"); ppm("keypad");
    int seq[] = { 0, 4, 12, 13, 8, 4, 3 };               /* "1","4",".","0","7","4","MHz" */
    for (unsigned i = 0; i < sizeof seq / sizeof seq[0]; ++i) KEY(seq[i]);
    CHECK(S.freq_hz == 14074000u, "keypad 14.074 MHz (%lu)", (unsigned long)S.freq_hz);
    CHECK(!ui_in_menu(), "keypad closes");

    /* encoders on the main screen */
    uint32_t f0 = S.freq_hz; S.step_i = 1;
    ui_encoders(3, 0); CHECK(S.freq_hz == f0 + 3000u, "tune 3 detents x10 accel at 100 Hz (%lu)", (unsigned long)S.freq_hz);
    ui_encoders(0, -5); CHECK(S.volume == 0x30 - 5, "volume");
    {   /* browser wheel over a frequency digit: "14.077" in font_big (20 px) from x 56, ".000" in font_med (12 px) */
        uint32_t keep = S.freq_hz;
        S.freq_hz = 14077000u;
        ui_wheel_at(166, 20, 2);  CHECK(S.freq_hz == 14079000u, "wheel on the kHz digit (%lu)", (unsigned long)S.freq_hz);
        ui_wheel_at(218, 30, -3); CHECK(S.freq_hz == 14078997u, "wheel on the Hz digit, borrows (%lu)", (unsigned long)S.freq_hz);
        ui_wheel_at(66, 30, -1);  CHECK(S.freq_hz == 4078997u, "wheel on the 10 MHz digit (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = 14077000u; S.step_i = 1;
        ui_wheel_at(106, 20, 1);  CHECK(S.freq_hz == 14077100u, "wheel on the dot tunes at the step (%lu)", (unsigned long)S.freq_hz);
        ui_wheel_at(200, 200, 1); CHECK(S.freq_hz == 14077200u, "wheel off the digits tunes (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = 1234567890u;                        /* "1234.567" + ".89": 10 Hz last digit */
        ui_wheel_at(56 + 8 * 20 + 12 + 18, 30, 1); CHECK(S.freq_hz == 1234567900u, "wheel on the last digit above 1 GHz steps 10 Hz (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = 60000u;                             /* "0.060": the 10 kHz digit at x 116..135 */
        ui_wheel_at(126, 30, -1); CHECK(S.freq_hz == 50000u, "wheel clamps at 50 kHz (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = keep;
    }
    /* header: the S-meter opens MENU > Radio, the mode chip MODE, the filter chip FILTER */
    tapxy(340, 20); CHECK(ui_in_menu(), "S-meter opens MENU"); ppm("menu_from_smeter"); NAV(5);
    tapxy(60, 54); CHECK(ui_in_menu(), "mode chip opens MODE"); ppm("mode_from_chip"); NAV(1);
    {   /* spectrum / waterfall: tap tunes to the nearest kHz, a 2 s hold steps the zoom
         * (no decoder: with FT8, FT4 or WSPR a hold shows the spot map) */
        uint8_t dec0 = S.decoder; S.decoder = DEC_OFF; ui_draw();
        S.freq_hz = 14074000u; ST.centre_hz = 14074000u; ST.hz_per_col = 160000.0f / SPEC_W / 2;  /* 210.5 Hz */
        const int MID = 48 + SPEC_W / 2, YS = 120;
        uint8_t z0 = S.zoom;
        tapxy(MID + 10, YS);                               /* +2105 Hz -> 14.076 MHz */
        CHECK(S.freq_hz == 14076000u && S.zoom == z0, "spectrum tap tunes to the nearest kHz (%lu)", (unsigned long)S.freq_hz);
        tapxy(MID - 4, YS);                                /* -842 Hz -> 14.073 MHz */
        CHECK(S.freq_hz == 14073000u, "spectrum tap rounds to the nearest kHz (%lu)", (unsigned long)S.freq_hz);
        S.zoom = 1; uint32_t f1 = S.freq_hz;
        holdxy_ms(MID + 60, YS, 1000);                     /* 1 s: not long yet -> a tap on release (+12.6 kHz) */
        CHECK(S.zoom == 1 && S.freq_hz == 14087000u, "1 s on the spectrum is a tap (zoom %d, %lu)", S.zoom, (unsigned long)S.freq_hz);
        S.freq_hz = f1;
        holdxy_ms(MID + 60, YS, 2100);
        CHECK(S.zoom == 2 && S.freq_hz == f1, "2 s hold: zoom 2x, no retune (zoom %d, %lu)", S.zoom, (unsigned long)S.freq_hz);
        holdxy_ms(MID, YS, 2100); CHECK(S.zoom == 4, "2 s hold again: 4x");
        holdxy_ms(MID, YS, 2100); CHECK(S.zoom == 1, "2 s hold again: back to 1x");
        S.decoder = dec0; ui_full_redraw(); ui_draw();
    }
    {   /* the frequency scale under the spectrum follows the tuning (it only moved on full redraws) */
        static uint8_t before[LCD_H][LCD_W][3];
        ui_draw(); memcpy(before, fb, sizeof fb);
        ST.centre_hz += 7000; ui_draw();
        int diff = 0;
        for (int y = 0; y < LCD_H; ++y) for (int x = 0; x < LCD_W; ++x) diff += memcmp(before[y][x], fb[y][x], 3) != 0;
        CHECK(diff > 50, "scale redrawn after a retune (%d pixels changed)", diff);
        memcpy(before, fb, sizeof fb); ui_draw(); diff = 0;
        for (int y = 0; y < LCD_H; ++y) for (int x = 0; x < LCD_W; ++x) diff += memcmp(before[y][x], fb[y][x], 3) != 0;
        CHECK(diff == 0, "no redraw without a change (%d)", diff);
        ST.centre_hz -= 7000; ui_draw();
    }
    {   /* battery: tap shows the voltage for 2 s */
        ST.batt_mv = 4123; ST.batt_pct = 90;
        settings_t before = S;
        tapxy(454, 48); ppm("batt_volts");
        CHECK(ui_batt_volts_shown(), "battery tap shows the voltage");
        CHECK(memcmp(&before, &S, sizeof S) == 0, "battery tap changes no setting");
        ST.now_ms += 1500; ui_draw(); CHECK(ui_batt_volts_shown(), "voltage still shown at 1.5 s");
        ST.now_ms += 600; ui_draw(); CHECK(!ui_batt_volts_shown(), "voltage gone after 2 s");
    }
    {   /* the box on the rail steps the noise reduction: off -> NR -> NR N -> off; the output stays */
        uint8_t n0 = S.nr_on, t0 = S.nr_type, o0 = S.out;
        S.nr_on = 0;
        tapxy(454, 280); CHECK(S.nr_on && S.nr_type == NR_TYPE_SPECTRAL, "NR box: off -> NR");
        tapxy(454, 280); CHECK(S.nr_on && S.nr_type == NR_TYPE_NEURAL, "NR box: NR -> NR N"); ppm("main_nr_n");
        tapxy(454, 280); CHECK(!S.nr_on, "NR box: NR N -> off"); ppm("main_nr_off");
        CHECK(S.out == o0, "the NR box leaves the output alone");
        S.nr_on = n0; S.nr_type = t0;
    }
    ui_action_t r = ui_knob_button(3, UIB_LONG); CHECK(r.kind == UIA_RESET_SETTINGS, "both knobs long = reset");
    ui_full_redraw(); ppm("main2");

    /* SSTV: picture thumbnail + text panel, tap -> full size, tap -> back */
    {
        static uint16_t img[UI_SSTV_W * UI_SSTV_H];
        for (int y = 0; y < UI_SSTV_H; ++y)
            for (int x = 0; x < UI_SSTV_W; ++x) {
                int bar = x / 40, r = (bar & 1) ? 255 : 0, g = (bar & 2) ? 255 : 0, b = (bar & 4) ? 255 : 0;
                if (y > 192) r = g = b = x * 255 / UI_SSTV_W;
                img[y * UI_SSTV_W + x] = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
            }
        S.decoder = DEC_SSTV;
        ui_sstv_attach(img);
        ui_sstv_text(0, "SSTV PD 120");
        ui_sstv_text(2, "line 300 of 496");
        ui_sstv_text(3, "offset +12 Hz  sync 92%");
        ui_full_redraw(); ppm("sstv");
        tapxy(100, 150); CHECK(ui_in_menu(), "SSTV picture tap: full size"); ppm("sstv_full");
        tapxy(100, 150); CHECK(!ui_in_menu(), "SSTV full-size tap: back");
        ui_sstv_attach(NULL); S.decoder = DEC_OFF;
    }
    /* WEFAX uses the same picture view (grey chart) */
    {
        static uint16_t img[UI_SSTV_W * UI_SSTV_H];
        for (int y = 0; y < UI_SSTV_H; ++y)
            for (int x = 0; x < UI_SSTV_W; ++x) {
                int g = (abs(x - y) < 2 || x % 64 == 0 || y % 64 == 0) ? 0 : 255;
                img[y * UI_SSTV_W + x] = (uint16_t)(((g & 0xf8) << 8) | ((g & 0xfc) << 3) | (g >> 3));
            }
        S.decoder = DEC_WEFAX;
        ui_sstv_attach(img);
        ui_sstv_text(0, "WEFAX chart (start tone)");
        ui_sstv_text(1, "receiving, line 640");
        ui_full_redraw(); ppm("wefax");
        tapxy(100, 150); CHECK(ui_in_menu(), "WEFAX picture tap: full size");
        tapxy(100, 150); CHECK(!ui_in_menu(), "WEFAX full-size tap: back");
        ui_sstv_attach(NULL); S.decoder = DEC_OFF;
    }
    /* a balloon decoder with a fix: a QR code instead of the panorama */
    {
        #define LUM(x, y) ((fb[y][x][0] + fb[y][x][1] + fb[y][x][2]) / 3)
        /* version 2 (25 modules) at 6 px; the symbol at (76, 125), the quiet zone from (52, 101) */
        const int QX = 76, QY = 125;
        S.decoder = DEC_SONDE; S.sonde_type = SONDE_RS41;
        /* one line per sender (ISM): its last line goes, the new one comes last; others stay */
        ui_clear_decodes();
        ui_decode_line_replace("Nexus-TH id 229 ch1 ", "2345 Nexus-TH id 229 ch1 16.5 C 14 %");
        ui_decode_line("2345 OOK 27p mark 469-531 us gap 969-2000 us PPM 26b:E580A680");
        ui_decode_line_replace("WH2 id 123 ", "2346 WH2 id 123 19.4 C 53 %");
        ui_decode_line_replace("Nexus-TH id 22 ch1 ", "2346 Nexus-TH id 22 ch1 10.0 C 50 %");   /* a different sensor */
        CHECK(ui_decode_at(3) && strstr(ui_decode_at(3), "id 22 ch1") && !ui_decode_at(4), "a new sensor adds a line");
        ui_decode_line_replace("WH2 id 123 ", "2347 WH2 id 123 19.6 C 52 %");
        CHECK(!strncmp(ui_decode_at(0), "2345 Nexus-TH id 229", 20) && !strncmp(ui_decode_at(1), "2345 OOK", 8) &&
              !strcmp(ui_decode_at(2), "2346 Nexus-TH id 22 ch1 10.0 C 50 %") && !strcmp(ui_decode_at(3), "2347 WH2 id 123 19.6 C 52 %") && !ui_decode_at(4),
              "the sensor's line replaced and moved last (%s | %s | %s | %s)", ui_decode_at(0), ui_decode_at(1), ui_decode_at(2), ui_decode_at(3));
        /* 12 lines kept (the enlarged decoder text), the oldest scroll off */
        ui_clear_decodes();
        for (int i = 0; i < 14; ++i) { char l[16]; snprintf(l, sizeof l, "line %d", i); ui_decode_line(l); }
        CHECK(ui_decode_at(0) && !strcmp(ui_decode_at(0), "line 2") && ui_decode_at(11) && !strcmp(ui_decode_at(11), "line 13") && !ui_decode_at(12),
              "12 lines kept (%s .. %s)", ui_decode_at(0) ? ui_decode_at(0) : "-", ui_decode_at(11) ? ui_decode_at(11) : "-");
        ui_clear_decodes();
        ui_decode_line("RS41 S1234567 #4321");
        ui_decode_line("-37.81234 144.96321 12345m +5.1m/s");
        ui_decode_line("23.4km 271deg el 12.3  +1.2k");
        ui_full_redraw();
        CHECK(LUM(54, 110) < 200, "no fix yet: the panorama");
        ui_geo_set(-37.81234, 144.96321); ui_draw(); ppm("sonde_qr");
        CHECK(LUM(54, 110) > 200 && LUM(54, 290) > 200, "quiet zone white");
        CHECK(LUM(QX + 3, QY + 3) < 50 && LUM(QX + 45, QY + 45) > 200 && LUM(QX + 15, QY + 15) < 50, "top-left finder");
        static uint8_t before[LCD_H][LCD_W][3];
        memcpy(before, fb, sizeof fb);
        ui_geo_set(-37.81234, 144.96321); ui_draw();
        CHECK(!memcmp(before, fb, sizeof fb), "same position: nothing redrawn");
        ui_geo_set(-37.81300, 144.96400); ui_draw();
        int diff = 0;
        for (int y = 0; y < LCD_H; ++y) for (int x = 48; x < 280; ++x) diff += memcmp(before[y][x], fb[y][x], 3) != 0;
        CHECK(diff > 100, "new position: the QR code changes (%d px)", diff);
        CHECK(LUM(54, 110) > 200, "still the QR layout");
        ui_geo_set(0, 0); ui_draw();
        CHECK(LUM(QX + 3, QY + 3) < 50, "0,0 ignored");
        S.decoder = DEC_HORUS; ui_draw();
        CHECK(LUM(54, 110) < 200, "another decoder: the panorama again");
        ui_geo_set(-34.72076, 138.69279); ui_draw(); ppm("horus_qr");
        CHECK(LUM(54, 110) > 200, "HORUS with a fix: QR");
        ui_geo_clear(); ui_draw();
        CHECK(LUM(54, 110) < 200, "cleared: the panorama");
        S.decoder = DEC_OFF; ui_clear_decodes(); ui_full_redraw();
        #undef LUM
    }
    {   /* WSPR/FT8/FT4: the audio scope first; MAP on the info strip (or a long press on the
         * scope) shows a Pacific-centred world map of the spots, a tap on it zooms in and
         * out, SCOPE (or a long press) goes back */
        #define IS(x, y, c) (fb[y][x][0] == ((wm_color(c) >> 16) & 255) && fb[y][x][1] == ((wm_color(c) >> 8) & 255) && fb[y][x][2] == (wm_color(c) & 255))
        const int MX0 = 48, MY = 64 + 16, MW = 380, MH = 240;      /* the map's place */
        #define AT(lat, lon, c) at_(lat, lon, c, MX0, MY, MW, MH)
        snprintf(S.qth, sizeof S.qth, "QF22"); snprintf(S.mycall, sizeof S.mycall, "VK3ABC");
        S.decoder = DEC_WSPR; S.freq_hz = 14095600; S.mode = DM_USB;
        int64_t t = ST.utc_ms;
        ui_wspr_spot("K1ABC FN42 37", -20, t);
        ui_wspr_spot("JA1XYZ PM95 23", -18, t);
        ui_wspr_spot("G4ABC IO91 30", -25, t);
        ui_wspr_spot("<PJ4/K1ABC> FK52UD 37", -22, t);
        ui_wspr_spot("PJ4/K9ZZZ 37", -22, t);           /* type 2, never seen with a locator: not placed */
        ui_wspr_spot("ZL2AAA RE78 30", -10, t);
        ui_wspr_spot("VK2XYZ QF56 30", -5, t);
        ui_full_redraw(); ui_draw();
        int hx, hy; wm_project(-37.5, 145.0, MW, MH, &hx, &hy); hx += MX0; hy += MY;   /* QF22's centre */
        CHECK(!IS(hx, hy, WMC_HOME), "WSPR starts on the scope, not the map");
        holdxy_ms(240, MY + 30, 1000); ppm("wspr_map");
        CHECK(IS(hx, hy, WMC_HOME), "a long press on the scope shows the map");
        CHECK(wm_spots() == 6, "6 spots placed (%d)", wm_spots());
        CHECK(AT(-15, -125, WMC_SEA), "Pacific (-15, -125) is sea");
        CHECK(AT(-27, 125, WMC_LAND) || AT(-23, 138, WMC_LAND), "Australia is land");
        CHECK(AT(27, 3, WMC_LAND), "Sahara (27, 3) is land");
        {   /* countries in several colours with borders; no grid lines or labels */
            int used[WMC_N] = { 0 }, grid = 0;
            for (int y = MY; y < MY + MH - 14; ++y) for (int x = MX0; x < MX0 + MW; ++x)
                for (int k = 0; k < WMC_N; ++k) if (IS(x, y, k)) { used[k]++; break; }
            int ncol = 0; for (int k = WMC_C1; k <= WMC_C7; ++k) ncol += used[k] > 50;
            CHECK(ncol >= 6, "countries in %d colours", ncol);
            CHECK(used[WMC_BORDER] > 1500, "borders and coasts drawn (%d px)", used[WMC_BORDER]);
            CHECK(used[WMC_LAND] == 0, "no plain land colour on the world map");
            for (int y = MY; y < MY + MH - 14; ++y) grid += fb[y][MX0 + 253][0] == 0x22 && fb[y][MX0 + 253][1] == 0x2c;   /* the old 120 W grid line */
            CHECK(grid == 0, "no grid line (%d px)", grid);
            CHECK(AT(-15, -120, WMC_SEA), "the Pacific on the old 120 W grid line is sea");
        }
        int paths = 0, widest = 0;
        for (int y = MY; y < MY + MH - 14; ++y) {
            int n = 0;
            for (int x = MX0; x < MX0 + MW; ++x) n += IS(x, y, WMC_PATH);
            paths += n; if (n > widest) widest = n;
        }
        CHECK(paths > 250 && widest < 100, "great-circle paths drawn (%d px), none across the map (widest row %d)", paths, widest);
        uint32_t f0 = S.freq_hz;
        tapxy(hx + 6, hy - 2); ppm("wspr_zoom");
        CHECK(S.freq_hz == f0, "a tap on the map does not tune");
        CHECK(wm_zoomed() && !strncmp(wm_field(), "QF", 2), "a tap on QF zooms to it (%s)", wm_field());
        wm_project(-37.5, 145.0, MW, MH, &hx, &hy); hx += MX0; hy += MY;
        CHECK(IS(hx, hy, WMC_HOME), "home in the zoomed field");
        CHECK(!strcmp(wm_field(), "QF55"), "the strip names the centre square (%s)", wm_field());
        {   /* a drag moves the zoomed view with the finger, no tap: home 38 px right is 2 deg further east of the centre */
            const int x0 = 150, y0 = MY + 80;
            ui_touch(x0, y0, true); ui_touch(x0 + 12, y0, true); ui_touch(x0 + 25, y0 + 1, true); ui_touch(x0 + 38, y0, true); ui_touch(x0 + 38, y0, false);
            ui_draw(); ppm("wspr_zoom_drag");
            CHECK(wm_zoomed(), "a drag does not go back to the world");
            int dx, dy; wm_project(-37.5, 145.0, MW, MH, &dx, &dy);
            CHECK(abs(dx + MX0 - (hx + 38)) <= 1 && IS(dx + MX0, dy + MY, WMC_HOME), "home moved with the finger (%d -> %d)", hx - MX0, dx);
            CHECK(!strcmp(wm_field(), "QF45"), "the centre square follows (%s)", wm_field());
            for (int i = 0; i < 12; ++i) wm_drag(-380, 300, MW, MH);   /* finger left and down: east past 180, north to the pole */
            CHECK(wm_zoomed() && strlen(wm_field()) == 4 && wm_field()[1] == 'R', "wraps east, stops at the north pole (%s)", wm_field());
            ui_draw(); ppm("wspr_zoom_far");
            for (int i = 0; i < 30; ++i) wm_drag(0, -300, MW, MH);
            CHECK(wm_field()[1] == 'A', "stops at the south pole (%s)", wm_field());
            wm_world(); ui_draw();                               /* the world, then QF again */
            wm_project(-37.5, 145.0, MW, MH, &hx, &hy); tapxy(hx + MX0 + 6, hy + MY - 2);
            wm_project(-37.5, 145.0, MW, MH, &hx, &hy); hx += MX0; hy += MY;
            CHECK(wm_zoomed() && !strcmp(wm_field(), "QF55"), "a tap on QF again: the field (%s)", wm_field());
        }
        tapxy(200, MY + 100);
        CHECK(!wm_zoomed(), "a second tap: the world again");
        wm_project(-37.5, 145.0, MW, MH, &hx, &hy); hx += MX0; hy += MY;
        tapxy(320, 72); CHECK(!IS(hx, hy, WMC_HOME), "SCOPE on the info strip: the scope again");
        tapxy(330, 72); CHECK(IS(hx, hy, WMC_HOME), "MAP on the info strip: the map");
        {   /* AZIMUTH: an azimuthal equidistant map around home (QF22), large: a title line
             * (decoder, orange frequency, SCOPE / MAP) above a 284 px map, a panel at its right */
            const int AX0 = 52, AY = 34, AS = 284;                   /* the map's place */
            tapxy(400, 72); ppm("wspr_azimuth");
            CHECK(wm_azimuth(), "AZIMUTH on the info strip: the azimuth view");
            const int ACX = AX0 + AS / 2, ACY = AY + AS / 2;
            CHECK(IS(ACX, ACY, WMC_HOME), "home in the centre");
            int ax, ay;
            CHECK(wm_az_project(-25, 133, AS, AS, &ax, &ay) && IS(AX0 + ax, AY + ay, WMC_LAND), "central Australia is land");
            CHECK(wm_az_project(-40, -150, AS, AS, &ax, &ay) && IS(AX0 + ax, AY + ay, WMC_SEA), "the South Pacific is sea");
            CHECK(wm_az_project(42.5, -71.0, AS, AS, &ax, &ay) && ax > AS / 2, "Boston (beam ~70 deg, long path side) is right of centre");
            /* the disc fills the map: its rim 2 px inside the square */
            CHECK(IS(ACX, AY + 2, WMC_RING) && IS(ACX, AY + AS - 3, WMC_RING), "the disc is %d px across", AS - 4);
            /* the antipode is the rim: K1ABC FN42 (17,000 km) near it, JA1XYZ PM95 (8,000 km) about mid-way */
            int jx, jy; wm_az_project(35.5, 139.0, AS, AS, &jx, &jy);
            float rj = hypotf(jx + 0.5f - AS / 2.0f, jy + 0.5f - AS / 2.0f), R = AS / 2.0f - 2;
            CHECK(fabsf(rj / R - 8100.0f / 20015.0f) < 0.05f, "Tokyo at its distance (r %.0f of %.0f)", rj, R);
            CHECK(IS(AX0 + jx, AY + jy, WMC_SPOT), "JA1XYZ's dot");
            int paths = 0;
            for (int y = AY; y < AY + AS; ++y) for (int x = AX0; x < AX0 + AS; ++x) paths += IS(x, y, WMC_PATH);
            CHECK(paths > 150, "straight paths from home (%d px)", paths);
            /* the title line: the frequency's MHz and kHz digits orange */
            int orange = 0;
            for (int y = 0; y < AY; ++y) for (int x = 48; x < 330; ++x) orange += fb[y][x][0] > 240 && fb[y][x][1] > 140 && fb[y][x][1] < 160 && fb[y][x][2] < 60;
            CHECK(orange > 40, "the title's frequency is orange (%d px)", orange);
            uint32_t f0 = S.freq_hz;
            tapxy(AX0 + jx + 2, AY + jy - 1);
            CHECK(!strcmp(wm_selected(), "JA1XYZ") && S.freq_hz == f0, "a tap selects JA1XYZ ('%s'), no retune", wm_selected());
            ui_draw(); ppm("wspr_azimuth_sel");
            CHECK(IS(AX0 + jx, AY + jy, WMC_SEL), "the selected spot marked");
            wm_sel_t si;
            CHECK(wm_sel_info(&si) && !strcmp(si.call, "JA1XYZ") && fabsf(si.km - 8100) < 300 && si.bearing > 340, "its panel: %s %.0f km %.0f deg", si.call, si.km, si.bearing);
            tapxy(AX0 + 6, AY + 6);
            CHECK(!wm_selected()[0], "a tap away from the spots clears it");
            tapxy(410, 14); CHECK(!wm_azimuth() && IS(hx, hy, WMC_HOME), "MAP from the azimuth view's title line (%d)", wm_azimuth());
            tapxy(400, 72); CHECK(wm_azimuth(), "AZIMUTH again");
            tapxy(120, 14); CHECK(ui_in_menu(), "the title's frequency: the keypad");
            { int k[] = { 0, 4, 12, 13, 10, 5, 6, 3 }; for (unsigned i = 0; i < sizeof k / sizeof k[0]; ++i) KEY(k[i]); }   /* 14.0956 MHz */
            CHECK(!ui_in_menu() && S.freq_hz == f0 && wm_azimuth(), "keypad: back to the azimuth view (%lu)", (unsigned long)S.freq_hz);
            char keep[sizeof S.qth]; memcpy(keep, S.qth, sizeof keep);
            S.qth[0] = 0; ui_full_redraw(); ppm("wspr_azimuth_nohome");
            CHECK(!IS(ACX, ACY, WMC_HOME), "no locator: no azimuth map");
            memcpy(S.qth, keep, sizeof keep); ui_full_redraw();
            tapxy(340, 14); CHECK(!wm_azimuth(), "SCOPE from the azimuth view's title line");
            tapxy(330, 72);
        }
        holdxy_ms(205, MY + 133, 1000);
        CHECK(!IS(hx, hy, WMC_HOME), "a long press on the map: the scope again");
        /* FT8: a new decoder starts on the scope with no spots; messages with a locator place
         * their sender, RR73 is not a square */
        S.decoder = DEC_FT8; ui_draw();
        CHECK(wm_spots() == 0, "FT8: the WSPR spots are gone (%d)", wm_spots());
        ui_ft8_spot("CQ K1ABC FN42", -12, t);
        ui_ft8_spot("K1ABC W9XYZ EN52", -15, t);
        ui_ft8_spot("W9XYZ K1ABC RR73", -10, t);
        ui_ft8_spot("CQ DX JA1XYZ PM95", -8, t);
        ui_ft8_spot("K1ABC <...> R EN52", -8, t);
        ui_ft8_spot("VK2XYZ G4ABC -05", -8, t);     /* G4ABC has no locator yet: not placed */
        CHECK(wm_spots() == 3, "FT8: K1ABC, W9XYZ, JA1XYZ placed (%d)", wm_spots());
        holdxy_ms(240, MY + 30, 1000); ppm("ft8_map");
        CHECK(IS(hx, hy, WMC_HOME), "FT8: a long press on the scope shows the map");
        /* many spots: the newest 64 drawn, 1024 kept (the oldest goes) */
        S.qth[0] = 0; ui_draw();                           /* no home: no paths over the dots */
        char m[40], call[12];
        #define CALL(i) snprintf(call, sizeof call, "W%d%c%c%c", (i) % 10, 'A' + (i) / 10 % 26, 'A' + (i) / 260 % 26, 'A' + (i) / 6760 % 26)
        ui_clear_decodes(); wm_clear();
        for (int i = 0; i < 70; ++i) {                     /* 70 fields, one spot each, newer and newer */
            CALL(i);
            snprintf(m, sizeof m, "CQ %s %c%c55", call, 'A' + i % 18, 'D' + i / 18 * 3);
            ui_ft8_spot(m, -10, t + i * 1000);
        }
        CHECK(wm_spots() == 70, "70 spots kept (%d)", wm_spots());
        ui_full_redraw(); ppm("ft8_map_70");
        CHECK(wm_shown() == WM_MAP_SPOTS, "the newest %d drawn (%d)", WM_MAP_SPOTS, wm_shown());
        #define SQLAT(i) (-90 + ('D' + (i) / 18 * 3 - 'A') * 10 + 5.5)
        #define SQLON(i) (-180 + ((i) % 18) * 20 + 11.0)
        int old_drawn = 0, new_drawn = 0;
        for (int i = 0; i < 6; ++i) old_drawn += at_(SQLAT(i), SQLON(i), WMC_SPOT, MX0, MY, MW, MH);
        for (int i = 64; i < 70; ++i) new_drawn += at_(SQLAT(i), SQLON(i), WMC_SPOT, MX0, MY, MW, MH);
        CHECK(old_drawn == 0 && new_drawn == 6, "the 6 oldest not drawn (%d), the 6 newest drawn (%d)", old_drawn, new_drawn);
        for (int i = 70; i < 1100; ++i) {                  /* 1100 calls: the store keeps 1024 */
            CALL(i);
            snprintf(m, sizeof m, "CQ %s %c%c55", call, 'A' + i % 18, 'D' + i % 4 * 3);
            ui_ft8_spot(m, -10, t + i * 1000);
        }
        CHECK(wm_spots() == WM_MAX_SPOTS, "1100 calls: %d kept (%d)", WM_MAX_SPOTS, wm_spots());
        CALL(1099); snprintf(m, sizeof m, "CQ %s RR73", call);
        CALL(0); snprintf(m, sizeof m, "%s W9XYZ -05", call);   /* the oldest call is gone: not refreshed */
        ui_ft8_spot(m, -10, t + 2000000);
        CHECK(wm_spots() == WM_MAX_SPOTS, "a dropped call is not placed again without a locator");
        ui_full_redraw(); CHECK(wm_shown() == WM_MAP_SPOTS, "still %d drawn", WM_MAP_SPOTS);
        ui_spot_store(false); CHECK(!wm_is_open() && wm_spots() == 0, "store closed: no spots");
        ui_spot_store(true); CHECK(wm_is_open(), "store open again");
        #undef CALL
        #undef SQLAT
        #undef SQLON
        S.decoder = DEC_OFF; ui_full_redraw();
        #undef IS
        #undef AT
    }
    printf(fails ? "ui: FAILED\n" : "ui: OK (host/ui_*.ppm)\n");
    return fails;
}
