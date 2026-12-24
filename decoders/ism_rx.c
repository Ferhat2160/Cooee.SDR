/* ism_rx.c — see ism_rx.h. Written by DL8LDN for Cooee SDR (issue #16). The protocol layouts
 * follow rtl_433 (GPL-2.0-or-later, merbanan/rtl_433: nexus.c, prologue.c, acurite.c, oregon_scientific.c,
 * fineoffset.c); the code is written for this receiver. */
#include "ism_rx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define WIDE_FS     160000
#define MAXP        640                   /* pulses kept per packet */
#define END_US      15000u                /* a gap this long ends the packet */
#define MAXMARK_US  12000u                /* a carrier on longer than this is not OOK */
#define MINMARK_SMP 3                     /* shorter blips are dropped (94 us at 32 kHz) */
#define MAXROWS     40

typedef struct { uint32_t mu[MAXP], su[MAXP]; int n; } train_t;   /* microseconds; su[n-1] = the end gap */

struct ism_rx {
    float fs;
    ism_cb_t cb; void *user;
    /* envelope + slicer */
    float y, lo, peak;
    float bw, a, zr, zi, acc; int k;        /* the wide path */
    bool  hi;                             /* inside a pulse */
    uint32_t t;                           /* sample counter */
    uint32_t t_rise, t_fall;
    /* the train */
    uint16_t mk[MAXP], sp[MAXP];          /* samples */
    int n;
    bool open;                            /* a train is in progress (pulses, or waiting for the first space to end) */
    ism_stats_t st;
    train_t tr;                           /* heap, while the decoder runs */
    uint32_t ms[MAXP], ss[MAXP];          /* analysis scratch */
};

uint8_t ism_crc8(const uint8_t *m, unsigned n, uint8_t poly, uint8_t init)
{
    uint8_t r = init;
    for (unsigned i = 0; i < n; ++i) {
        r ^= m[i];
        for (int b = 0; b < 8; ++b) r = (uint8_t)((r & 0x80) ? (r << 1) ^ poly : (r << 1));
    }
    return r;
}

ism_rx_t *ism_rx_create(float fs, ism_cb_t cb, void *user)
{
    ism_rx_t *rx = calloc(1, sizeof *rx);
    if (!rx) return NULL;
    rx->fs = fs; rx->cb = cb; rx->user = user;
    ism_rx_reset(rx);
    return rx;
}
void ism_rx_destroy(ism_rx_t *rx) { free(rx); }

void ism_rx_reset(ism_rx_t *rx)
{
    rx->zr = rx->zi = rx->acc = 0; rx->k = 0;
    rx->y = 0; rx->lo = 0; rx->peak = 0; rx->hi = false; rx->t = 0; rx->n = 0; rx->open = false;
    memset(&rx->st, 0, sizeof rx->st);
}
bool ism_rx_busy(const ism_rx_t *rx) { return rx->open; }
void ism_rx_get_stats(const ism_rx_t *rx, ism_stats_t *st) { *st = rx->st; st->noise = rx->lo; st->peak = rx->peak; }

size_t ism_line_key(const char *line, char *key, size_t n)
{
    const char *p = strstr(line, " id ");
    if (!p) return 0;
    p += 4;
    while (*p && *p != ' ') ++p;                        /* the id */
    if (p[0] == ' ' && (strncmp(p + 1, "ch", 2) == 0 || strncmp(p + 1, "key ", 4) == 0)) {
        p += 1;
        if (*p == 'k') p += 4;
        while (*p && *p != ' ') ++p;                    /* chN, or key K */
    }
    size_t k = (size_t)(p - line) + 1;
    if (k >= n) return 0;
    memcpy(key, line, k - 1); key[k - 1] = ' '; key[k] = 0;
    return k;
}

/* ---------------------------------------------------------------- decoders */
typedef struct { int a, b; } row_t;                               /* pulses a .. b-1 */

static int split_rows(const train_t *tr, uint32_t gap_us, row_t *rows)
{
    int nr = 0, a = 0;
    for (int i = 0; i < tr->n && nr < MAXROWS; ++i)
        if (tr->su[i] > gap_us || i == tr->n - 1) { rows[nr].a = a; rows[nr].b = i + 1; ++nr; a = i + 1; }
    return nr;
}

static int ppm_bits(const train_t *tr, row_t r, uint32_t split_us, uint8_t *out, int maxbits)   /* a bit per gap; the last pulse ends the row */
{
    int nb = 0;
    memset(out, 0, (size_t)(maxbits + 7) / 8);
    for (int i = r.a; i < r.b - 1 && nb < maxbits; ++i, ++nb)
        if (tr->su[i] > split_us) out[nb >> 3] |= (uint8_t)(0x80 >> (nb & 7));
    return nb;
}
static int pwm_bits(const train_t *tr, row_t r, uint32_t split_us, uint8_t *out, int maxbits)   /* a bit per pulse */
{
    int nb = 0;
    memset(out, 0, (size_t)(maxbits + 7) / 8);
    for (int i = r.a; i < r.b && nb < maxbits; ++i, ++nb)
        if (tr->mu[i] > split_us) out[nb >> 3] |= (uint8_t)(0x80 >> (nb & 7));
    return nb;
}
static bool marks_below(const train_t *tr, row_t r, uint32_t lim)
{
    for (int i = r.a; i < r.b; ++i) if (tr->mu[i] > lim) return false;
    return true;
}

/* Nexus: 36 bits (id 8, flags 4, temp 12, const 1111, humidity 8), PPM: a pulse of ~500 us, a gap of
 * ~1000 us (0) or ~2000 us (1), sync gap ~4000 us, the row sent about 12 times: three equal rows */
static bool dec_nexus(const train_t *tr, char *out, size_t on)
{
    row_t rows[MAXROWS]; uint8_t bits[MAXROWS][8];
    int nr = split_rows(tr, 3000, rows), nb[MAXROWS], good = -1;
    for (int k = 0; k < nr; ++k) nb[k] = ppm_bits(tr, rows[k], 1500, bits[k], 64);
    for (int k = 0; k < nr && good < 0; ++k) {
        if (nb[k] != 36 && nb[k] != 37) continue;
        if (!marks_below(tr, rows[k], 1000)) continue;
        int same = 0;
        for (int j = 0; j < nr; ++j) if ((nb[j] == 36 || nb[j] == 37) && !memcmp(bits[j], bits[k], 4) && (bits[j][4] & 0xf0) == (bits[k][4] & 0xf0)) ++same;
        if (same >= 3) good = k;
    }
    if (good < 0) return false;
    const uint8_t *b = bits[good];
    if ((b[3] & 0xf0) != 0xf0) return false;
    if ((b[0] == 0 && b[2] == 0 && b[3] == 0) || (b[0] == 0xff && b[2] == 0xff && b[3] == 0xff)) return false;
    if ((b[1] & 0x30) == 0x30) return false;
    uint8_t ci[5] = { b[0], b[1], b[2], (uint8_t)(b[3] & 0xf0), (uint8_t)(((b[3] & 0x0f) << 4) | ((b[4] & 0xf0) >> 4)) };
    if (ism_crc8(ci, 5, 0x31, 0x6c) == 0) return false;            /* the Rubicson family, not Nexus */
    int id = b[0], battery = b[1] & 0x80, test = b[1] & 0x40, ch = ((b[1] & 0x30) >> 4) + 1;
    int raw = (int16_t)(uint16_t)((b[1] << 12) | (b[2] << 4));
    int t10 = raw >> 4;                                             /* tenths of a degree, signed */
    int hum = ((b[3] & 0x0f) << 4) | (b[4] >> 4);
    if (hum != 0 && hum > 100) return false;
    int ta = t10 < 0 ? -t10 : t10;
    if (hum == 0) snprintf(out, on, "Nexus-T id %d ch%d %s%d.%d C%s%s", id, ch, t10 < 0 ? "-" : "", ta / 10, ta % 10, battery ? "" : " BAT LOW", test ? " TEST" : "");
    else snprintf(out, on, "Nexus-TH id %d ch%d %s%d.%d C %d %%%s%s", id, ch, t10 < 0 ? "-" : "", ta / 10, ta % 10, hum, battery ? "" : " BAT LOW", test ? " TEST" : "");
    return true;
}

/* Fine Offset WH2 (also Telldus, ClimeMET): PWM, pulse ~544 us (0) / ~1524 us (1), gap ~1036 us, 48 bits:
 * 0xFF, then [type 4 | id 8 | temp 12 signed magnitude (0.1 C) | humidity 8 | CRC-8 (poly 0x31) ] */
static bool dec_wh2(const train_t *tr, char *out, size_t on)
{
    row_t rows[MAXROWS]; uint8_t bits[8];
    int nr = split_rows(tr, 1250, rows);
    for (int k = 0; k < nr; ++k) {
        if (rows[k].b - rows[k].a != 48 || !marks_below(tr, rows[k], 2600)) continue;
        pwm_bits(tr, rows[k], 1000, bits, 48);
        if (bits[0] != 0xff) continue;
        const uint8_t *b = bits + 1;                                 /* 5 bytes */
        if (b[4] != ism_crc8(b, 4, 0x31, 0)) continue;
        if ((b[0] >> 4) != 4) continue;
        int id = ((b[0] & 0x0f) << 4) | (b[1] >> 4);
        int temp = ((b[1] & 0x0f) << 8) | b[2];
        if (temp & 0x800) temp = -(temp & 0x7ff);
        int hum = b[3], ta = temp < 0 ? -temp : temp;
        if (hum == 0xff) snprintf(out, on, "WH2 id %d %s%d.%d C", id, temp < 0 ? "-" : "", ta / 10, ta % 10);
        else snprintf(out, on, "WH2 id %d %s%d.%d C %d %%", id, temp < 0 ? "-" : "", ta / 10, ta % 10, hum);
        return true;
    }
    return false;
}

/* EV1527 / PT2262 / SC2262 (remotes, door bells, switches): a frame is a sync pulse of 1 T followed by a gap of
 * ~31 T, then 24 bits of 4 T: 1 = 3 T high + 1 T low, 0 = 1 T high + 3 T low. T is 100 .. 500 us. */
static bool dec_ev1527(const train_t *tr, char *out, size_t on)
{
    uint32_t frames[8]; int nf = 0;
    for (int i = 0; i + 24 < tr->n && nf < 8; ++i) {
        uint32_t T = tr->mu[i];
        if (T < 80 || T > 700 || tr->su[i] < 12 * T || tr->su[i] > 45 * T) continue;
        uint32_t v = 0; bool ok = true;
        for (int j = 1; j <= 24 && ok; ++j) {
            uint32_t m = tr->mu[i + j], s = tr->su[i + j];
            if (j == 24 && s > 12 * T) s = m < T * 2 ? 3 * T : T;       /* the last gap runs into the next sync */
            uint32_t hi = m > s ? m : s, lo = m > s ? s : m;
            if (lo * 10 < T * 6 || lo * 10 > T * 17 || hi * 10 < lo * 24 || hi * 10 > lo * 45) ok = false;   /* 1 : 3 within +-30 % */
            v = (v << 1) | (m > s ? 1u : 0u);
        }
        if (ok && v != 0 && v != 0xffffffu) { frames[nf++] = v; i += 24; }
    }
    for (int a = 0; a < nf; ++a)
        for (int b = a + 1; b < nf; ++b)
            if (frames[a] == frames[b]) {
                snprintf(out, on, "EV1527 id %05lX key %lX (%d frames)", (unsigned long)(frames[a] >> 4), (unsigned long)(frames[a] & 15), nf);
                return true;
            }
    return false;
}

/* Prologue / FreeTec NC-7104 / TFA pool thermometer (also ThermoPro TX-2): PPM, pulse ~500 us, gap ~2000 us (0) or
 * ~4000 us (1), sync gap ~9000 us, 36 bits sent several times: type 4 (9 or 5) | id 8 | battery 1, button 1, channel 2 |
 * temperature 12 bit signed (0.1 C) | humidity 8 (0xCC: none) */
static bool dec_prologue(const train_t *tr, char *out, size_t on)
{
    row_t rows[MAXROWS]; uint8_t bits[MAXROWS][8];
    int nr = split_rows(tr, 7000, rows), nb[MAXROWS];
    for (int k = 0; k < nr; ++k) nb[k] = ppm_bits(tr, rows[k], 3000, bits[k], 64);
    for (int k = 0; k < nr; ++k) {
        if ((nb[k] != 36 && nb[k] != 37) || !marks_below(tr, rows[k], 1200)) continue;
        int same = 0;
        for (int j = 0; j < nr; ++j) if ((nb[j] == 36 || nb[j] == 37) && !memcmp(bits[j], bits[k], 4) && (bits[j][4] & 0xf0) == (bits[k][4] & 0xf0)) ++same;
        if (same < 3) continue;
        const uint8_t *b = bits[k];
        if ((b[0] & 0xf0) != 0x90 && (b[0] & 0xf0) != 0x50) continue;
        int id = ((b[0] & 0x0f) << 4) | (b[1] >> 4), bat = b[1] & 0x08, ch = (b[1] & 0x03) + 1;
        int t10 = (int16_t)(uint16_t)((b[2] << 8) | (b[3] & 0xf0)) >> 4;
        int hum = ((b[3] & 0x0f) << 4) | (b[4] >> 4), ta = t10 < 0 ? -t10 : t10;
        if (t10 < -400 || t10 > 800) continue;
        if (hum == 0xcc) snprintf(out, on, "Prologue id %d ch%d %s%d.%d C%s", id, ch, t10 < 0 ? "-" : "", ta / 10, ta % 10, bat ? "" : " BAT LOW");
        else if (hum <= 100) snprintf(out, on, "Prologue id %d ch%d %s%d.%d C %d %%%s", id, ch, t10 < 0 ? "-" : "", ta / 10, ta % 10, hum, bat ? "" : " BAT LOW");
        else continue;
        return true;
    }
    return false;
}

/* Acurite 609TXC: PPM, gaps ~1000 us (0) / ~2000 us (1), 40 bits: id 8 | status 4, temperature 12 bit signed (0.1 C) |
 * humidity 8 | sum of the first four bytes; the row is sent about 5 times */
static bool dec_acurite609(const train_t *tr, char *out, size_t on)
{
    row_t rows[MAXROWS]; uint8_t bits[MAXROWS][6];
    int nr = split_rows(tr, 3000, rows), got = 0;
    for (int k = 0; k < nr; ++k) {
        int n = rows[k].b - rows[k].a;
        memset(bits[k], 0, 6);
        if ((n != 40 && n != 41) || !marks_below(tr, rows[k], 1500)) continue;
        uint8_t tmp[6];
        ppm_bits(tr, rows[k], 1500, tmp, 40);
        for (int last = 0; last < (n == 40 ? 2 : 1); ++last) {       /* with 40 pulses the last bit is the end gap's */
            uint8_t v[6]; memcpy(v, tmp, 6);
            if (n == 40) { v[4] = (uint8_t)((v[4] & 0xfe) | last); }   /* bit 39 is missing: 0 or 1 */
            if (((v[0] + v[1] + v[2] + v[3]) & 0xff) == v[4] && (v[0] + v[1] + v[2] + v[3]) != 0) { memcpy(bits[k], v, 5); got |= 1 << (k < 30 ? k : 30); break; }
        }
    }
    for (int k = 0; k < nr; ++k) {
        if (!(got & (1 << (k < 30 ? k : 30)))) continue;
        int same = 0;
        for (int j = 0; j < nr; ++j) if ((got & (1 << (j < 30 ? j : 30))) && !memcmp(bits[j], bits[k], 5)) ++same;
        if (same < 2) continue;
        const uint8_t *b = bits[k];
        int t10 = (int16_t)(uint16_t)(((b[1] & 0x0f) << 12) | (b[2] << 4)) >> 4, hum = b[3], ta = t10 < 0 ? -t10 : t10;
        if (hum > 100 || t10 < -400 || t10 > 800) continue;
        snprintf(out, on, "Acurite-609 id %d %s%d.%d C %d %%%s", b[0], t10 < 0 ? "-" : "", ta / 10, ta % 10, hum, (b[1] & 0x80) ? " BAT LOW" : "");
        return true;
    }
    return false;
}

/* Oregon Scientific v2.1 (THN132N, THR228N, THGR122N/228N, THGR968): Manchester at 1024 Hz (a half bit is 488 us). The
 * level is sampled per half bit; a preamble of alternating levels, the sync 1001 1001, then the bit pairs (the second half
 * is the bit), nibbles LSB first: id 16 | channel 4, house 4+4 | flags 4 | temperature BCD 3 + sign | [humidity 2] | checksum */
#define OS_SLOTS 420
static int os_slots(const train_t *tr, uint8_t *s)
{
    int n = 0;
    for (int i = 0; i < tr->n; ++i) {
        int m = (int)((tr->mu[i] + 244) / 488), g = (int)((tr->su[i] + 244) / 488);
        if (m < 1) m = 1;
        if (m > 3) break;
        for (int k = 0; k < m && n < OS_SLOTS; ++k) s[n++] = 1;
        if (tr->su[i] > 4000) break;
        if (g < 1) g = 1;
        for (int k = 0; k < g && n < OS_SLOTS; ++k) s[n++] = 0;
    }
    return n;
}
static bool os_message(const uint8_t *s, int n, int p, int inv, uint8_t *msg, int *nbits)
{
    memset(msg, 0, 16);
    int nb = 0;
    for (int i = p; i + 1 < n && nb < 128; i += 2) {
        if (s[i] == s[i + 1]) break;
        int bit = inv ? s[i] : s[i + 1];
        if (bit) msg[nb >> 3] |= (uint8_t)(0x80 >> (nb & 7));
        ++nb;
    }
    for (int i = 0; i < (nb + 7) / 8; ++i) {                        /* reflect each nibble */
        uint8_t v = msg[i], hi = (uint8_t)(((v >> 4) & 1) << 3 | ((v >> 5) & 1) << 2 | ((v >> 6) & 1) << 1 | ((v >> 7) & 1)),
                lo = (uint8_t)((v & 1) << 3 | ((v >> 1) & 1) << 2 | ((v >> 2) & 1) << 1 | ((v >> 3) & 1));
        msg[i] = (uint8_t)(hi << 4 | lo);
    }
    *nbits = nb;
    return nb >= 64;
}
static bool os_checksum(const uint8_t *m, int idx)
{
    unsigned sum = 0;
    for (int i = 0; i < idx - 1; i += 2) sum += (unsigned)(m[i >> 1] >> 4) + (m[i >> 1] & 15);
    unsigned cs;
    if (idx & 1) { sum += (unsigned)(m[idx >> 1] >> 4); cs = (unsigned)((m[idx >> 1] & 15) | (m[(idx + 1) >> 1] & 0xf0)); }
    else cs = (unsigned)((m[idx >> 1] >> 4) | ((m[idx >> 1] & 15) << 4));
    return (sum & 0xff) == cs;
}
static bool dec_oregon(const train_t *tr, char *out, size_t on)
{
    uint8_t s[OS_SLOTS], msg[16];
    int n = os_slots(tr, s);
    for (int p = 16; p + 16 < n; ++p) {
        static const uint8_t sy[8] = { 1, 0, 0, 1, 1, 0, 0, 1 };
        if (memcmp(s + p, sy, 8)) continue;
        bool alt = true;
        for (int k = 1; k <= 15 && alt; ++k) if (s[p - k - 1] == s[p - k]) alt = false;
        if (!alt) continue;
        for (int inv = 0; inv < 2; ++inv) {
            int nb;
            if (!os_message(s, n, p + 8, inv, msg, &nb)) continue;
            int sid = (msg[0] << 8) | msg[1], ch = msg[2] >> 4, house = (msg[2] & 15) | (msg[3] & 0xf0), bat = (msg[3] >> 2) & 1;
            int bcd_ok = (msg[5] >> 4) <= 9 && (msg[4] & 15) <= 9 && (msg[4] >> 4) <= 9;
            int t10 = ((msg[5] >> 4) * 100 + (msg[4] & 15) * 10 + (msg[4] >> 4)) * ((msg[5] & 8) ? -1 : 1), ta = t10 < 0 ? -t10 : t10;
            const char *name = NULL; int hum = -1;
            if (sid == 0xec40 && nb >= 64 && os_checksum(msg, 12)) name = "THN132N/THR228N";
            else if (sid == 0x1d20 && nb >= 68 && os_checksum(msg, 15)) { name = "THGR122N/228N"; hum = (msg[6] & 15) * 10 + (msg[6] >> 4); }
            else if (sid == 0x1d30 && nb >= 68 && os_checksum(msg, 15)) { name = "THGR968"; hum = (msg[6] & 15) * 10 + (msg[6] >> 4); }
            if (!name || !bcd_ok || t10 < -500 || t10 > 800) continue;
            if (hum >= 0) snprintf(out, on, "Oregon %s id %d ch%d %s%d.%d C %d %%%s", name, house, ch, t10 < 0 ? "-" : "", ta / 10, ta % 10, hum, bat ? " BAT LOW" : "");
            else snprintf(out, on, "Oregon %s id %d ch%d %s%d.%d C%s", name, house, ch, t10 < 0 ? "-" : "", ta / 10, ta % 10, bat ? " BAT LOW" : "");
            return true;
        }
    }
    return false;
}

static int cmpu(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }

/* an unknown train: widths, modulation guess, the first bits ("OOK 250-500/219-500 PWM 69b:00000EC84C46882150") */
static bool analyse(const train_t *tr, uint32_t *ms, uint32_t *ss, char *out, size_t on)
{
    int nm = 0, ns = 0, ok = 0;
    for (int i = 0; i < tr->n; ++i) {
        if (tr->mu[i] >= 100 && tr->mu[i] <= 3000) ++ok;
        ms[nm++] = tr->mu[i];
        if (i < tr->n - 1 && tr->su[i] <= 8000) ss[ns++] = tr->su[i];
    }
    if (tr->n < 20 || ok * 10 < tr->n * 8 || ns < 12) return false;
    qsort(ms, (size_t)nm, sizeof ms[0], cmpu);
    qsort(ss, (size_t)ns, sizeof ss[0], cmpu);
    uint32_t m10 = ms[nm / 10], m90 = ms[nm * 9 / 10], s10 = ss[ns / 10], s90 = ss[ns * 9 / 10];
    if (m10 < 130 || s10 < 130) return false;                      /* noise: blips of a few samples */
    const char *mod = "PCM?";
    bool ppm = false, pwm = false;
    if (s90 * 10 >= s10 * 16 && m90 * 10 < m10 * 16) { mod = "PPM"; ppm = true; }
    else if (m90 * 10 >= m10 * 16) { mod = "PWM"; pwm = true; }
    char bits[40 * 2 + 8] = "";
    if (ppm || pwm) {
        row_t rows[MAXROWS]; int nr = split_rows(tr, 8000, rows), best = 0;
        for (int k = 1; k < nr; ++k) if (rows[k].b - rows[k].a > rows[best].b - rows[best].a) best = k;
        uint8_t b[16]; int nb;
        uint32_t split = ppm ? (uint32_t)((s10 + s90) / 2) : (uint32_t)((m10 + m90) / 2);
        nb = ppm ? ppm_bits(tr, rows[best], split, b, 128) : pwm_bits(tr, rows[best], split, b, 128);
        size_t o = 0;
        o += (size_t)snprintf(bits + o, sizeof bits - o, " %db:", nb);
        for (int i = 0; i < (nb + 7) / 8 && i < 16 && o + 3 < sizeof bits; ++i) o += (size_t)snprintf(bits + o, sizeof bits - o, "%02X", b[i]);
    }
    /* short enough for a screen line with the time in front: the pulse and gap widths (us, 10th to
     * 90th percentile), the modulation, and the bits; the pulse count only when there are no bits */
    char np[12] = "";
    if (!bits[0]) snprintf(np, sizeof np, "%dp ", tr->n);
    snprintf(out, on, "OOK %s%lu-%lu/%lu-%lu %s%s", np, (unsigned long)m10, (unsigned long)m90,
             (unsigned long)s10, (unsigned long)s90, mod, bits);
    return true;
}

static void packet_done(ism_rx_t *rx)
{
    train_t *tr = &rx->tr;
    const float k = 1e6f / rx->fs;
    int n = rx->n;
    rx->n = 0; rx->open = false;
    if (n < 8) return;
    tr->n = n;
    for (int i = 0; i < n; ++i) { tr->mu[i] = (uint32_t)((float)rx->mk[i] * k + 0.5f); tr->su[i] = (uint32_t)((float)rx->sp[i] * k + 0.5f); }
    tr->su[n - 1] = END_US + 1;
    rx->st.packets++;
    char line[160];                       /* analyse(): up to ~140 characters */
    if (dec_nexus(tr, line, sizeof line) || dec_prologue(tr, line, sizeof line) || dec_acurite609(tr, line, sizeof line) ||
        dec_wh2(tr, line, sizeof line) || dec_oregon(tr, line, sizeof line) || dec_ev1527(tr, line, sizeof line)) {
        rx->st.decoded++;
        if (rx->cb) rx->cb(line, rx->user);
    } else if (analyse(tr, rx->ms, rx->ss, line, sizeof line)) {
        rx->st.analysed++;
        if (rx->cb) rx->cb(line, rx->user);
    }
}

/* ---------------------------------------------------------------- slicer */
static inline float mag(int re, int im)
{
    float a = (float)(re < 0 ? -re : re), b = (float)(im < 0 ? -im : im);
    return a > b ? a + 0.5f * b : b + 0.5f * a;
}

static void feed(ism_rx_t *rx, float e)                 /* one envelope sample at fs (32 kHz) */
{
    const uint32_t end_smp = (uint32_t)(END_US * 1e-6f * rx->fs), maxmark = (uint32_t)(MAXMARK_US * 1e-6f * rx->fs);
    {
        rx->y += 0.45f * (e - rx->y);                       /* ~8 kHz low-pass: pulse edges stay ~50 us */
        const float y = rx->y;
        if (!rx->hi) {
            rx->lo += (y - rx->lo) * (rx->lo == 0 ? 1.0f : 0.002f);       /* mean of the gaps */
            if (y > rx->peak) rx->peak += (y - rx->peak) * 0.5f;
            else rx->peak += (rx->lo - rx->peak) * 0.0002f;
        } else if (y > rx->peak) rx->peak += (y - rx->peak) * 0.5f;
        const bool valid = rx->peak > 5.0f * rx->lo + 30.0f;        /* 14 dB over the noise */
        const float up = rx->lo + 0.5f * (rx->peak - rx->lo), down = rx->lo + 0.35f * (rx->peak - rx->lo);

        if (!rx->hi) {
            if (valid && y > up) {                          /* rising edge */
                rx->hi = true; rx->t_rise = rx->t;
                if (rx->open && rx->n > 0) {
                    uint32_t gap = rx->t - rx->t_fall;
                    rx->sp[rx->n - 1] = (uint16_t)(gap > 65535u ? 65535u : gap);
                }
                rx->open = true;
            } else if (rx->open && rx->t - (rx->n > 0 ? rx->t_fall : rx->t_rise) > end_smp) {
                if (rx->n > 0) { rx->sp[rx->n - 1] = (uint16_t)(end_smp + 1); packet_done(rx); }
                else rx->open = false;
            }
        } else {
            uint32_t w = rx->t - rx->t_rise;
            if (y < down) {                                 /* falling edge */
                rx->hi = false;
                if (w < MINMARK_SMP) {                      /* a blip: dropped, the gap goes on from the last real pulse */
                    if (rx->n == 0) rx->open = false;
                } else if (rx->n < MAXP) {
                    rx->t_fall = rx->t;
                    rx->mk[rx->n] = (uint16_t)(w > 65535u ? 65535u : w);
                    rx->sp[rx->n] = 0;
                    rx->n++;
                    if (rx->n == MAXP) packet_done(rx);
                }
            } else if (w > maxmark) {                       /* carrier on: not an OOK train */
                rx->hi = false; rx->t_fall = rx->t; rx->n = 0; rx->open = false;
                rx->lo = y; rx->peak = y;
            }
        }
    }
    ++rx->t;
}

void ism_rx_process(ism_rx_t *rx, const int16_t *iq, size_t n)
{
    for (size_t i = 0; i < n; ++i) feed(rx, mag(iq[2 * i], iq[2 * i + 1]));
}

/* 160 kHz I/Q: a one-pole low-pass of the chosen width on the complex signal, then the envelope averaged over 5
 * samples = 32 kHz. A wider channel catches drifting transmitters, at the price of more noise. */
void ism_rx_set_bandwidth(ism_rx_t *rx, float hz)
{
    rx->bw = hz;
    rx->a = 1.0f - expf(-6.2831853f * hz / (float)WIDE_FS);
}

void ism_rx_process_wide(ism_rx_t *rx, const int16_t *iq, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        rx->zr += rx->a * ((float)iq[2 * i] - rx->zr);
        rx->zi += rx->a * ((float)iq[2 * i + 1] - rx->zi);
        float m = rx->zr * rx->zr + rx->zi * rx->zi;
        rx->acc += m > 0 ? sqrtf(m) : 0.0f;
        if (++rx->k == 5) { feed(rx, rx->acc * 0.2f); rx->acc = 0; rx->k = 0; }
    }
}
