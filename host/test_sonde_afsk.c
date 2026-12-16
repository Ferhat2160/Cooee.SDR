/* test_sonde_afsk.c — iMet-4 and SRS-C50 radiosonde decoders: synthetic frames,
 * AFSK -> FM at 160 kHz with a carrier offset and noise (CNR in 12.5 kHz), through
 * the radio's front end (dsp/sonde_iq.c, -> 32 kHz); checks every decoded frame.
 *   ./test_sonde_afsk          all cases
 *   ./test_sonde_afsk quick    fewer seeds
 */
#include "imet_rx.h"
#include "c50_rx.h"
#include "sonde_iq.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS 160000.0
#define AMP 8000.0
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static uint32_t rng = 1;
static double urand(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (rng + 0.5) / 4294967296.0; }
static double gauss(void) { return sqrt(-2 * log(urand())) * cos(2 * M_PI * urand()); }

/* -------- modulator: bytes 8N1 -> AFSK audio -> FM (deviation dev Hz per unit) */
typedef struct { int16_t *iq; size_t n, cap; double ph, aph, tb; } mod_t;   /* iq: 160 kHz, Q then I (SAI order) */
static int16_t clip16(double v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)lrint(v); }
static void put(mod_t *m, double audio_hz, double off_hz, double nsig)
{
    if (m->n == m->cap) { m->cap = m->cap ? 2 * m->cap : 65536; m->iq = realloc(m->iq, m->cap * 4); }
    m->ph += 2 * M_PI * (audio_hz + off_hz) / FS;
    m->iq[2 * m->n]     = clip16(AMP * sin(m->ph) + nsig * gauss());
    m->iq[2 * m->n + 1] = clip16(AMP * cos(m->ph) + nsig * gauss());
    m->n++;
}
static double sigma_for(double cnr_db)
{
    if (cnr_db > 200) return 0.0;
    return sqrt(AMP * AMP / pow(10.0, cnr_db / 10.0) * FS / 12500.0 / 2.0);
}
/* the radio's front end: 160 kHz -> 32 kHz complex (malloc'd, *n samples) */
static int16_t *front_end(const mod_t *m, size_t *n)
{
    static sonde_iq_t sq; static sonde_iq_sample_t ring[SONDE_IQ_RING_DEFAULT];
    sonde_iq_init(&sq, ring, SONDE_IQ_RING_DEFAULT); sonde_iq_set_shift(&sq, 0.0f); sonde_iq_enable(&sq, 1);
    int16_t *o = malloc((m->n / 5 + 16) * 4); size_t k = 0;
    for (size_t i = 0; i < m->n; i += 1000) {
        size_t c = m->n - i < 1000 ? m->n - i : 1000;
        sonde_iq_process(&sq, m->iq + 2 * i, c);
        k += sonde_iq_read(&sq, (sonde_iq_sample_t *)(o + 2 * k), m->n / 5 + 16 - k);
    }
    *n = k; return o;
}
/* one bit of AFSK: tone f, FM deviation 'dev' (Hz) of the audio sine */
static void bit(mod_t *m, double baud, double f, double dev, double off, double nsig)
{
    m->tb += FS / baud;
    while (m->tb >= 1.0) { m->tb -= 1.0; m->aph += 2 * M_PI * f / FS; put(m, dev * sin(m->aph), off, nsig); }
}
static void bytes(mod_t *m, const uint8_t *b, size_t n, double baud, double fm, double fsp, double dev, double off, double nsig)
{
    for (size_t i = 0; i < n; ++i) {
        bit(m, baud, fsp, dev, off, nsig);
        for (int k = 0; k < 8; ++k) bit(m, baud, (b[i] >> k & 1) ? fm : fsp, dev, off, nsig);
        bit(m, baud, fm, dev, off, nsig);
    }
}
static void idle(mod_t *m, int nbits, double baud, double fm, double dev, double off, double nsig)
{
    for (int i = 0; i < nbits; ++i) bit(m, baud, fm, dev, off, nsig);
}
static void silence(mod_t *m, int ns, double nsig) { for (int i = 0; i < ns; ++i) put(m, 0, 0, nsig); }

/* ---------------------------------------------------------------- iMet */
static void le16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void lef(uint8_t *p, float f) { uint32_t v; memcpy(&v, &f, 4); for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> 8 * i); }
static size_t imet_ptu(uint8_t *p, unsigned fr)
{
    p[0] = 1; p[1] = 1; le16(p + 2, fr);
    unsigned P = 85012; p[4] = (uint8_t)P; p[5] = (uint8_t)(P >> 8); p[6] = (uint8_t)(P >> 16);
    le16(p + 7, (unsigned)(uint16_t)(int16_t)-1234); le16(p + 9, 5678); p[11] = 58;
    uint16_t c = imet_crc16(p, 12); p[12] = (uint8_t)(c >> 8); p[13] = (uint8_t)c;
    return 14;
}
/* iMet-4 extended PTU: the PTU fields + three internal temperatures */
static size_t imet_eptu(uint8_t *p, unsigned fr)
{
    imet_ptu(p, fr);
    p[1] = 4;
    le16(p + 12, 2880); le16(p + 14, 2880); le16(p + 16, 2723);
    uint16_t c = imet_crc16(p, 18); p[18] = (uint8_t)(c >> 8); p[19] = (uint8_t)c;
    return 20;
}
static int g_imet4;                     /* iMet-4 order (GPS, then ePTU); frames 0..4 without a fix */
static size_t imet_gps(uint8_t *p, float lat, float lon, int alt, int s)
{
    p[0] = 1; p[1] = 2; lef(p + 2, lat); lef(p + 6, lon); le16(p + 10, (unsigned)(alt + 5000));
    p[12] = g_imet4 && alt < 1000 + 5 * 5 ? 0 : 9;
    p[13] = 12; p[14] = 34; p[15] = (uint8_t)s;
    uint16_t c = imet_crc16(p, 16); p[16] = (uint8_t)(c >> 8); p[17] = (uint8_t)c;
    return 18;
}

typedef struct { int n, ptu, nofix; } icol_t;
static void on_imet(const imet_frame_t *f, void *u)
{
    icol_t *c = u; c->n++;
    int k = (int)lrintf((f->alt_m - 1000) / 5);       /* the frame index the altitude says */
    CHECK(k >= 0 && k < 100 && fabsf(f->alt_m - (1000 + 5 * k)) < 0.01f, "iMet alt %f", f->alt_m);
    CHECK(fabs(f->lat + 37.81234) < 1e-5 && fabs(f->lon - 144.96321) < 1e-5, "iMet position %f %f", f->lat, f->lon);
    bool nofix = g_imet4 && k < 5;
    CHECK(f->hour == 12 && f->min == 34 && f->sec == k % 60 && f->sats == (nofix ? 0 : 9) && f->fix == !nofix, "iMet time/sats/fix");
    c->nofix += !f->fix;
    if (f->have_ptu) {
        c->ptu++;
        CHECK(f->frame == 100 + k && fabsf(f->temp_c + 12.34f) < 1e-3f && fabsf(f->rh - 56.78f) < 1e-3f &&
              fabsf(f->press_hpa - 850.12f) < 1e-2f && fabsf(f->batt_v - 5.8f) < 1e-3f,
              "iMet PTU (frame %u for %d, T %.2f U %.2f P %.2f)", f->frame, k, f->temp_c, f->rh, f->press_hpa);
    }
    CHECK(f->climb == 0 || fabsf(f->climb - 5.0f) < 0.01f, "iMet climb %f", f->climb);
    CHECK(f->fix || f->climb == 0, "iMet climb without a fix");
}

static int imet_case(double off, double cnr, int nfr, uint32_t seed, int verbose)
{
    rng = seed; double nsig = sigma_for(cnr);
    mod_t m = { 0 };
    silence(&m, 8000, nsig);
    for (int k = 0; k < nfr; ++k) {
        uint8_t b[64]; size_t n;
        if (g_imet4) {
            n = imet_gps(b, -37.81234f, 144.96321f, 1000 + 5 * k, k % 60);
            n += imet_eptu(b + n, 100 + k);
        } else {
            n = imet_ptu(b, 100 + k);
            n += imet_gps(b + n, -37.81234f, 144.96321f, 1000 + 5 * k, k % 60);
        }
        idle(&m, 30, 1200, 1200, 4000, off, nsig);
        bytes(&m, b, n, 1200, 1200, 2200, 4000, off, nsig);
        idle(&m, 1200 - 30 - (int)n * 10, 1200, 1200, 4000, off, nsig);          /* 1 s per frame */
    }
    icol_t c = { 0 };
    size_t n32; int16_t *iq = front_end(&m, &n32);
    imet_rx_t *rx = imet_rx_create(32000.0f, on_imet, &c);
    imet_rx_process(rx, iq, n32);
    if (verbose) {
        imet_stats_t st; imet_rx_get_stats(rx, &st);
        printf("  iMet%s off %+5.0f Hz CNR %4.0f dB: %2d/%d frames (%d with PTU, %d no fix), bytes %u ferr %u crcfail %u\n",
               g_imet4 ? "-4" : "", off, cnr, c.n, nfr, c.ptu, c.nofix, st.bytes, st.framing_errors, st.crc_fail);
    }
    imet_rx_destroy(rx); free(m.iq); free(iq);
    return c.n;
}

/* ---------------------------------------------------------------- C50 */
static size_t c50_pkt(uint8_t *p, uint8_t id, uint32_t v)
{
    p[0] = 0x00; p[1] = 0xFF; p[2] = id; p[3] = (uint8_t)(v >> 24); p[4] = (uint8_t)(v >> 16); p[5] = (uint8_t)(v >> 8); p[6] = (uint8_t)v;
    uint16_t c = c50_check(p + 2); p[7] = (uint8_t)(c >> 8); p[8] = (uint8_t)c;
    return 9;
}
static uint32_t fbits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }

typedef struct { int n; } ccol_t;
static void on_c50(const c50_frame_t *f, void *u)
{
    ccol_t *c = u; c->n++;
    int k = (int)lrintf((f->alt_m - 2061.2f) / 6.0f);
    CHECK(k >= 0 && k < 100 && fabsf(f->alt_m - (2061.2f + 6.0f * k)) < 0.05f, "C50 alt %f", f->alt_m);
    CHECK(!f->have_serial || f->serial == 12345, "C50 serial");
    CHECK(!f->have_pos || (fabs(f->lat - (46 + 56.59787 / 60)) < 1e-6 && fabs(f->lon - (6 + 43.11199 / 60)) < 1e-6),
          "C50 position %f %f", f->lat, f->lon);
    CHECK(!f->have_date || (f->day == 14 && f->month == 12 && f->year == 2026), "C50 date");
    CHECK(!f->have_time || (f->hour == 12 && f->min == 34 && f->sec == k), "C50 time %02d:%02d:%02d for %d", f->hour, f->min, f->sec, k);
    CHECK(!f->have_temp || fabsf(f->temp_c + 21.5f) < 1e-4f, "C50 T");
    CHECK(!f->have_rh || fabsf(f->rh - 43.25f) < 1e-4f, "C50 RH");
    CHECK(f->climb == 0 || fabsf(f->climb - 6.0f) < 0.1f, "C50 climb %f", f->climb);
    if (f->have_pos && f->have_serial && f->have_time && f->have_temp && f->have_rh) c->n += 1000;   /* complete */
}

static int c50_case(double off, double cnr, int nfr, uint32_t seed, int verbose)
{
    rng = seed; double nsig = sigma_for(cnr);
    mod_t m = { 0 };
    silence(&m, 8000, nsig);
    for (int k = 0; k < nfr; ++k) {
        uint8_t b[128]; size_t n = 0;
        n += c50_pkt(b + n, 0x64, 12345);
        n += c50_pkt(b + n, 0x14, 141226);                         /* 14 Dec 2026 */
        n += c50_pkt(b + n, 0x15, 123400 + (uint32_t)k);
        n += c50_pkt(b + n, 0x16, 4656597870u / 10u);              /* 46 deg 56.59787 min */
        n += c50_pkt(b + n, 0x17, 643111990u / 10u);               /* 6 deg 43.11199 min */
        n += c50_pkt(b + n, 0x03, fbits(-21.5f));
        n += c50_pkt(b + n, 0x10, fbits(43.25f));
        n += c50_pkt(b + n, 0x18, 20612 + 60 * (uint32_t)k);       /* dm, +6 m/s */
        idle(&m, 40, 2400, 3000, 3500, off, nsig);
        bytes(&m, b, n, 2400, 3000, 4800, 3500, off, nsig);
        idle(&m, 2400 - 40 - (int)n * 10, 2400, 3000, 3500, off, nsig);
    }
    ccol_t c = { 0 };
    size_t n32; int16_t *iq = front_end(&m, &n32);
    c50_rx_t *rx = c50_rx_create(32000.0f, on_c50, &c);
    c50_rx_process(rx, iq, n32);
    if (verbose) {
        c50_stats_t st; c50_rx_get_stats(rx, &st);
        printf("  C50  off %+5.0f Hz CNR %4.0f dB: %2d/%d frames (%d complete), bytes %u ferr %u packets %u checkfail %u\n",
               off, cnr, c.n % 1000, nfr, c.n / 1000, st.bytes, st.framing_errors, st.packets, st.check_fail);
    }
    c50_rx_destroy(rx); free(m.iq); free(iq);
    return c.n % 1000;
}

static int noise_only(int which)
{
    rng = 7; mod_t m = { 0 };
    silence(&m, (int)FS * 60, sigma_for(0));
    size_t n32; int16_t *iq = front_end(&m, &n32);
    int n = 0;
    if (which == 0) { icol_t c = { 0 }; imet_rx_t *rx = imet_rx_create(32000.0f, on_imet, &c); imet_rx_process(rx, iq, n32); n = c.n; imet_rx_destroy(rx); }
    else { ccol_t c = { 0 }; c50_rx_t *rx = c50_rx_create(32000.0f, on_c50, &c); c50_rx_process(rx, iq, n32); n = c.n; c50_rx_destroy(rx); }
    free(m.iq); free(iq);
    return n;
}

int main(int argc, char **argv)
{
    int quick = argc > 1 && !strcmp(argv[1], "quick");
    int n;
    n = imet_case(0, 300, 20, 1, 1);      CHECK(n == 20, "iMet clean: %d/20", n);
    n = imet_case(+4000, 300, 20, 2, 1);  CHECK(n == 20, "iMet +4 kHz: %d/20", n);
    n = imet_case(-4000, 300, 20, 2, 1);  CHECK(n == 20, "iMet -4 kHz: %d/20", n);
    g_imet4 = 1;                          /* GPS before ePTU, the first 5 frames without a fix */
    n = imet_case(0, 300, 20, 3, 1);      CHECK(n == 20, "iMet-4 clean: %d/20", n);
    n = imet_case(+3000, 300, 20, 4, 1);  CHECK(n == 20, "iMet-4 +3 kHz: %d/20", n);
    g_imet4 = 0;
    n = c50_case(0, 300, 20, 1, 1);       CHECK(n == 20, "C50 clean: %d/20", n);
    n = c50_case(+3000, 300, 20, 2, 1);   CHECK(n == 20, "C50 +3 kHz: %d/20", n);
    n = c50_case(-3000, 300, 20, 2, 1);   CHECK(n == 20, "C50 -3 kHz: %d/20", n);
    /* sensitivity: frames decoded vs CNR (12.5 kHz) */
    static const double cnrs[] = { 20, 16, 14, 12, 10, 8 };
    int ncnr = quick ? 3 : 6;
    for (int i = 0; i < ncnr; ++i) {
        int ni = 0, nc = 0, tot = 0;
        for (uint32_t sd = 10; sd < (quick ? 11u : 13u); ++sd) {
            ni += imet_case(1000, cnrs[i], 20, sd, 0); nc += c50_case(1000, cnrs[i], 20, sd, 0); tot += 20;
        }
        printf("  CNR %4.0f dB: iMet %3.0f%%  C50 %3.0f%%\n", cnrs[i], 100.0 * ni / tot, 100.0 * nc / tot);
        if (cnrs[i] >= 16) { CHECK(ni == tot, "iMet at %.0f dB: %d/%d", cnrs[i], ni, tot); CHECK(nc == tot, "C50 at %.0f dB: %d/%d", cnrs[i], nc, tot); }
    }
    n = noise_only(0); CHECK(n == 0, "iMet on noise: %d frames", n);
    n = noise_only(1); CHECK(n == 0, "C50 on noise: %d frames", n);
    printf("sonde_afsk: %s\n", fails ? "FAILED" : "OK");
    return fails != 0;
}
