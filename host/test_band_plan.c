/* test_band_plan.c — decoder presets: this band, nearest band, 20 m, stay. */
#include "band_plan.h"
#include "settings.h"
#include <stdio.h>

static int fails;
static void chk(const char *what, int dec, uint32_t cur, uint8_t mode0, uint32_t want_hz, int want_mode)
{
    uint32_t hz; uint8_t mode = mode0;
    band_plan_preset(dec, cur, &hz, &mode);
    int ok = hz == want_hz && mode == want_mode;
    printf("  %s  %-34s %10lu -> %10lu mode %d%s\n", ok ? "ok  " : "FAIL", what, (unsigned long)cur,
           (unsigned long)hz, mode, ok ? "" : " (unexpected)");
    if (!ok) fails++;
}

int main(void)
{
    /* 1. the decoder's frequency in the current band */
    chk("FT8 on 40 m",               DEC_FT8,  7083000u,   DM_AM,  7074000u,   DM_USB);
    chk("FT8 on 6 m",                DEC_FT8,  50150000u,  DM_USB, 50313000u,  DM_USB);
    chk("WSPR on 20 m",              DEC_WSPR, 14200000u,  DM_LSB, 14095600u,  DM_USB);
    chk("CW on 30 m",                DEC_CW,   10130000u,  DM_USB, 10116000u,  DM_CW);
    chk("RTTY on 15 m",              DEC_RTTY, 21300000u,  DM_USB, 21085000u,  DM_LSB);
    chk("SSTV on 2 m (ISS)",         DEC_SSTV, 146500000u, DM_USB, 145800000u, DM_NFM);
    /* 2. nearest band */
    chk("FT8 from 7.4 MHz (SW BC)",  DEC_FT8,  7400000u,   DM_AM,  7074000u,   DM_USB);
    chk("FT8 from 100 MHz (FM BC)",  DEC_FT8,  100000000u, DM_WFM, 144174000u, DM_USB);
    chk("FT8 from 600 kHz (MW BC)",  DEC_FT8,  600000u,    DM_AM,  1840000u,   DM_USB);
    chk("CW from 13.9 MHz",          DEC_CW,   13900000u,  DM_AM,  14060000u,  DM_CW);
    /* 3. 20 m when neither the current nor the nearest band has one */
    chk("SSTV on 6 m -> 20 m",       DEC_SSTV, 50150000u,  DM_USB, 14230000u,  DM_USB);
    chk("RTTY on 2 m -> 20 m",       DEC_RTTY, 145000000u, DM_NFM, 14085000u,  DM_LSB);
    chk("FT4 on 160 m -> 20 m",      DEC_FT4,  1850000u,   DM_LSB, 14080000u,  DM_USB);
    chk("WSPR on 60 m (AU: no slot)", DEC_WSPR, 5360000u,   DM_USB, 14095600u,  DM_USB);
    /* single-channel services */
    chk("APRS from HF",              DEC_APRS, 7074000u,   DM_USB, 145175000u, DM_NFM);
    chk("AIS",                       DEC_AIS,  145175000u, DM_NFM, 162000000u, DM_NFM);
    chk("MESH",                      DEC_MESH, 14074000u,  DM_USB, 919875000u, DM_NFM);
    chk("HORUS",                     DEC_HORUS, 403000000u, DM_NFM, 434198500u, DM_USB);
    /* stay */
    chk("SONDE in 400-406 stays",    DEC_SONDE, 403250000u, DM_USB, 403250000u, DM_NFM);
    chk("SONDE from HF -> 401.5",    DEC_SONDE, 14074000u,  DM_USB, 401500000u, DM_NFM);
    chk("SONDE from 70 cm -> 401.5", DEC_SONDE, 434198500u, DM_USB, 401500000u, DM_NFM);
    chk("POCSAG -> 450.375",         DEC_POCSAG, 148812500u, DM_AM, 450375000u, DM_NFM);
    chk("POCSAG from HF -> 450.375", DEC_POCSAG, 7074000u,  DM_USB, 450375000u, DM_NFM);
    chk("OFF stays, mode kept",      DEC_OFF,  7074000u,   DM_USB, 7074000u,   DM_USB);

    const band_t *b = band_of(14074000u);
    if (!b || b->lo_hz != 14000000u) { printf("  FAIL band_of 20 m\n"); fails++; }
    if (band_of(100000000u)) { printf("  FAIL band_of FM broadcast\n"); fails++; }
    printf(fails ? "band_plan: FAILED\n" : "band_plan: all passed\n");
    return fails != 0;
}
