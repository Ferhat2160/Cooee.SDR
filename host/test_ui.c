/* test_ui.c — the stock-style UI on a fake panel: renders every view to PPM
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

int main(void)
{
    settings_defaults(&S);
    S.freq_hz = 7107300; S.mode = DM_LSB; S.decoder = DEC_FT8; S.nr_on = 1; S.agc_mode = AGC_MEDIUM;
    ST.smeter_dbm = -90; ST.snr_db = 12; ST.utc_ms = (4 * 3600 + 15 * 60 + 9) * 1000LL; ST.sync_state = 2;
    ST.batt_pct = 70; ST.agc_gain_db = 20; ST.centre_hz = 7095300; ST.hz_per_col = 160000.0f / 480 / 2;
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

    /* bottom buttons open/close menus */
    tapxy(40, 290); CHECK(ui_in_menu(), "HARD opens"); ppm("hard");
    tapxy(8 + 4 * 94 + 40, 70 + 22 + 25);                 /* PREAMP tile (index 4) toggles */
    CHECK(S.preamp == 1, "PREAMP toggled");
    tapxy(8 + 0 * 94 + 40, 70 + 22 + 56 + 25);           /* ATT (index 5) select, then ENC_VOL */
    ui_encoders(0, 7); CHECK(S.att_db == 7, "ATT 7 dB via ENC_VOL (%d)", S.att_db);
    ui_encoders(0, 40); CHECK(S.att_db == 30, "ATT clamps at 30");
    ppm("hard2");
    tapxy(40, 290); CHECK(!ui_in_menu(), "HARD closes");
    tapxy(120, 290); ppm("audio");
    {   /* AUDIO > Filter BW: arrows step the edges 50 Hz, the knobs as the FLT box; Back to AUDIO */
        const int lx = 24 + 65, hx = 24 + 164 + 65, up = 116 + 19, dn = 116 + 38 + 4 + 50 + 4 + 19;
        int m = S.mode; int16_t lo0 = S.bw_lo[m], hi0 = S.bw_hi[m];
        tapxy(8 + 3 * 94 + 45, 70 + 22 + 56 + 25);               /* tile 9: row 2, column 4 */
        CHECK(ui_in_menu(), "Filter BW opens the FILTER BANDWIDTH screen"); ui_draw(); ppm("filter");
        tapxy(lx, up); CHECK(S.bw_lo[m] == lo0 + 50 && S.bw_hi[m] == hi0, "low up 50 (%d)", S.bw_lo[m]);
        tapxy(lx, dn); tapxy(lx, dn); CHECK(S.bw_lo[m] == lo0 - 50, "low down 50 x2 (%d)", S.bw_lo[m]);
        tapxy(hx, up); CHECK(S.bw_hi[m] == hi0 + 50, "high up 50 (%d)", S.bw_hi[m]);
        tapxy(hx, dn); CHECK(S.bw_hi[m] == hi0, "high down 50 (%d)", S.bw_hi[m]);
        ui_encoders(2, 0); CHECK(S.bw_lo[m] == lo0 + 50 && ui_in_menu(), "Frequency knob: low edge (%d)", S.bw_lo[m]);
        ui_encoders(0, -3); CHECK(S.bw_hi[m] == hi0 - 150 && S.freq_hz == 7107300, "Volume knob: high edge (%d), no retune", S.bw_hi[m]);
        ui_draw(); ppm("filter2");
        for (int i = 0; i < 400; ++i) tapxy(lx, dn);
        CHECK(S.bw_lo[m] == 0, "low stops at 0 (%d)", S.bw_lo[m]);
        for (int i = 0; i < 400; ++i) tapxy(lx, up);
        CHECK(S.bw_hi[m] > S.bw_lo[m], "high stays above low (%d %d)", S.bw_lo[m], S.bw_hi[m]);
        S.bw_lo[m] = lo0; S.bw_hi[m] = hi0;
        tapxy(24 * 0 + 410, 116 + 25); CHECK(ui_in_menu(), "Back: AUDIO");
        ui_draw(); ppm("audio_back");
    }
    tapxy(120, 290);
    tapxy(200, 290); ppm("visual");
    {   /* FFT color: a tap steps Rainbow -> Turbo -> Inferno -> Magma -> Okabe-Ito -> Rainbow */
        uint8_t c0 = S.fft_color;
        for (int i = 1; i <= 5; ++i) {
            tapxy(8 + 2 * 94 + 40, 70 + 22 + 56 + 25);
            CHECK(S.fft_color == (c0 + i) % 5, "FFT color step %d: %d", i, S.fft_color);
        }
    }
    {   /* Font: a tap toggles Default <-> Cooee; the main screen redraws in it */
        const int fx = 8 + 2 * 94 + 40, fy = 70 + 22 + 2 * 56 + 25;   /* tile 13: row 3, column 3 */
        uint8_t f0 = S.font;
        tapxy(fx, fy); CHECK(S.font == GFX_FONT_COOEE && ui_in_menu(), "Font tile: Cooee (%d)", S.font);
        ui_draw(); CHECK(gfx_font_get() == GFX_FONT_COOEE, "the Cooee glyphs in use");
        CHECK(gfx_font(&font_med) != &font_med && gfx_font(&font_med)->w == font_med.w && gfx_font(&font_med)->h == font_med.h,
              "Cooee font_med: other glyphs, same cell");
        ui_draw(); ppm("visual_cooee");
        tapxy(200, 290); ui_draw(); ui_draw(); ppm("main_cooee");
        tapxy(200, 290); tapxy(fx, fy); ui_draw();
        CHECK(S.font == GFX_FONT_DEFAULT && gfx_font_get() == GFX_FONT_DEFAULT && gfx_font(&font_med) == &font_med, "Font tile again: Default");
        S.font = GFX_FONT_COOEE; ui_draw(); ui_splash_show(); ppm("splash_cooee"); ui_splash_end();
        S.font = f0; ui_draw(); ui_splash_show(); ppm("splash"); ui_splash_end(); ui_draw();
        CHECK(gfx_font_get() == f0, "font back to %d", f0);
    }
    tapxy(200, 290);
    tapxy(360, 290); ppm("mode");
    {   /* RTTY baud, shift, reverse: a tap steps through, Auto last, wraps */
        S.rtty_baud_i = 0; S.rtty_shift_i = 0; S.rtty_rev = 0;
        for (int i = 1; i <= 4; ++i) { tapxy(8 + 4 * 94 + 45, 92 + 56 + 25); CHECK(S.rtty_baud_i == i % 4, "RTTY baud tap %d: %d", i, S.rtty_baud_i); }
        for (int i = 1; i <= 6; ++i) { tapxy(8 + 45, 92 + 2 * 56 + 25); CHECK(S.rtty_shift_i == i % 6, "RTTY shift tap %d: %d", i, S.rtty_shift_i); }
        for (int i = 1; i <= 3; ++i) { tapxy(8 + 94 + 45, 92 + 2 * 56 + 25); CHECK(S.rtty_rev == i % 3, "RTTY reverse tap %d: %d", i, S.rtty_rev); }
        ui_encoders(0, -1); CHECK(S.rtty_rev == 2, "knob: reverse back to Auto (%d)", S.rtty_rev);
        for (int i = 0; i < 3; ++i) tapxy(8 + 4 * 94 + 45, 92 + 56 + 25);
        for (int i = 0; i < 5; ++i) tapxy(8 + 45, 92 + 2 * 56 + 25);
        CHECK(S.rtty_baud_i == 3 && S.rtty_shift_i == 5, "all three on Auto"); ppm("mode_rtty_auto");
        /* the main screen shows what was found after the decoder's name */
        uint8_t d0 = S.decoder; S.decoder = DEC_RTTY; snprintf(ST.dec_info, sizeof ST.dec_info, "45/170 rev");
        tapxy(360, 290); ui_draw(); ppm("main_rtty_info");
        S.decoder = d0; ST.dec_info[0] = 0; tapxy(360, 290);
    }
    tapxy(8 + 4 * 94 + 40, 70 + 22 + 25); CHECK(S.mode == DM_WFM && !ui_in_menu(), "MODE: WFM tile, back to the main screen");
    const int MX = 360, MY = 290;                            /* the MODE button */
    const int dx = 8 + 2 * 94 + 40, dy = 70 + 22 + 56 + 25;  /* MODE > Decoder tile */
    #define DECSCR() do { tapxy(MX, MY); tapxy(dx, dy); } while (0)
    DECSCR();
    CHECK(S.decoder == DEC_FT8 && ui_in_menu(), "Decoder tile opens the decoder choice, no change"); ppm("decoders");
    tapxy(10 + 1 * 116 + 55, 70 + 24 + 3 * 42 + 20);         /* row 4, column 2: slot 13 = WEFAX (HORUS is on SONDE) */
    CHECK(S.decoder == DEC_WEFAX && !ui_in_menu(), "decoder button selects directly, back to the main screen (%d)", S.decoder);
    DECSCR();
    ui_encoders(0, 1); CHECK(S.decoder == DEC_M17 && ui_in_menu(), "volume knob steps to the next decoder, stays");
    tapxy(10 + 55, 70 + 24 + 20); CHECK(S.decoder == DEC_OFF && !ui_in_menu(), "None");
    DECSCR();                                                /* Decoder: the choice screen */
    tapxy(10 + 2 * 116 + 55, 70 + 24 + 42 + 20);             /* row 2, column 3: SONDE -> the type screen */
    CHECK(S.decoder == DEC_OFF && ui_in_menu(), "SONDE opens the radiosonde screen, no change yet"); ppm("sondes");
    tapxy(10 + 3 * 116 + 55, 70 + 24 + 20);                  /* Back */
    CHECK(ui_in_menu(), "Back: the decoder screen");
    tapxy(10 + 2 * 116 + 55, 70 + 24 + 42 + 20);             /* SONDE again */
    tapxy(10 + 116 + 55, 70 + 24 + 20);                      /* iMet-4 */
    CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_IMET4 && !ui_in_menu(), "iMet-4 chosen (%d %d)", S.decoder, S.sonde_type);
    tapxy(MX, MY); ui_draw(); ppm("mode_imet");
    tapxy(dx, dy); tapxy(10 + 2 * 116 + 55, 70 + 24 + 42 + 20);
    ui_encoders(0, 1); CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_C50, "knob steps to C50");
    tapxy(10 + 55, 70 + 24 + 20); CHECK(S.sonde_type == SONDE_RS41, "RS41");
    /* HORUS: on the SONDE screen, not the decoder screen */
    DECSCR(); tapxy(10 + 2 * 116 + 55, 70 + 24 + 42 + 20);
    tapxy(8 + 3 * 94 + 44, 70 + 24 + 20); CHECK(S.decoder == DEC_HORUS && !ui_in_menu(), "HORUS on the SONDE screen (%d)", S.decoder);
    DECSCR(); ppm("decoders_horus");                         /* SONDE lit for HORUS */
    ui_encoders(0, 1); CHECK(S.decoder == DEC_APRS, "knob from SONDE/HORUS: APRS, no HORUS button (%d)", S.decoder);
    ui_encoders(0, -1); CHECK(S.decoder == DEC_SONDE, "knob back: SONDE (%d)", S.decoder);
    tapxy(10 + 2 * 116 + 55, 70 + 24 + 42 + 20);             /* SONDE screen */
    ui_encoders(0, -1); CHECK(S.decoder == DEC_HORUS, "SONDE screen knob: RS41 -> HORUS (wraps) (%d)", S.decoder);
    ppm("sondes_horus");
    ui_encoders(0, 1); CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_RS41, "and on to RS41");
    tapxy(8 + 44, 70 + 24 + 20); CHECK(S.decoder == DEC_SONDE && S.sonde_type == SONDE_RS41, "RS41 again");
    {   /* CW button: selects CW as it was; a tap while CW is the decoder swaps CW / CW-DEEP */
        const int cx = 10 + 116 + 55, cy = 70 + 24 + 20;
        S.cw_deep = 0;
        DECSCR(); tapxy(cx, cy);
        CHECK(S.decoder == DEC_CW && !S.cw_deep, "CW selects classic CW (%d %d)", S.decoder, S.cw_deep);
        DECSCR(); tapxy(cx, cy);
        CHECK(S.decoder == DEC_CW && S.cw_deep, "CW again: CW-DEEP");
        tapxy(MX, MY); ui_draw(); ppm("mode_cwdeep");
        tapxy(dx, dy); ppm("decoders_cwdeep"); tapxy(10 + 2 * 116 + 55, 70 + 24 + 20);   /* RTTY */
        CHECK(S.decoder == DEC_RTTY && S.cw_deep, "RTTY keeps the CW variant");
        DECSCR(); tapxy(cx, cy);
        CHECK(S.decoder == DEC_CW && S.cw_deep, "CW from another decoder: CW-DEEP as last");
        DECSCR(); tapxy(cx, cy);
        CHECK(S.decoder == DEC_CW && !S.cw_deep, "and back to CW");
        /* RTTY the same way: RTTY, RTTY-DEEP, back */
        const int rx_ = 10 + 2 * 116 + 55;
        S.rtty_deep = 0;
        DECSCR(); tapxy(rx_, cy);
        CHECK(S.decoder == DEC_RTTY && !S.rtty_deep, "RTTY selects classic RTTY");
        DECSCR(); tapxy(rx_, cy);
        CHECK(S.decoder == DEC_RTTY && S.rtty_deep, "RTTY again: RTTY-DEEP");
        tapxy(MX, MY); ui_draw(); ppm("mode_rttydeep");
        tapxy(dx, dy); ppm("decoders_rttydeep"); tapxy(cx, cy);
        CHECK(S.decoder == DEC_CW && S.rtty_deep && !S.cw_deep, "CW keeps the RTTY variant");
        DECSCR(); tapxy(rx_, cy);
        CHECK(S.decoder == DEC_RTTY && S.rtty_deep, "RTTY from another decoder: RTTY-DEEP as last");
        DECSCR(); tapxy(rx_, cy);
        CHECK(S.decoder == DEC_RTTY && !S.rtty_deep, "and back to RTTY");
    }
    #undef DECSCR
    S.decoder = DEC_FT4;
    {   /* AM tile: first tap selects AM (broadcast preset), taps in AM swap the presets */
        const int ax = 8 + 2 * 94 + 40, ay = 70 + 22 + 25;
        tapxy(MX, MY); tapxy(ax, ay); CHECK(S.mode == DM_AM && S.am_bc == 1 && S.bw_hi[DM_AM] == AM_BC_HI && !ui_in_menu(),
                                            "AM tile: AM BC (0..6000), back to the main screen");
        tapxy(MX, MY); tapxy(ax, ay); CHECK(S.mode == DM_AM && S.am_bc == 0 && S.bw_lo[DM_AM] == AM_HAM_LO && S.bw_hi[DM_AM] == AM_HAM_HI,
                                            "AM tile again: amateur AM (100..3000)");
        tapxy(MX, MY); tapxy(ax, ay); CHECK(S.am_bc == 1 && S.bw_hi[DM_AM] == AM_BC_HI, "AM tile again: back to AM BC");
        tapxy(MX, MY); ppm("mode_ambc");
        ui_knob_button(2, UIB_SHORT); ui_full_redraw(); ppm("main_ambc");
        tapxy(MX, MY);                                      /* MODE menu again for the checks below */
        S.mode = DM_WFM;
    }
    ui_knob_button(2, UIB_SHORT); CHECK(!ui_in_menu(), "knob press leaves menu");
    tapxy(440, 290); ppm("band");
    ui_action_t a = holdxy(8 + 2 * 94 + 40, 70 + 22 + 25);
    CHECK(a.kind == UIA_SAVE_MEM && a.arg == 2, "long press saves M3 (%d %ld)", a.kind, (long)a.arg);
    ui_encoders(1, 0); ui_draw(); ppm("band2");
    tapxy(440, 290);
    {   /* a tap on a stored memory recalls it and returns to the main screen */
        uint8_t u = S.mem[2].used; S.mem[2].used = 1;
        tapxy(440, 290);
        a = tapxy(8 + 2 * 94 + 40, 70 + 22 + 25);
        CHECK(a.kind == UIA_RECALL_MEM && a.arg == 2 && !ui_in_menu(), "tap recalls M3, back to the main screen");
        S.mem[2].used = u;
    }
    a = holdxy(40, 290); CHECK(a.kind == UIA_NONE && !ui_in_menu(), "long HARD does nothing now");
    {   /* a long press on VISUAL toggles inverted colours, and opens no menu */
        uint8_t i0 = S.invert; ui_take_haptic();
        holdxy(200, 290); CHECK(S.invert == !i0 && !ui_in_menu() && ui_take_haptic(), "long VISUAL: inverted (%d)", S.invert);
        holdxy(200, 290); CHECK(S.invert == i0 && !ui_in_menu(), "long VISUAL again: normal (%d)", S.invert);
        tapxy(200, 290); CHECK(S.invert == i0 && ui_in_menu(), "a tap still opens VISUAL"); tapxy(200, 290);
    }
    /* HARD > Set Clock: the CLOCK screen; arrows above / below each field */
    tapxy(40, 290);
    tapxy(8 + 2 * 94 + 40, 70 + 22 + 2 * 56 + 25); CHECK(ui_in_menu(), "Set Clock opens the CLOCK screen"); ppm("clock");
    for (int i = 0; i < 3; ++i) tapxy(16 + 45, 70 + 26 + 20);           /* hours up x3: 04 -> 07 */
    tapxy(16 + 108 + 45, 70 + 26 + 104 + 20);                          /* minutes down: 15 -> 14 */
    ui_encoders(0, 1);                                                  /* knob on minutes: back to 15 */
    for (int i = 0; i < 10; ++i) tapxy(16 + 216 + 45, 70 + 26 + 104 + 20);   /* seconds down x10: 09 -> 59 (wraps) */
    ui_take_haptic();
    a = tapxy(352 + 58, 70 + 26 + 25);                                  /* Set */
    CHECK(a.kind == UIA_SET_CLOCK && a.arg == 7 * 3600 + 15 * 60 + 59, "clock set action (%ld)", (long)a.arg);
    CHECK(ui_in_menu() && ui_take_haptic(), "Set returns to HARD (a button: haptic)");
    tapxy(8 + 2 * 94 + 40, 70 + 22 + 2 * 56 + 25);                     /* CLOCK again, Back: no action */
    a = tapxy(352 + 58, 70 + 26 + 104 - 6 + 25); CHECK(a.kind == UIA_NONE && ui_in_menu(), "Back");
    /* HARD > Haptic: a tap steps Off -> Audio -> Flash -> Both -> Off */
    CHECK(S.haptic == HAPTIC_OFF, "Haptic default off");
    static const uint8_t HS[] = { HAPTIC_AUDIO, HAPTIC_FLASH, HAPTIC_BOTH, HAPTIC_OFF };
    for (int i = 0; i < 4; ++i) { tapxy(8 + 94 + 40, 70 + 22 + 2 * 56 + 25); CHECK(S.haptic == HS[i], "Haptic step %d: %d", i, S.haptic); }
    ui_take_haptic(); tapxy(8 + 90 + 2, 70 + 22 + 25);                 /* the gap between two tiles */
    CHECK(!ui_take_haptic(), "no haptic for a tap on nothing");
    tapxy(8 + 40, 70 + 22 + 25); CHECK(ui_take_haptic(), "haptic for a tile");
    tapxy(8 + 40, 70 + 22 + 25);                                        /* EN1 reverse back off */
    ppm("hard_haptic");
    /* HARD > LNA/MIX1 GR: a tap steps Disable -> Enable -> Auto -> Disable */
    {
        uint8_t l0 = S.lna_gr;
        for (int i = 1; i <= 3; ++i) { tapxy(8 + 2 * 94 + 40, 70 + 22 + 56 + 25); CHECK(S.lna_gr == (l0 + i) % 3, "LNA GR tap %d: %d", i, S.lna_gr); }
        while (S.lna_gr != 2) tapxy(8 + 2 * 94 + 40, 70 + 22 + 56 + 25);
        ppm("hard_lna_auto");
        while (S.lna_gr != l0) tapxy(8 + 2 * 94 + 40, 70 + 22 + 56 + 25);
    }
    /* HARD > HW Status: the last tile opens a screen the application fills; a tap goes back */
    {
        static ui_hw_t hw;
        const char *const LV[2][UI_HW_ROWS] = {
            { "Firmware 63734ba", "MCU      STM32H743 rev V", "CPU      480 MHz", "Flash    2048 KB", "SRAM     1 MB",
              "Tuner    MSI001", "Codec    NAU88C22", "Display  ILI9488, FT6336U", "Ref osc  TCXO 22 MHz" },
            { "DSP load 29.5 %", "Heap     1 of 346 KB", "Stack    4.8 of 16.7 KB", "FW size  821 of 1024 KB", "I/Q      160 kHz, 78/s",
              "Audio    0 underruns", "Battery  4.10 V, 92 %", "USB      audio on", "Uptime   1h 02m 03s" } };
        for (int c = 0; c < 2; ++c) for (int r = 0; r < UI_HW_ROWS; ++r) snprintf(hw.line[c][r], sizeof hw.line[c][r], "%s", LV[c][r]);
        ui_hw_attach(&hw);
        CHECK(!ui_hw_shown(), "HW Status not on show in HARD");
        tapxy(8 + 4 * 94 + 40, 70 + 22 + 2 * 56 + 25);
        CHECK(ui_hw_shown() && ui_in_menu(), "HW Status tile opens its screen");
        ui_hw_updated(); ui_draw();
        ppm("hw_status");
        snprintf(hw.line[1][0], sizeof hw.line[1][0], "DSP load 31.0 %%"); ui_hw_updated(); ui_draw();
        tapxy(240, 180);
        CHECK(!ui_hw_shown() && ui_in_menu(), "a tap goes back to HARD");
        ui_hw_attach(NULL);
    }
    /* HARD > Set Grid: the GRID screen; six characters with arrows above / below */
    {
        const int GT_X = 8 + 3 * 94 + 40, GT_Y = 70 + 22 + 2 * 56 + 25;   /* the tile */
        #define GX(f) (8 + (f) * 52 + ((f) / 2) * 12 + 23)
        const int UP = 70 + 26 + 20, VAL = 70 + 26 + 48 + 28, DN = 70 + 26 + 108 + 20;
        char keep[sizeof S.qth]; memcpy(keep, S.qth, sizeof keep);
        snprintf(S.qth, sizeof S.qth, "QF22");
        tapxy(GT_X, GT_Y); CHECK(ui_in_menu(), "Set Grid opens the GRID screen");
        for (int i = 0; i < 10; ++i) tapxy(GX(5), DN);                  /* QF22ll: l -> b */
        tapxy(GX(0), UP); tapxy(GX(0), UP);                              /* Q -> R -> A (wraps) */
        tapxy(GX(0), VAL); ui_encoders(0, -1); ui_encoders(0, -1);       /* knob on it: A -> R -> Q */
        ppm("grid");
        ui_take_haptic();
        ui_action_t g = tapxy(352 + 58, 70 + 26 + 25);                   /* Set */
        CHECK(g.kind == UIA_SET_GRID && !strcmp(S.qth, "QF22lb"), "grid set QF22lb (%d '%s')", g.kind, S.qth);
        CHECK(ui_in_menu() && ui_take_haptic(), "Set returns to HARD");
        snprintf(S.qth, sizeof S.qth, "QF22lb12");                       /* 8 characters, same six: kept */
        tapxy(GT_X, GT_Y); g = tapxy(352 + 58, 70 + 26 + 25);
        CHECK(g.kind == UIA_SET_GRID && !strcmp(S.qth, "QF22lb12"), "8-character locator kept ('%s')", S.qth);
        tapxy(GT_X, GT_Y); tapxy(GX(2), UP); tapxy(GX(4), DN); g = tapxy(352 + 58, 70 + 26 + 25);
        CHECK(!strcmp(S.qth, "QF32kb"), "square and subsquare step ('%s')", S.qth);
        tapxy(GT_X, GT_Y); tapxy(GX(3), UP); g = tapxy(352 + 58, 70 + 26 + 104 - 6 + 25);   /* Back */
        CHECK(g.kind == UIA_NONE && ui_in_menu() && !strcmp(S.qth, "QF32kb"), "Back leaves the grid ('%s')", S.qth);
        S.qth[0] = 0;
        tapxy(GT_X, GT_Y); tapxy(GX(1), DN); g = tapxy(352 + 58, 70 + 26 + 25);
        CHECK(!strcmp(S.qth, "AR00aa"), "unset starts at AA00aa ('%s')", S.qth);
        memcpy(S.qth, keep, sizeof keep);
        #undef GX
    }
    ui_knob_button(1, UIB_SHORT);

    /* frequency keypad: 14.074 MHz */
    tapxy(350, 40); CHECK(ui_in_menu(), "keypad opens"); ppm("keypad");
    const int K[] = { 0, 4, 12, 13, 5, 10, 4 };          /* 1 4 . 0 6? -> use indexes: 1,4,'.',0,7,4 */
    (void)K;
    int seq[] = { 0, 4, 12, 13, 8, 4, 3 };               /* "1","4",".","0","7","4","MHz" */
    for (unsigned i = 0; i < sizeof seq / sizeof seq[0]; ++i) {
        int x = 10 + (seq[i] % 4) * 116 + 50, y = 70 + 24 + (seq[i] / 4) * 42 + 20;
        tapxy(x, y);
    }
    CHECK(S.freq_hz == 14074000u, "keypad 14.074 MHz (%lu)", (unsigned long)S.freq_hz);
    CHECK(!ui_in_menu(), "keypad closes");

    /* encoders on the main screen */
    uint32_t f0 = S.freq_hz; S.step_i = 1;
    ui_encoders(3, 0); CHECK(S.freq_hz == f0 + 3000u, "tune 3 detents x10 accel at 100 Hz (%lu)", (unsigned long)S.freq_hz);
    ui_encoders(0, -5); CHECK(S.volume == 0x30 - 5, "volume");
    {   /* browser wheel over a frequency digit (font_big 20 px cells, right edge 452) */
        uint32_t keep = S.freq_hz;
        S.freq_hz = 14077000u;                          /* "14.077.000": x 252..452 */
        ui_wheel_at(362, 40, 2);  CHECK(S.freq_hz == 14079000u, "wheel on the kHz digit (%lu)", (unsigned long)S.freq_hz);
        ui_wheel_at(442, 30, -3); CHECK(S.freq_hz == 14078997u, "wheel on the Hz digit, borrows (%lu)", (unsigned long)S.freq_hz);
        ui_wheel_at(262, 50, -1); CHECK(S.freq_hz == 4078997u, "wheel on the 10 MHz digit (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = 14077000u; S.step_i = 1;
        ui_wheel_at(292, 40, 1);  CHECK(S.freq_hz == 14077100u, "wheel on the dot tunes at the step (%lu)", (unsigned long)S.freq_hz);
        ui_wheel_at(342, 200, 1); CHECK(S.freq_hz == 14077200u, "wheel off the digits tunes (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = 1234567890u;                        /* "1234.567.89": 10 Hz last digit */
        ui_wheel_at(442, 40, 1);  CHECK(S.freq_hz == 1234567900u, "wheel on the last digit above 1 GHz steps 10 Hz (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = 60000u;
        ui_wheel_at(342, 40, -1); CHECK(S.freq_hz == 50000u, "wheel clamps at 50 kHz (%lu)", (unsigned long)S.freq_hz);
        S.freq_hz = keep;
    }
    /* indicators */
    tapxy(15, 10); CHECK(S.sql_on, "SQL box toggles");
    {   /* spectrum / waterfall: tap tunes to the nearest kHz, a 2 s hold steps the zoom
         * (no decoder: with FT8, FT4 or WSPR a hold shows the spot map) */
        uint8_t dec0 = S.decoder; S.decoder = DEC_OFF; ui_draw();
        S.freq_hz = 14074000u; ST.centre_hz = 14074000u; ST.hz_per_col = 160000.0f / 480 / 2;  /* 166.7 Hz */
        uint8_t z0 = S.zoom;
        tapxy(240 + 10, 150);                              /* +1667 Hz -> 14.076 MHz */
        CHECK(S.freq_hz == 14076000u && S.zoom == z0, "spectrum tap tunes to the nearest kHz (%lu)", (unsigned long)S.freq_hz);
        tapxy(240 - 4, 150);                               /* -667 Hz -> 14.073 MHz */
        CHECK(S.freq_hz == 14073000u, "spectrum tap rounds to the nearest kHz (%lu)", (unsigned long)S.freq_hz);
        S.zoom = 1; uint32_t f1 = S.freq_hz;
        holdxy_ms(240 + 60, 150, 1000);                    /* 1 s: not long yet -> a tap on release */
        CHECK(S.zoom == 1 && S.freq_hz == 14084000u, "1 s on the spectrum is a tap (zoom %d, %lu)", S.zoom, (unsigned long)S.freq_hz);
        S.freq_hz = f1;
        holdxy_ms(240 + 60, 150, 2100);
        CHECK(S.zoom == 2 && S.freq_hz == f1, "2 s hold: zoom 2x, no retune (zoom %d, %lu)", S.zoom, (unsigned long)S.freq_hz);
        holdxy_ms(240, 150, 2100); CHECK(S.zoom == 4, "2 s hold again: 4x");
        holdxy_ms(240, 150, 2100); CHECK(S.zoom == 1, "2 s hold again: back to 1x");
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
    {   /* battery: tap shows the voltage for 2 s, FLT box narrows meanwhile */
        ST.batt_mv = 4123; ST.batt_pct = 90;
        settings_t before = S;
        tapxy(470, 10); ppm("batt_volts");
        CHECK(ui_batt_volts_shown(), "battery tap shows the voltage");
        CHECK(memcmp(&before, &S, sizeof S) == 0, "battery tap changes no setting");
        ST.now_ms += 1500; ui_draw(); CHECK(ui_batt_volts_shown(), "voltage still shown at 1.5 s");
        ST.now_ms += 600; ui_draw(); CHECK(!ui_batt_volts_shown(), "voltage gone after 2 s");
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
        S.decoder = DEC_SONDE; S.sonde_type = SONDE_RS41;
        ui_clear_decodes();
        ui_decode_line("RS41 S1234567 #4321");
        ui_decode_line("-37.81234 144.96321 12345m +5.1m/s");
        ui_decode_line("23.4km 271deg el 12.3  +1.2k");
        ui_full_redraw();
        CHECK(LUM(8, 100) < 200, "no fix yet: the panorama");
        ui_geo_set(-37.81234, 144.96321); ui_draw(); ppm("sonde_qr");
        /* version 2 (25 modules) at 5 px, 4-module quiet zone from x 6 */
        CHECK(LUM(8, 100) > 200 && LUM(8, 240) > 200, "quiet zone white");
        CHECK(LUM(28, 115) < 50 && LUM(28 + 37, 115 + 37) > 200 && LUM(28 + 12, 115 + 12) < 50, "top-left finder");
        static uint8_t before[LCD_H][LCD_W][3];
        memcpy(before, fb, sizeof fb);
        ui_geo_set(-37.81234, 144.96321); ui_draw();
        CHECK(!memcmp(before, fb, sizeof fb), "same position: nothing redrawn");
        ui_geo_set(-37.81300, 144.96400); ui_draw();
        int diff = 0;
        for (int y = 0; y < LCD_H; ++y) for (int x = 0; x < 175; ++x) diff += memcmp(before[y][x], fb[y][x], 3) != 0;
        CHECK(diff > 100, "new position: the QR code changes (%d px)", diff);
        CHECK(LUM(8, 100) > 200, "still the QR layout");
        ui_geo_set(0, 0); ui_draw();
        CHECK(LUM(28, 115) < 50, "0,0 ignored");
        S.decoder = DEC_HORUS; ui_draw();
        CHECK(LUM(8, 100) < 200, "another decoder: the panorama again");
        ui_geo_set(-34.72076, 138.69279); ui_draw(); ppm("horus_qr");
        CHECK(LUM(8, 100) > 200, "HORUS with a fix: QR");
        ui_geo_clear(); ui_draw();
        CHECK(LUM(8, 100) < 200, "cleared: the panorama");
        S.decoder = DEC_OFF; ui_clear_decodes(); ui_full_redraw();
        #undef LUM
    }
    {   /* WSPR/FT8/FT4: the audio scope first; a long press there shows a Pacific-centred
         * world map of the spots, a tap on it zooms in and out, a long press goes back */
        #define IS(x, y, c) (fb[y][x][0] == ((wm_color(c) >> 16) & 255) && fb[y][x][1] == ((wm_color(c) >> 8) & 255) && fb[y][x][2] == (wm_color(c) & 255))
        const int MY = 70 + 18;                          /* map top; 162 rows of map, then the strip */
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
        CHECK(!IS(193, MY + 136, WMC_HOME), "WSPR starts on the scope, not the map");
        holdxy_ms(240, MY + 30, 1000); ppm("wspr_map");
        CHECK(IS(193, MY + 136, WMC_HOME), "a long press on the scope shows the map");
        CHECK(wm_spots() == 6, "6 spots placed (%d)", wm_spots());
        /* x = lon (0..360 east) * 480/360, y = (80 - lat) * 162/140, points clear of grid labels */
        CHECK(IS(193, MY + 136, WMC_HOME), "home QF22 marked");
        CHECK(IS(313, MY + 110, WMC_SEA), "Pacific (-15, -125) is sea");
        CHECK(IS(177, MY + 121, WMC_LAND), "Australia (-25, 133) is land");
        CHECK(IS(24, MY + 67, WMC_LAND), "Sahara (22, 18) is land");
        CHECK(IS(474, MY + 32, WMC_LAND), "Britain (52.5, -4.5), at the right edge, is land");
        int paths = 0, widest = 0;
        for (int y = MY; y < MY + 162; ++y) {
            int n = 0;
            for (int x = 0; x < 480; ++x) n += IS(x, y, WMC_PATH);
            paths += n; if (n > widest) widest = n;
        }
        CHECK(paths > 300 && widest < 120, "great-circle paths drawn (%d px), none across the map (widest row %d)", paths, widest);
        uint32_t f0 = S.freq_hz;
        tapxy(205, MY + 133); ppm("wspr_zoom");
        CHECK(S.freq_hz == f0, "a tap on the map does not tune");
        CHECK(wm_zoomed() && !strcmp(wm_field(), "QF"), "a tap on QF zooms to it (%s)", wm_field());
        /* field QF: lon 140..160 (24 px/deg), lat -40..-30 (16.2 px/deg) */
        CHECK(IS(120, MY + 121, WMC_HOME), "home in the zoomed field");
        CHECK(IS(276, MY + 160, WMC_SEA), "Tasman Sea (-39.9, 151.5) is sea");
        int txt = 0;
        for (int y = MY + 50; y < MY + 75; ++y) for (int x = 270; x < 340; ++x) txt += IS(x, y, WMC_TEXT);
        CHECK(txt > 40, "VK2XYZ's call sign beside its dot (%d px)", txt);
        tapxy(205, MY + 133);
        CHECK(!wm_zoomed(), "a second tap: the world again");
        holdxy_ms(205, MY + 133, 1000);
        CHECK(!IS(193, MY + 136, WMC_HOME), "a long press on the map: the scope again");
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
        CHECK(IS(193, MY + 136, WMC_HOME), "FT8: a long press on the scope shows the map");
        S.decoder = DEC_OFF; ui_full_redraw();
        #undef IS
    }
    printf(fails ? "ui: FAILED\n" : "ui: OK (host/ui_*.ppm)\n");
    return fails;
}
