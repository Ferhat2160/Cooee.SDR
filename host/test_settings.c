/* settings: defaults, sanitize, FRAM round trip, blank/foreign/corrupt areas. */
#include "settings.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static uint8_t fram[32768];
static bool rd(uint16_t a, void *d, uint32_t n) { if (a + n > sizeof fram) return false; memcpy(d, fram + a, n); return true; }
static bool wr(uint16_t a, const void *s, uint32_t n) { if (a + n > sizeof fram) return false; memcpy(fram + a, s, n); return true; }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    settings_t s, t;
    printf("settings_t = %u bytes (area %u)\n", (unsigned)sizeof s, SET_FRAM_SIZE);
    memset(fram, 0xff, sizeof fram);
    CHECK(settings_load(&s, rd) == SET_BLANK, "blank FF");
    memset(fram, 0x00, sizeof fram);
    CHECK(settings_load(&s, rd) == SET_BLANK, "blank 00");
    CHECK(s.freq_hz == 774000u && s.mode == DM_AM, "defaults");
    {   /* a record from the 7-step table: its 100k (index 6) becomes index 8, 1k stays */
        settings_t o; settings_defaults(&o);
        CHECK(o.step_tab == 1, "defaults use the 9-step table");
        o.step_tab = 0; o.step_i = 6; settings_sanitize(&o);
        CHECK(o.step_i == 8 && o.step_tab == 1, "old 100k step -> index %d", o.step_i);
        o.step_tab = 0; o.step_i = 2; settings_sanitize(&o);
        CHECK(o.step_i == 2, "old 1k step -> index %d", o.step_i);
        o.step_i = 6; settings_sanitize(&o);
        CHECK(o.step_i == 6, "new 12.5k step stays (%d)", o.step_i);
    }
    settings_t d; settings_defaults(&d); t = d; settings_sanitize(&t);
    CHECK(memcmp(&d, &t, sizeof d) == 0, "defaults survive sanitize");

    s.freq_hz = 14074000u; s.mode = DM_USB; settings_mem(&s, 3)->used = 1; settings_mem(&s, 3)->freq_hz = 7074000u;
    strcpy(s.mycall, "VK3TR");
    CHECK(settings_save(&s, wr, rd), "save");
    CHECK(settings_load(&t, rd) == SET_LOADED && memcmp(&s, &t, sizeof s) == 0, "round trip");
    for (unsigned a = 0; a < SET_FRAM_ADDR; ++a) CHECK(fram[a] == 0, "wrote below the area at %u", a);

    fram[SET_FRAM_ADDR + 40] ^= 1;
    CHECK(settings_load(&t, rd) == SET_BAD_CRC && t.freq_hz == 774000u, "corrupt -> defaults");

    memset(fram, 0xff, sizeof fram); fram[SET_FRAM_ADDR + 700] = 0x12;     /* stock data there? */
    CHECK(settings_load(&t, rd) == SET_FOREIGN, "foreign data detected");

    s.mode = 99; s.volume = 200; s.zoom = 3; s.bw_lo[DM_USB] = 3000; s.bw_hi[DM_USB] = 100;
    settings_sanitize(&s);
    CHECK(s.mode == DM_AM && s.volume == 63 && s.zoom == 1 && s.bw_hi[DM_USB] > s.bw_lo[DM_USB], "sanitize");
    CHECK(settings_crc32("123456789", 9) == 0xCBF43926u, "crc32 check value");

    /* BAND memory pages 3 and 4: NAVTEX and BoM radiofax by default, USB */
    {
        settings_t m; settings_defaults(&m);
        CHECK(settings_mem(&m, 31)->used == 0 && settings_mem(&m, 32)->used && settings_mem(&m, 33)->freq_hz == 517000u && settings_mem(&m, 41)->freq_hz == 22375000u &&
              !settings_mem(&m, 42)->used, "page 3: NAVTEX");
        CHECK(settings_mem(&m, 48)->freq_hz == 2626100u && settings_mem(&m, 52)->freq_hz == 20467100u && settings_mem(&m, 53)->freq_hz == 5753100u &&
              settings_mem(&m, 57)->freq_hz == 18058100u && settings_mem(&m, 57)->mode == DM_USB && !settings_mem(&m, 58)->used, "page 4: VMC then VMW");
        CHECK(settings_mem_page(&m, 59, DEC_NAVTEX) == 5 && settings_mem(&m, 63)->freq_hz == 6313000u, "a page fill stops at the last cell");
        CHECK(settings_mem_page(&m, 0, DEC_FT8) == 0 && !settings_mem(&m, 0)->used, "no list: nothing written");
    }

    /* AM presets: broadcast by default, the AM tile swaps them and keeps each one's edges */
    settings_t a; settings_defaults(&a);
    CHECK(a.am_bc == 1 && a.bw_lo[DM_AM] == AM_BC_LO && a.bw_hi[DM_AM] == AM_BC_HI &&
          a.am_alt_lo == AM_HAM_LO && a.am_alt_hi == AM_HAM_HI, "AM defaults: broadcast 0..6000, amateur 100..3000 stored");
    settings_am_toggle(&a);
    CHECK(a.am_bc == 0 && a.bw_lo[DM_AM] == AM_HAM_LO && a.bw_hi[DM_AM] == AM_HAM_HI, "AM toggle -> amateur");
    a.bw_hi[DM_AM] = 2500;                                    /* FLT edit in the amateur preset */
    settings_am_toggle(&a);
    CHECK(a.am_bc == 1 && a.bw_hi[DM_AM] == AM_BC_HI && a.am_alt_hi == 2500, "AM toggle back keeps both presets' edges");

    /* AM memory recall picks the preset by width and leaves the other alone */
    {
        settings_t r; settings_defaults(&r);
        settings_am_toggle(&r);                               /* amateur active */
        settings_am_recall(&r, 0, 5000);
        CHECK(r.am_bc == 1 && r.bw_hi[DM_AM] == 5000 && r.am_alt_lo == AM_HAM_LO && r.am_alt_hi == AM_HAM_HI,
              "wide AM memory -> broadcast preset, amateur kept");
        settings_am_recall(&r, 200, 2500);
        CHECK(r.am_bc == 0 && r.bw_hi[DM_AM] == 2500 && r.am_alt_hi == 5000, "narrow AM memory -> amateur preset");
    }

    /* the bench record: presets present but both 0..4500 (a recalled old memory), M11 0..4500 */
    {
        typedef struct { uint32_t magic, version, len, crc; } hdr_t;
        settings_t o; settings_defaults(&o);
        o.am_bc = 1; o.bw_lo[DM_AM] = 0; o.bw_hi[DM_AM] = 4500; o.am_alt_lo = 0; o.am_alt_hi = 4500;
        *settings_mem(&o, 10) = (mem_cell_t){ .freq_hz = 774000u, .mode = DM_AM, .used = 1, .bw_lo = 0, .bw_hi = 4500 };
        uint32_t old_len = (uint32_t)offsetof(settings_t, am_fixed);
        memset(fram, 0xA5, sizeof fram);
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &o, old_len);
        hdr_t h = { SET_MAGIC, SET_VERSION, old_len, settings_crc32(&o, old_len) };
        memcpy(fram + SET_FRAM_ADDR, &h, sizeof h);
        settings_t l;
        CHECK(settings_load(&l, rd) == SET_LOADED, "bench record loads");
        CHECK(l.am_bc == 1 && l.bw_lo[DM_AM] == AM_BC_LO && l.bw_hi[DM_AM] == AM_BC_HI &&
              l.am_alt_lo == AM_HAM_LO && l.am_alt_hi == AM_HAM_HI && l.am_fixed == 1, "both AM presets repaired");
        CHECK(settings_mem(&l, 10)->bw_lo == 0 && settings_mem(&l, 10)->bw_hi == AM_BC_HI && settings_mem(&l, 33)->bw_hi == 2800, "AM memory 0..4500 -> 0..6000, others kept");
        /* once repaired and saved, a deliberate 0..4500 stays */
        l.bw_hi[DM_AM] = 4500; settings_mem(&l, 10)->bw_hi = 4500;
        hdr_t h2 = { SET_MAGIC, SET_VERSION, sizeof l, settings_crc32(&l, sizeof l) };
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &l, sizeof l); memcpy(fram + SET_FRAM_ADDR, &h2, sizeof h2);
        settings_t l2;
        CHECK(settings_load(&l2, rd) == SET_LOADED && l2.bw_hi[DM_AM] == 4500 && settings_mem(&l2, 10)->bw_hi == 4500, "repair runs once");
    }

    /* a record saved before the AM presets: shorter, AM at the old default 0..4500 */
    {
        typedef struct { uint32_t magic, version, len, crc; } hdr_t;
        settings_t o; settings_defaults(&o);
        o.bw_lo[DM_AM] = 0; o.bw_hi[DM_AM] = 4500; o.freq_hz = 774000u;
        uint32_t old_len = (uint32_t)offsetof(settings_t, am_bc);
        memset(fram, 0xA5, sizeof fram);                      /* garbage past the old record */
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &o, old_len);
        hdr_t h = { SET_MAGIC, SET_VERSION, old_len, settings_crc32(&o, old_len) };
        memcpy(fram + SET_FRAM_ADDR, &h, sizeof h);
        CHECK(settings_load(&t, rd) == SET_LOADED, "old record loads");
        CHECK(t.am_bc == 1 && t.bw_hi[DM_AM] == AM_BC_HI && t.am_alt_lo == AM_HAM_LO && t.am_alt_hi == AM_HAM_HI,
              "old record: AM presets from defaults, 0..4500 widened to 6000 (got bc %u, %d..%d, alt %d..%d)",
              t.am_bc, t.bw_lo[DM_AM], t.bw_hi[DM_AM], t.am_alt_lo, t.am_alt_hi);
        o.bw_hi[DM_AM] = 3800;                                /* the owner's own width stays */
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &o, old_len);
        h.crc = settings_crc32(&o, old_len); memcpy(fram + SET_FRAM_ADDR, &h, sizeof h);
        CHECK(settings_load(&t, rd) == SET_LOADED && t.bw_hi[DM_AM] == 3800, "old record: a chosen AM width is kept");
    }
    /* a record saved before 64 memories (50 cells): its cells load, the 14 new ones are empty */
    {
        typedef struct { uint32_t magic, version, len, crc; } hdr_t;
        settings_t o; settings_defaults(&o);
        for (unsigned i = 50; i < SET_NMEM; ++i) memset(settings_mem(&o, i), 0, sizeof(mem_cell_t));
        *settings_mem(&o, 49) = (mem_cell_t){ .freq_hz = 18058100u, .mode = DM_USB, .used = 1, .bw_lo = 100, .bw_hi = 2800 };
        o.am_fixed = 1; o.invert = 1;
        uint32_t old_len = (uint32_t)offsetof(settings_t, mem_b);
        CHECK(old_len >= offsetof(settings_t, invert) + 1, "mem_b after every older field");
        memset(fram, 0xA5, sizeof fram);
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &o, old_len);
        hdr_t h = { SET_MAGIC, SET_VERSION, old_len, settings_crc32(&o, old_len) };
        memcpy(fram + SET_FRAM_ADDR, &h, sizeof h);
        CHECK(settings_load(&t, rd) == SET_LOADED, "50-memory record loads");
        int used_b = 0; for (unsigned i = 50; i < SET_NMEM; ++i) used_b += settings_mem(&t, i)->used;
        CHECK(settings_mem(&t, 49)->used && settings_mem(&t, 49)->freq_hz == 18058100u && t.invert == 1 && used_b == 0,
              "50-memory record: M50 and later fields kept, M51..M64 empty (%d used)", used_b);
        settings_mem(&t, 63)->used = 1; settings_mem(&t, 63)->freq_hz = 145000000u;
        CHECK(settings_save(&t, wr, rd), "save with 64 memories");
        settings_t u; CHECK(settings_load(&u, rd) == SET_LOADED && settings_mem(&u, 63)->used && settings_mem(&u, 63)->freq_hz == 145000000u,
                            "M64 round trip");
        CHECK(settings_mem(&u, 64) == NULL, "no cell 65");
    }
    {   /* Manual gain: a record saved before it, whole length with zero padding where man_gain sits,
         * loads the old fixed +20 dB, not 0 dB; one saved with -45 dB keeps it */
        typedef struct { uint32_t magic, version, len, crc; } hdr_t;
        settings_t o; settings_defaults(&o);
        o.man_gain = 0; o.man_gain_ok = 0; o.touch_filter = 2;
        memset(fram, 0xA5, sizeof fram);
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &o, sizeof o);
        hdr_t h = { SET_MAGIC, SET_VERSION, (uint32_t)sizeof o, settings_crc32(&o, sizeof o) };
        memcpy(fram + SET_FRAM_ADDR, &h, sizeof h);
        CHECK(settings_load(&t, rd) == SET_LOADED && t.man_gain == 20 && t.man_gain_ok == 1 && t.touch_filter == 2,
              "record from before Manual gain: +20 dB (%d), later fields kept", t.man_gain);
        t.man_gain = -45;
        CHECK(settings_save(&t, wr, rd), "save with Manual gain");
        settings_t u; CHECK(settings_load(&u, rd) == SET_LOADED && u.man_gain == -45, "Manual gain -45 dB round trip (%d)", u.man_gain);
        u.man_gain = -100; settings_sanitize(&u); CHECK(u.man_gain == 20, "Manual gain out of range -> +20 (%d)", u.man_gain);
    }
    {   /* ISM channel: a record from before it (zeros where ism_bw sits) loads +-20 kHz; +-40 kHz and
         * +-10 kHz saved stay */
        typedef struct { uint32_t magic, version, len, crc; } hdr_t;
        settings_t o; settings_defaults(&o);
        CHECK(o.ism_bw == 1 && o.ism_bw_ok == 1, "ISM channel default +-20 kHz");
        o.ism_bw = 0; o.ism_bw_ok = 0;
        memset(fram, 0xA5, sizeof fram);
        memcpy(fram + SET_FRAM_ADDR + sizeof(hdr_t), &o, sizeof o);
        hdr_t h = { SET_MAGIC, SET_VERSION, (uint32_t)sizeof o, settings_crc32(&o, sizeof o) };
        memcpy(fram + SET_FRAM_ADDR, &h, sizeof h);
        CHECK(settings_load(&t, rd) == SET_LOADED && t.ism_bw == 1 && t.ism_bw_ok == 1, "record from before the ISM channel: +-20 kHz (%d)", t.ism_bw);
        for (int v = 0; v <= 2; v += 2) {
            t.ism_bw = (uint8_t)v;
            CHECK(settings_save(&t, wr, rd), "save with ISM channel");
            settings_t u; CHECK(settings_load(&u, rd) == SET_LOADED && u.ism_bw == v, "ISM channel %d round trip (%d)", v, u.ism_bw);
        }
        t.ism_bw = 7; settings_sanitize(&t); CHECK(t.ism_bw == 1, "ISM channel out of range -> +-20 kHz (%d)", t.ism_bw);
    }
    {   /* touch calibration: a record from before it (zeros in its place) means no correction */
        settings_t o; settings_defaults(&o);
        CHECK(o.tc_kx == 4096 && o.tc_ky == 4096 && o.tc_ox == 0 && o.tc_oy == 0, "touch: defaults no correction");
        o.tc_kx = o.tc_ky = o.tc_ox = o.tc_oy = 0; settings_sanitize(&o);
        CHECK(o.tc_kx == 4096 && o.tc_ky == 4096 && o.tc_ox == 0 && o.tc_oy == 0, "touch: zeros (an older record) -> no correction");
        o.tc_kx = -4300; o.tc_ox = 495; o.tc_ky = 9000; o.tc_oy = 12; settings_sanitize(&o);
        CHECK(o.tc_kx == -4300 && o.tc_ox == 495 && o.tc_ky == 4096 && o.tc_oy == 0, "touch: a mirrored axis kept, a scale of 2.2 refused");
    }
    printf(fails ? "settings: FAILED\n" : "settings: OK\n");
    return fails;
}
