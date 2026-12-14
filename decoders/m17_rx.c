/* m17_rx.c — M17 receiver, phase 1 (see m17_rx.h). GPLv3. */
#include "m17_rx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------ spec constants */
const uint16_t m17_sync_lsf = 0x55F7, m17_sync_str = 0xFF5D, m17_sync_pkt = 0x75FF, m17_eot = 0x555D;

/* P1 = 1 followed by 15 x (1 0 1 1); P2 = 11 of 12; P3 = 7 of 8 */
const uint8_t m17_p1[61] = { 1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1,
                             1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1, 1,0,1,1 };
const uint8_t m17_p2[12] = { 1,1,1,1,1,1,1,1,1,1,1,0 };
const uint8_t m17_p3[8]  = { 1,1,1,1,1,1,1,0 };

static const uint8_t RAND[46] = {
    0xD6, 0xB5, 0xE2, 0x30, 0x82, 0xFF, 0x84, 0x62, 0xBA, 0x4E, 0x96, 0x90, 0xD8, 0x98, 0xDD, 0x5D,
    0x0C, 0xC8, 0x52, 0x43, 0x91, 0x1D, 0xF8, 0x6E, 0x68, 0x2F, 0x35, 0xDA, 0x14, 0xEA, 0xCD, 0x76,
    0x19, 0x8D, 0xD5, 0x80, 0xD1, 0x33, 0x87, 0x13, 0x57, 0x18, 0x2D, 0x29, 0x78, 0xC3 };

/* Golay(24,12), g(x) = 0xC75: check bits for data bit i (bit 11 = the first row of P) */
static const uint16_t GOLAY_P[12] = { 0x8EB, 0x93E, 0xA97, 0xDC6, 0x367, 0x6CD,
                                      0xD99, 0x3DA, 0x7B4, 0xF68, 0x63B, 0xC75 };

#define NBITS   368                     /* payload bits per frame */
#define NSYM    184
#define SPS     (20.0f / 3.0f)          /* 32 kHz / 4800 Bd */
#define RING    2048                    /* filtered samples (> 192 symbols) */
#define CH_TAPS 25
#define RRC_TAPS 41
#define SYNC_THR 0.80f                 /* a frame where one is expected */
#define SYNC_THR_IDLE 0.90f            /* a new transmission */
#define EYE_MAX 0.6f                   /* see decode_frame() */
#define FRAME_SAMPLES 1280.0f          /* 192 symbols */

enum { T_LSF = 0, T_STR, T_PKT, T_EOT, T_N };

/* ------------------------------------------------------------ helpers */
uint16_t m17_crc(const uint8_t *d, size_t n)
{
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        c ^= (uint16_t)(d[i] << 8);
        for (int b = 0; b < 8; ++b) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x5935 : c << 1);
    }
    return c;
}

static uint16_t golay_check(uint16_t d)
{
    uint16_t c = 0;
    for (int i = 0; i < 12; ++i) if (d >> i & 1) c ^= GOLAY_P[i];
    return c;
}

uint32_t m17_golay24_encode(uint16_t d) { d &= 0xFFF; return (uint32_t)d << 12 | golay_check(d); }

static int popc(uint32_t x) { int n = 0; while (x) { x &= x - 1; ++n; } return n; }

int m17_golay24_decode(uint32_t cw, uint16_t *out)
{
    uint16_t d = (uint16_t)(cw >> 12 & 0xFFF), s = (uint16_t)((cw & 0xFFF) ^ golay_check(d));
    if (popc(s) <= 3) { *out = d; return popc(s); }                 /* errors in the check bits only */
    for (int i = 0; i < 12; ++i) {
        uint16_t s1 = s ^ GOLAY_P[i];
        if (popc(s1) <= 2) { *out = d ^ (uint16_t)(1u << i); return 1 + popc(s1); }
    }
    for (int i = 0; i < 12; ++i) for (int j = i + 1; j < 12; ++j) {
        uint16_t s2 = s ^ GOLAY_P[i] ^ GOLAY_P[j];
        if (popc(s2) <= 1) { *out = d ^ (uint16_t)(1u << i | 1u << j); return 2 + popc(s2); }
    }
    for (int i = 0; i < 12; ++i) for (int j = i + 1; j < 12; ++j) for (int k = j + 1; k < 12; ++k)
        if ((s ^ GOLAY_P[i] ^ GOLAY_P[j] ^ GOLAY_P[k]) == 0) { *out = d ^ (uint16_t)(1u << i | 1u << j | 1u << k); return 3; }
    return -1;
}

static const char ALPHA[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";
#define U40_9 262144000000000ULL

static void base40(uint64_t v, char *o)
{
    int n = 0;
    while (v && n < 9) { o[n++] = ALPHA[v % 40]; v /= 40; }
    o[n] = 0;
}

void m17_callsign_decode(const uint8_t a[6], char o[M17_CALL_MAX + 1])
{
    uint64_t v = 0;
    for (int i = 0; i < 6; ++i) v = v << 8 | a[i];
    if (v == 0xFFFFFFFFFFFFULL) { strcpy(o, "@ALL"); return; }
    if (v > 0 && v < U40_9) { base40(v, o); return; }
    if (v > U40_9 && v < U40_9 + 6553600000000ULL) { o[0] = '#'; base40(v - U40_9, o + 1); return; }
    snprintf(o, M17_CALL_MAX + 1, "$%012llX", (unsigned long long)v);
}

bool m17_callsign_encode(const char *s, uint8_t a[6])
{
    uint64_t v = 0, add = 0;
    if (strcmp(s, "@ALL") == 0) v = 0xFFFFFFFFFFFFULL;
    else {
        if (*s == '#') { add = U40_9; ++s; }
        size_t n = strlen(s);
        if (n == 0 || n > (add ? 8u : 9u)) return false;
        for (size_t i = n; i-- > 0;) {
            char c = s[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            const char *p = strchr(ALPHA, c);
            if (!p || !c) return false;
            v = v * 40 + (uint64_t)(p - ALPHA);
        }
        if (v == 0) return false;
        v += add;
    }
    for (int i = 5; i >= 0; --i) { a[i] = (uint8_t)v; v >>= 8; }
    return true;
}

uint16_t m17_interleave_index(int i) { return (uint16_t)((45u * (uint32_t)i + 92u * (uint32_t)i * (uint32_t)i) % NBITS); }
int m17_rand_bit(int i) { return RAND[i >> 3] >> (7 - (i & 7)) & 1; }

int m17_conv_encode(const uint8_t *in, int n, const uint8_t *p, int plen, uint8_t *out, int out_max)
{
    unsigned sr = 0; int k = 0, o = 0;
    for (int i = 0; i < n + 4; ++i) {
        unsigned b = i < n ? in[i] & 1u : 0u;
        uint8_t g[2] = { (uint8_t)(b ^ (sr >> 2 & 1) ^ (sr >> 3 & 1)),
                         (uint8_t)(b ^ (sr & 1) ^ (sr >> 1 & 1) ^ (sr >> 3 & 1)) };
        sr = (sr << 1 | b) & 0xF;
        for (int j = 0; j < 2; ++j) {
            if (p[k] && o < out_max) out[o++] = g[j];
            if (++k == plen) k = 0;
        }
    }
    return o;
}

/* ------------------------------------------------------------ state */
/* a sample position: index (wraps with the sample counter) + fraction; single
 * precision only on the per-sample path */
typedef struct { uint32_t i; float f; } pos_t;
static pos_t pos_add(pos_t p, float d) { float x = p.f + d, fl = floorf(x); p.i += (uint32_t)(int32_t)fl; p.f = x - fl; return p; }
static float pos_diff(pos_t a, pos_t b) { return (float)(int32_t)(a.i - b.i) + (a.f - b.f); }

typedef struct {
    bool     active;
    pos_t    t;                         /* sample position of the last sync symbol */
    int      type;
    float    r, a, b;                   /* correlation, symbol scale, DC */
    bool     fly;                       /* no sync seen: decoded at the expected time */
} frame_t;

struct m17_rx {
    m17_cb_t cb; void *user;
    bool     invert;
    float    ch[CH_TAPS], rrc[RRC_TAPS];
    float    hre[2 * CH_TAPS], him[2 * CH_TAPS]; int hpos;   /* doubled: a linear window at hpos+1 */
    float    dhist[2 * RRC_TAPS]; int dpos;
    float    pre, pim;                  /* previous filtered sample (discriminator) */
    float    ring[RING];
    uint32_t n;                         /* filtered samples so far */
    /* sync search */
    float    pat[T_N][8], ipnorm[T_N], pmean[T_N];
    float    fit_x[8], fit_c[T_N], fit_m;
    int      off_i[8]; float off_f[8];
    float    rprev[T_N], rprev2[T_N];
    frame_t  cand; float cand_rnext; bool cand_wait_next; float cand_rprev;
    frame_t  q[8]; int nq;              /* sync candidates waiting for their payload */
    /* transmission */
    int      mode;                      /* 0 idle, 1 stream, 2 packet */
    pos_t    next_t;                    /* expected position of the next sync */
    int      missed_run;
    float    a_s, b_s;
    uint8_t  lsf[30]; bool have_lsf;
    uint8_t  lich[30]; uint8_t lich_mask;
    uint16_t frames, missed;
    float    ber_sum; int ber_n;
    char     text[M17_TEXT_MAX + 1]; uint8_t text_have, text_need; bool text_sent;
    uint8_t  pkt[33 * 25]; int pkt_frames; bool pkt_eof;
    float    freq_hz;
    /* frame work buffers */
    float    soft[NBITS], t3[NBITS], t2[2 * 244];
    uint16_t dec[244];
    uint16_t il[NBITS];                 /* interleaver: type4[i] = type3[il[i]] */
    uint8_t  bits[244], hard3[NBITS], re3[NBITS];
    m17_event_t ev;
    m17_stats_t st;
};

size_t m17_rx_state_size(void) { return sizeof(struct m17_rx); }
void m17_rx_set_invert(m17_rx_t *rx, bool inv) { rx->invert = inv; }
int m17_rx_busy(const m17_rx_t *rx) { return rx->mode != 0; }
float m17_rx_freq_offset_hz(const m17_rx_t *rx) { return rx->freq_hz; }
void m17_rx_get_stats(const m17_rx_t *rx, m17_stats_t *st) { *st = rx->st; }

static void sym_pattern(uint16_t w, float *p)
{
    for (int k = 0; k < 8; ++k) {
        int d = w >> (14 - 2 * k) & 3;
        p[k] = d == 1 ? 3.0f : d == 0 ? 1.0f : d == 2 ? -1.0f : -3.0f;
    }
}

static double rrc_tap(double t, double a)              /* t in symbols */
{
    if (fabs(t) < 1e-9) return 1.0 - a + 4.0 * a / M_PI;
    if (fabs(fabs(t) - 1.0 / (4.0 * a)) < 1e-9)
        return a / sqrt(2.0) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
    return (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
}

m17_rx_t *m17_rx_create(float fs, m17_cb_t cb, void *user)
{
    (void)fs;
    m17_rx_t *rx = calloc(1, sizeof *rx);
    if (!rx) return NULL;
    rx->cb = cb; rx->user = user;
    /* channel low-pass: Hamming-windowed sinc, -6 dB at 6 kHz */
    double s = 0;
    for (int i = 0; i < CH_TAPS; ++i) {
        double m = i - (CH_TAPS - 1) / 2.0, fc = 6000.0 / M17_FS;
        double h = fabs(m) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * m) / (M_PI * m);
        h *= 0.54 - 0.46 * cos(2 * M_PI * i / (CH_TAPS - 1));
        rx->ch[i] = (float)h; s += h;
    }
    for (int i = 0; i < CH_TAPS; ++i) rx->ch[i] = (float)(rx->ch[i] / s);
    s = 0;
    for (int i = 0; i < RRC_TAPS; ++i) { double h = rrc_tap((i - (RRC_TAPS - 1) / 2.0) / (20.0 / 3.0), 0.5); rx->rrc[i] = (float)h; s += h; }
    for (int i = 0; i < RRC_TAPS; ++i) rx->rrc[i] = (float)(rx->rrc[i] / s);
    const uint16_t W[T_N] = { m17_sync_lsf, m17_sync_str, m17_sync_pkt, m17_eot };
    for (int t = 0; t < T_N; ++t) {
        sym_pattern(W[t], rx->pat[t]);
        float m = 0, v = 0;
        for (int k = 0; k < 8; ++k) m += rx->pat[t][k];
        m /= 8;
        for (int k = 0; k < 8; ++k) { rx->pat[t][k] -= m; v += rx->pat[t][k] * rx->pat[t][k]; }
        rx->pmean[t] = m; rx->ipnorm[t] = 1.0f / sqrtf(v);
    }
    for (int i = 0; i < NBITS; ++i) rx->il[i] = m17_interleave_index(i);
    for (int k = 0; k < 8; ++k) {                       /* sync symbol k sits (7-k) symbols back */
        double off = (7 - k) * (20.0 / 3.0);
        rx->off_i[k] = (int)floor(off); rx->off_f[k] = (float)(off - floor(off));
    }
    m17_rx_reset(rx);
    return rx;
}

void m17_rx_destroy(m17_rx_t *rx) { free(rx); }

static void end_transmission(m17_rx_t *rx);

void m17_rx_reset(m17_rx_t *rx)
{
    if (rx->mode == 1) end_transmission(rx);
    rx->mode = 0; rx->have_lsf = false; rx->lich_mask = 0;
    rx->cand.active = false; rx->nq = 0;
    rx->cand_wait_next = false;
}

/* ------------------------------------------------------------ frame decoding */
static float ring_at(const m17_rx_t *rx, pos_t p0, float d)
{
    pos_t p = pos_add(p0, d);
    uint32_t i = p.i; float f = p.f;
    return rx->ring[i & (RING - 1)] * (1 - f) + rx->ring[(i + 1) & (RING - 1)] * f;
}

/* Viterbi over n steps of rx->t2 (2 soft values per step, 0..1, 0.5 = punctured).
 * Writes n-4 data bits to rx->bits. */
static void viterbi(m17_rx_t *rx, int n)
{
    /* encoder outputs (g0 << 1 | g1) for predecessor state ps and input bit b, as a
     * branch-cost index; per step only the four costs are computed */
    static uint8_t G[16][2];
    static bool g_init;
    if (!g_init) {
        for (unsigned ps = 0; ps < 16; ++ps) for (unsigned b = 0; b < 2; ++b)
            G[ps][b] = (uint8_t)((b ^ (ps >> 2 & 1) ^ (ps >> 3 & 1)) << 1 | (b ^ (ps & 1) ^ (ps >> 1 & 1) ^ (ps >> 3 & 1)));
        g_init = true;
    }
    float pm[16], nm[16];
    for (int i = 0; i < 16; ++i) pm[i] = i ? 1e9f : 0.0f;
    for (int t = 0; t < n; ++t) {
        float s0 = rx->t2[2 * t], s1 = rx->t2[2 * t + 1];
        float c[4] = { s0 + s1, s0 + (1 - s1), (1 - s0) + s1, (1 - s0) + (1 - s1) };
        uint16_t d = 0;
        for (unsigned ns = 0; ns < 16; ++ns) {
            unsigned b = ns & 1, p0 = ns >> 1, p1 = p0 | 8;
            float m0 = pm[p0] + c[G[p0][b]], m1 = pm[p1] + c[G[p1][b]];
            if (m1 < m0) { nm[ns] = m1; d |= (uint16_t)(1u << ns); } else nm[ns] = m0;
        }
        rx->dec[t] = d;
        memcpy(pm, nm, sizeof pm);
    }
    unsigned st = 0;
    for (int t = n - 1; t >= 0; --t) {
        unsigned b = st & 1;
        if (t < n - 4) rx->bits[t] = (uint8_t)b;
        st = st >> 1 | (unsigned)(rx->dec[t] >> st & 1) << 3;
    }
}

/* type-3 soft bits (from t3 + off, count n3) -> depunctured t2 for `steps` steps */
static void depuncture(m17_rx_t *rx, int off, const uint8_t *p, int plen, int steps)
{
    int k = 0, j = off;
    for (int i = 0; i < 2 * steps; ++i) {
        rx->t2[i] = p[k] ? rx->t3[j++] : 0.5f;
        if (++k == plen) k = 0;
    }
}

/* channel bit errors: re-encode the decoded bits and compare with the hard decisions */
static float ber_of(m17_rx_t *rx, int nbits, int off, int n3, const uint8_t *p, int plen)
{
    int w = m17_conv_encode(rx->bits, nbits, p, plen, rx->re3, n3), e = 0;
    for (int i = 0; i < w; ++i) e += rx->re3[i] != (rx->t3[off + i] > 0.5f);
    return w ? (float)e / (float)w : 1.0f;
}

static void bits_to_bytes(const uint8_t *b, int n, uint8_t *o)
{
    for (int i = 0; i < n / 8; ++i) { uint8_t v = 0; for (int k = 0; k < 8; ++k) v = (uint8_t)(v << 1 | b[8 * i + k]); o[i] = v; }
}

static void clean_text(const uint8_t *s, int n, char *o)
{
    int k = 0;
    for (int i = 0; i < n && s[i]; ++i) o[k++] = s[i] >= 0x20 && s[i] < 0x7F ? (char)s[i] : s[i] == '\n' || s[i] == '\r' ? ' ' : '?';
    while (k > 0 && o[k - 1] == ' ') --k;
    o[k] = 0;
}

static void ev_from_lsf(m17_rx_t *rx, const uint8_t *l, int kind)
{
    m17_event_t *e = &rx->ev;
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    m17_callsign_decode(l, e->dst);
    m17_callsign_decode(l + 6, e->src);
    uint16_t ty = (uint16_t)(l[12] << 8 | l[13]);
    e->stream = ty & 1; e->data_type = ty >> 1 & 3; e->encryption = ty >> 3 & 3; e->subtype = ty >> 5 & 3;
    e->can = ty >> 7 & 0xF;
    if (e->encryption == M17_ENC_NONE && e->subtype == M17_META_EXT_CALL) {
        static const uint8_t z[6];
        if (memcmp(l + 14, z, 6)) m17_callsign_decode(l + 14, e->ext1);
        if (memcmp(l + 20, z, 6)) m17_callsign_decode(l + 20, e->ext2);
    }
    e->freq_offset_hz = rx->freq_hz;
}

static void emit(m17_rx_t *rx) { rx->st.events++; if (rx->cb) rx->cb(&rx->ev, rx->user); }

/* META text blocks (stream, no encryption, META type text) */
static void meta_text(m17_rx_t *rx, const uint8_t *l)
{
    uint16_t ty = (uint16_t)(l[12] << 8 | l[13]);
    if ((ty >> 3 & 3) != M17_ENC_NONE || (ty >> 5 & 3) != M17_META_TEXT || rx->text_sent) return;
    uint8_t c = l[14];
    if (!c) return;
    int blk = c & 1 ? 0 : c & 2 ? 1 : c & 4 ? 2 : c & 8 ? 3 : -1;
    if (blk < 0) return;
    if (rx->text_need && rx->text_need != (c >> 4)) { rx->text_have = 0; memset(rx->text, ' ', M17_TEXT_MAX); }
    rx->text_need = c >> 4;
    memcpy(rx->text + 13 * blk, l + 15, 13);
    rx->text_have |= c & 0xF;
    if (rx->text_need && (rx->text_have & rx->text_need) == rx->text_need) {
        int nb = rx->text_need & 8 ? 4 : rx->text_need & 4 ? 3 : rx->text_need & 2 ? 2 : 1;
        ev_from_lsf(rx, l, M17_EV_TEXT);
        clean_text((const uint8_t *)rx->text, 13 * nb, rx->ev.text);
        rx->text_sent = true;
        if (rx->ev.text[0]) emit(rx);
    }
}

static void start_stream(m17_rx_t *rx, const uint8_t *l, bool late)
{
    memcpy(rx->lsf, l, 30); rx->have_lsf = true;
    ev_from_lsf(rx, l, M17_EV_STREAM);
    rx->ev.late = late;
    emit(rx);
    meta_text(rx, l);
}

static void end_transmission(m17_rx_t *rx)
{
    if (rx->mode == 1 && rx->have_lsf) {
        ev_from_lsf(rx, rx->lsf, M17_EV_STREAM_END);
        rx->ev.frames = rx->frames; rx->ev.missed = rx->missed;
        rx->ev.ber = rx->ber_n ? rx->ber_sum / (float)rx->ber_n : 0.0f;
        emit(rx);
    }
    rx->mode = 0; rx->have_lsf = false; rx->lich_mask = 0; rx->missed_run = 0;
}

static void begin(m17_rx_t *rx, int mode, pos_t t)
{
    rx->mode = mode; rx->next_t = pos_add(t, FRAME_SAMPLES); rx->missed_run = 0;
    rx->frames = rx->missed = 0; rx->ber_sum = 0; rx->ber_n = 0;
    rx->lich_mask = 0; rx->text_have = rx->text_need = 0; rx->text_sent = false;
    memset(rx->text, ' ', M17_TEXT_MAX); rx->text[M17_TEXT_MAX] = 0;
    rx->pkt_frames = 0; rx->pkt_eof = false;
}

static bool decode_lsf(m17_rx_t *rx, const frame_t *f)
{
    depuncture(rx, 0, m17_p1, 61, 244);
    viterbi(rx, 244);
    uint8_t l[30];
    bits_to_bytes(rx->bits, 240, l);
    if (m17_crc(l, 30) != 0) { rx->st.lsf_bad++; return false; }
    rx->st.lsf_ok++;
    if (rx->mode == 1) end_transmission(rx);
    float ber = ber_of(rx, 240, 0, NBITS, m17_p1, 61);
    rx->a_s = f->a; rx->b_s = f->b;
    if (l[13] & 1) {                                     /* stream */
        begin(rx, 1, f->t);
        rx->ber_sum = ber; rx->ber_n = 1;
        start_stream(rx, l, false);
    } else {
        begin(rx, 2, f->t);
        memcpy(rx->lsf, l, 30); rx->have_lsf = true;
        rx->ber_sum = ber; rx->ber_n = 1;
    }
    return true;
}

static bool decode_stream(m17_rx_t *rx, const frame_t *f)
{
    /* LICH: 4 Golay words, hard decisions */
    uint8_t lich[6]; bool lich_ok = true;
    for (int w = 0; w < 4; ++w) {
        uint32_t cw = 0;
        for (int k = 0; k < 24; ++k) cw = cw << 1 | (rx->t3[24 * w + k] > 0.5f);
        uint16_t d;
        if (m17_golay24_decode(cw, &d) < 0) { lich_ok = false; break; }
        if (w & 1) { lich[3 * (w / 2) + 1] |= (uint8_t)(d >> 8); lich[3 * (w / 2) + 2] = (uint8_t)d; }
        else { lich[3 * (w / 2)] = (uint8_t)(d >> 4); lich[3 * (w / 2) + 1] = (uint8_t)(d << 4); }
    }
    depuncture(rx, 96, m17_p2, 12, 148);
    viterbi(rx, 148);
    float ber = ber_of(rx, 144, 96, 272, m17_p2, 12);
    uint16_t fn = 0;
    for (int k = 0; k < 16; ++k) fn = (uint16_t)(fn << 1 | rx->bits[k]);
    int cnt = lich_ok ? lich[5] >> 5 : 7;
    if (lich_ok && cnt < 6) rx->st.lich_ok++; else rx->st.lich_bad++;
    if (rx->mode != 1) {                                 /* no LSF: join only on a clean frame */
        if (!(lich_ok && cnt < 6 && ber < 0.08f)) return false;
        if (rx->mode == 2) return false;
        begin(rx, 1, f->t);
        rx->a_s = f->a; rx->b_s = f->b;
    }
    rx->st.stream_frames++;
    rx->frames++; if (f->fly) rx->missed++;
    rx->ber_sum += ber; rx->ber_n++;
    if (lich_ok && cnt < 6) {
        if (cnt == 0) rx->lich_mask = 0;                 /* a new superframe: META may change */
        memcpy(rx->lich + 5 * cnt, lich, 5);
        rx->lich_mask |= (uint8_t)(1u << cnt);
        if (rx->lich_mask == 0x3F && cnt == 5) {
            if (m17_crc(rx->lich, 30) == 0) {
                if (!rx->have_lsf) start_stream(rx, rx->lich, true);
                else { memcpy(rx->lsf + 14, rx->lich + 14, 14); meta_text(rx, rx->lich); }
            }
        }
    }
    if (fn & 0x8000) end_transmission(rx);
    return true;
}

static bool decode_packet(m17_rx_t *rx, const frame_t *f)
{
    depuncture(rx, 0, m17_p3, 8, 210);
    viterbi(rx, 210);
    float ber = ber_of(rx, 206, 0, NBITS, m17_p3, 8);
    uint8_t b[26];
    bits_to_bytes(rx->bits, 200, b);
    uint8_t meta = 0;
    for (int k = 0; k < 6; ++k) meta = (uint8_t)(meta << 1 | rx->bits[200 + k]);
    bool eof = meta >> 5 & 1; int c = meta & 0x1F;
    if (rx->mode != 2) {                                 /* LSF missed: take frame 0 if it looks clean */
        if (!(ber < 0.08f && !eof && c == 0) && !(ber < 0.08f && eof)) return false;
        if (rx->mode == 1) return false;
        begin(rx, 2, f->t);
        rx->have_lsf = false;
    }
    rx->st.packet_frames++;
    rx->ber_sum += ber; rx->ber_n++;
    if (!eof) {
        if (c != rx->pkt_frames || rx->pkt_frames >= 32) { rx->st.packets_bad++; rx->mode = 0; return false; }
        memcpy(rx->pkt + 25 * rx->pkt_frames, b, 25);
        rx->pkt_frames++;
        return true;
    }
    int len = 25 * rx->pkt_frames + c;
    if (c < 1 || c > 25 || len < 3) { rx->st.packets_bad++; rx->mode = 0; return false; }
    memcpy(rx->pkt + 25 * rx->pkt_frames, b, (size_t)c);
    rx->pkt_frames++;
    rx->mode = 0;
    if (m17_crc(rx->pkt, (size_t)len) != 0) { rx->st.packets_bad++; return false; }
    rx->st.packets_ok++;
    if (rx->have_lsf) {
        ev_from_lsf(rx, rx->lsf, M17_EV_PACKET);
        if (rx->ev.encryption != M17_ENC_NONE) return true;   /* the spec: discard */
    } else {
        memset(&rx->ev, 0, sizeof rx->ev);
        rx->ev.kind = M17_EV_PACKET; strcpy(rx->ev.src, "?"); strcpy(rx->ev.dst, "?");
        rx->ev.freq_offset_hz = rx->freq_hz;
    }
    m17_event_t *e = &rx->ev;
    e->frames = (uint16_t)rx->pkt_frames; e->len = (uint16_t)(len - 2);
    e->ber = rx->ber_sum / (float)rx->ber_n;
    /* data type specifier: UTF-8 layout, 1..4 bytes */
    const uint8_t *p = rx->pkt; int n = len - 2, hl = 1; uint32_t v = p[0];
    if (p[0] >= 0xC0 && p[0] < 0xE0) { hl = 2; v = p[0] & 0x1Fu; }
    else if (p[0] >= 0xE0 && p[0] < 0xF0) { hl = 3; v = p[0] & 0x0Fu; }
    else if (p[0] >= 0xF0 && p[0] < 0xF8) { hl = 4; v = p[0] & 0x07u; }
    else if (p[0] >= 0x80) hl = 0;
    for (int i = 1; i < hl && i < n; ++i) v = v << 6 | (p[i] & 0x3Fu);
    e->proto = hl ? v : 0xFFFFFFFFu;
    if (hl && e->proto == 5) clean_text(p + hl, n - hl, e->text);
    emit(rx);
    return true;
}

static bool decode_frame(m17_rx_t *rx, frame_t *f)
{
    float a = f->a, b = f->b;
    if (fabsf(a) < 1e-6f) return false;
    rx->freq_hz = (rx->invert ? -b : b) * 800.0f;
    float eye = 0;
    for (int k = 0; k < NSYM; ++k) {
        float y = (ring_at(rx, f->t, (float)(k + 1) * SPS) - b) / a;
        { float ay = fabsf(y), dd = ay >= 2 ? ay - 3 : ay - 1; eye += dd * dd; }
        float m = y >= 1 ? 0.0f : y <= -1 ? 1.0f : (1 - y) * 0.5f;
        float ay = fabsf(y), l = ay >= 3 ? 1.0f : ay <= 1 ? 0.0f : (ay - 1) * 0.5f;
        rx->soft[2 * k] = m; rx->soft[2 * k + 1] = l;
    }
    /* A new transmission's sync in noise: the payload symbols are not near +-1 / +-3
     * (mean squared distance: a real frame < 0.5 even at a CNR of 4 dB, noise mostly
     * > 0.6). Skip the FEC for those (CPU); frames expected in a transmission are
     * always decoded. */
    bool expected = rx->mode && (f->fly || fabsf(pos_diff(f->t, rx->next_t)) <= 4);
    if (!expected && eye > EYE_MAX * NSYM) { rx->st.eye_rejects++; return false; }
    for (int i = 0; i < NBITS; ++i) {
        float s = rx->soft[i];
        if (m17_rand_bit(i)) s = 1 - s;
        rx->t3[rx->il[i]] = s;
    }
    bool ok = f->type == T_LSF ? decode_lsf(rx, f) : f->type == T_STR ? decode_stream(rx, f) : decode_packet(rx, f);
    if (ok && rx->mode) {
        rx->next_t = pos_add(f->t, FRAME_SAMPLES);
        if (!f->fly) { rx->missed_run = 0; rx->a_s = 0.7f * rx->a_s + 0.3f * f->a; rx->b_s = 0.7f * rx->b_s + 0.3f * f->b; }
    }
    return ok;
}

/* ------------------------------------------------------------ sync search */
/* Pearson correlation of the 8 symbols ending at sample n with each sync burst
 * (nt patterns); the line fit (scale, DC) is left in rx->fit_* for fit_for(). */
static void correlate(m17_rx_t *rx, uint32_t n, float r[T_N], int nt)
{
    float *x = rx->fit_x, m = 0;
    for (int k = 0; k < 8; ++k) {
        uint32_t i = n - (uint32_t)rx->off_i[k];
        float f = rx->off_f[k];
        x[k] = rx->ring[i & (RING - 1)] * (1 - f) + rx->ring[(i - 1) & (RING - 1)] * f;
        m += x[k];
    }
    m *= 0.125f;
    float v = 0;
    for (int k = 0; k < 8; ++k) { x[k] -= m; v += x[k] * x[k]; }
    float is = 1.0f / (sqrtf(v) + 1e-9f);
    for (int t = 0; t < nt; ++t) {
        float c = 0;
        for (int k = 0; k < 8; ++k) c += x[k] * rx->pat[t][k];
        rx->fit_c[t] = c;
        r[t] = c * is * rx->ipnorm[t];
    }
    for (int t = nt; t < T_N; ++t) r[t] = -1;
    rx->fit_m = m;
}

static void fit_for(const m17_rx_t *rx, int t, float *a, float *b)
{
    *a = rx->fit_c[t] * rx->ipnorm[t] * rx->ipnorm[t];
    *b = rx->fit_m - *a * rx->pmean[t];
}

static void found_sync(m17_rx_t *rx, frame_t *c)
{
    rx->st.syncs++;
    if (c->type == T_EOT) {                            /* end of transmission near the expected sync */
        if (rx->mode && fabsf(pos_diff(c->t, rx->next_t)) < 4) { end_transmission(rx); rx->mode = 0; }
        return;
    }
    bool expected = rx->mode && fabsf(pos_diff(c->t, rx->next_t)) <= 4 && c->type == (rx->mode == 1 ? T_STR : T_PKT);
    if (rx->mode && c->type != T_LSF && !expected) return;   /* in a transmission: only at the expected place */
    if (!expected && c->r < SYNC_THR_IDLE) return;     /* elsewhere: a stricter match (CPU: noise makes many) */
    int w = rx->nq;                                    /* queue it; when full, over the weakest */
    if (w == 8) { w = 0; for (int i = 1; i < 8; ++i) if (rx->q[i].r < rx->q[w].r) w = i; if (rx->q[w].r >= c->r) return; }
    else rx->nq++;
    rx->q[w] = *c; rx->q[w].active = true;
}

static bool queued_near(const m17_rx_t *rx, pos_t t)
{
    for (int i = 0; i < rx->nq; ++i) if (fabsf(pos_diff(rx->q[i].t, t)) < 4) return true;
    return false;
}

static void sample(m17_rx_t *rx, float y)
{
    uint32_t n = rx->n;
    rx->ring[n & (RING - 1)] = y;
    rx->n = n + 1;
    if (n < 64) return;
    float r[T_N];
    correlate(rx, n, r, rx->mode ? T_N : T_EOT);       /* the EOT marker only ends a transmission */
    int bt = 0;
    for (int t = 1; t < T_N; ++t) if (r[t] > r[bt]) bt = t;
    /* peak tracking: the best correlation above threshold, refined by a parabola */
    if (rx->cand_wait_next) { rx->cand_rnext = r[rx->cand.type]; rx->cand_wait_next = false; }
    if (r[bt] >= SYNC_THR && (!rx->cand.active || r[bt] > rx->cand.r)) {
        rx->cand.active = true; rx->cand.t.i = n; rx->cand.t.f = 0; rx->cand.type = bt; rx->cand.r = r[bt];
        fit_for(rx, bt, &rx->cand.a, &rx->cand.b); rx->cand.fly = false;
        rx->cand_rprev = rx->rprev[bt]; rx->cand_wait_next = true;
    }
    for (int t = 0; t < T_N; ++t) rx->rprev[t] = r[t];
    if (rx->cand.active && (int32_t)(n - rx->cand.t.i) >= 3) {
        float rm = rx->cand_rprev, r0 = rx->cand.r, rp = rx->cand_rnext, den = rm - 2 * r0 + rp;
        float d = den < -1e-6f ? 0.5f * (rm - rp) / den : 0.0f;
        if (d > 0.5f) d = 0.5f;
        if (d < -0.5f) d = -0.5f;
        rx->cand.t = pos_add(rx->cand.t, d);
        found_sync(rx, &rx->cand);
        rx->cand.active = false;
    }
    /* flywheel: in a transmission, a frame without its sync is decoded where it belongs */
    if (rx->mode && (int32_t)(n - rx->next_t.i) > 5 && !queued_near(rx, rx->next_t)) {
        if (++rx->missed_run > 6) { end_transmission(rx); rx->mode = 0; }
        else {
            frame_t f = { true, rx->next_t, rx->mode == 1 ? T_STR : T_PKT, 0, rx->a_s, rx->b_s, true };
            if (rx->nq < 8) rx->q[rx->nq++] = f;
            rx->next_t = pos_add(rx->next_t, FRAME_SAMPLES);   /* the next one, if this is not decoded either */
        }
    }
    /* decode the earliest candidate whose payload is in; a frame that decodes drops the
     * candidates inside it (sync patterns in its payload) */
    for (;;) {
        int e = -1;
        for (int i = 0; i < rx->nq; ++i) if (e < 0 || pos_diff(rx->q[i].t, rx->q[e].t) < 0) e = i;
        if (e < 0 || pos_diff((pos_t){ n, 0.0f }, rx->q[e].t) < 184 * SPS + 2) break;
        frame_t f = rx->q[e];
        rx->q[e] = rx->q[--rx->nq];
        if (decode_frame(rx, &f)) {
            for (int i = 0; i < rx->nq;) {
                float dt = pos_diff(rx->q[i].t, f.t);
                if (dt > 2 && dt < 188 * SPS) rx->q[i] = rx->q[--rx->nq];
                else ++i;
            }
        }
    }
}

/* atan2 to about 1e-5 rad (0.05 Hz here): a polynomial for atan on [0, 1] + octants */
static float fast_atan2(float y, float x)
{
    float ax = fabsf(x), ay = fabsf(y), mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
    if (mx == 0) return 0;
    float z = mn / mx, z2 = z * z;
    float r = z * (0.99997726f + z2 * (-0.33262347f + z2 * (0.19354346f + z2 * (-0.11643287f + z2 * (0.05265332f + z2 * -0.01172120f)))));
    if (ay > ax) r = 1.57079633f - r;
    if (x < 0) r = 3.14159265f - r;
    return y < 0 ? -r : r;
}

/* symmetric FIR over the linear window w[0..n-1] (oldest first) */
static inline float fir_sym(const float *h, const float *w, int n)
{
    float acc = h[n / 2] * w[n / 2];
    for (int k = 0; k < n / 2; ++k) acc += h[k] * (w[k] + w[n - 1 - k]);
    return acc;
}

void m17_rx_process(m17_rx_t *rx, const int16_t *iq, size_t n)
{
    const float K = (float)(M17_FS / (2.0 * M_PI) / 800.0);
    for (size_t i = 0; i < n; ++i) {
        rx->st.samples++;
        int p = rx->hpos;                                /* channel low-pass */
        rx->hre[p] = rx->hre[p + CH_TAPS] = iq[2 * i];
        rx->him[p] = rx->him[p + CH_TAPS] = iq[2 * i + 1];
        if (++p == CH_TAPS) p = 0;
        rx->hpos = p;
        float re = fir_sym(rx->ch, rx->hre + p, CH_TAPS), im = fir_sym(rx->ch, rx->him + p, CH_TAPS);
        float dr = re * rx->pre + im * rx->pim, di = im * rx->pre - re * rx->pim;   /* discriminator */
        rx->pre = re; rx->pim = im;
        float fr = fast_atan2(di, dr) * K;
        if (rx->invert) fr = -fr;
        p = rx->dpos;                                    /* RRC matched filter */
        rx->dhist[p] = rx->dhist[p + RRC_TAPS] = fr;
        if (++p == RRC_TAPS) p = 0;
        rx->dpos = p;
        sample(rx, fir_sym(rx->rrc, rx->dhist + p, RRC_TAPS));
    }
}
