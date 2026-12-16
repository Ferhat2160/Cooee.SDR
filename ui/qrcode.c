/* qrcode.c — QR code encoder, byte mode, level M, versions 1-3 (see qrcode.h). GPLv3. */
#include "qrcode.h"

#include <string.h>

#define N QR_MAX_SIZE

/* level M, one block each: data and error-correction codewords per version */
static const uint8_t DATA_CW[4] = { 0, 16, 28, 44 };
static const uint8_t ECC_CW[4]  = { 0, 10, 16, 26 };

/* ---- GF(256), polynomial x^8 + x^4 + x^3 + x^2 + 1 (0x11D) */
static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = (uint8_t)((a << 1) ^ (a & 0x80 ? 0x1D : 0));
        b >>= 1;
    }
    return r;
}

void qr_rs_ecc(const uint8_t *data, int ndata, uint8_t *ecc, int necc)
{
    /* generator: (x - a^0)(x - a^1)...(x - a^(necc-1)), a = 2; g[0] is the x^(necc-1) term
     * (the leading 1 is implicit) */
    uint8_t g[32];
    memset(g, 0, sizeof g);
    g[necc - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < necc; ++i) {
        for (int j = 0; j < necc; ++j) {
            g[j] = gf_mul(g[j], root);
            if (j + 1 < necc) g[j] ^= g[j + 1];
        }
        root = gf_mul(root, 2);
    }
    memset(ecc, 0, (size_t)necc);
    for (int i = 0; i < ndata; ++i) {                  /* long division, remainder in ecc */
        uint8_t f = data[i] ^ ecc[0];
        memmove(ecc, ecc + 1, (size_t)necc - 1);
        ecc[necc - 1] = 0;
        for (int j = 0; j < necc; ++j) ecc[j] ^= gf_mul(g[j], f);
    }
}

uint16_t qr_format_bits(int ecl_bits, int mask)
{
    int d = (ecl_bits << 3) | mask, r = d;
    for (int i = 0; i < 10; ++i) r = (r << 1) ^ ((r >> 9) & 1 ? 0x537 : 0);
    return (uint16_t)(((d << 10) | (r & 0x3FF)) ^ 0x5412);
}

/* ---- the symbol: m = module colours, fn = function-pattern modules (not data) */
typedef struct { int n; uint8_t m[N][N], fn[N][N]; } sym_t;

static void setf(sym_t *s, int r, int c, int dark) { s->m[r][c] = (uint8_t)dark; s->fn[r][c] = 1; }

static void finder(sym_t *s, int r0, int c0)           /* 7x7 + separator, centre (r0, c0) */
{
    for (int dr = -4; dr <= 4; ++dr)
        for (int dc = -4; dc <= 4; ++dc) {
            int r = r0 + dr, c = c0 + dc;
            if (r < 0 || r >= s->n || c < 0 || c >= s->n) continue;
            int d = dr < 0 ? -dr : dr, e = dc < 0 ? -dc : dc, k = d > e ? d : e;
            setf(s, r, c, k != 2 && k != 4);
        }
}

static void format(sym_t *s, int mask)                  /* level M: ecl bits 00 */
{
    uint16_t b = qr_format_bits(0, mask);
    int n = s->n;
#define BIT(i) ((b >> (i)) & 1)
    for (int i = 0; i <= 5; ++i) setf(s, i, 8, BIT(i));
    setf(s, 7, 8, BIT(6)); setf(s, 8, 8, BIT(7)); setf(s, 8, 7, BIT(8));
    for (int i = 9; i < 15; ++i) setf(s, 8, 14 - i, BIT(i));
    for (int i = 0; i < 8; ++i) setf(s, 8, n - 1 - i, BIT(i));
    for (int i = 8; i < 15; ++i) setf(s, n - 15 + i, 8, BIT(i));
    setf(s, n - 8, 8, 1);                               /* the dark module */
#undef BIT
}

static void function_patterns(sym_t *s, int ver)
{
    int n = s->n;
    memset(s->m, 0, sizeof s->m); memset(s->fn, 0, sizeof s->fn);
    for (int i = 0; i < n; ++i) { setf(s, 6, i, i % 2 == 0); setf(s, i, 6, i % 2 == 0); }   /* timing */
    finder(s, 3, 3); finder(s, 3, n - 4); finder(s, n - 4, 3);
    if (ver >= 2) {                                     /* one alignment pattern, centre (n-7, n-7) */
        int a = n - 7;
        for (int dr = -2; dr <= 2; ++dr)
            for (int dc = -2; dc <= 2; ++dc) {
                int d = dr < 0 ? -dr : dr, e = dc < 0 ? -dc : dc;
                setf(s, a + dr, a + dc, (d > e ? d : e) != 1);
            }
    }
    format(s, 0);                                       /* reserves the format areas */
}

static void place(sym_t *s, const uint8_t *cw, int ncw)
{
    int n = s->n, i = 0;
    for (int right = n - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;                      /* skip the vertical timing column */
        for (int v = 0; v < n; ++v)
            for (int j = 0; j < 2; ++j) {
                int c = right - j, up = ((right + 1) & 2) == 0;
                int r = up ? n - 1 - v : v;
                if (s->fn[r][c]) continue;
                int bit = i < ncw * 8 ? (cw[i >> 3] >> (7 - (i & 7))) & 1 : 0;   /* remainder bits: 0 */
                s->m[r][c] = (uint8_t)bit;
                ++i;
            }
    }
}

static int mask_bit(int mask, int r, int c)
{
    switch (mask) {
    case 0: return (r + c) % 2 == 0;
    case 1: return r % 2 == 0;
    case 2: return c % 3 == 0;
    case 3: return (r + c) % 3 == 0;
    case 4: return (r / 2 + c / 3) % 2 == 0;
    case 5: return (r * c) % 2 + (r * c) % 3 == 0;
    case 6: return ((r * c) % 2 + (r * c) % 3) % 2 == 0;
    default: return ((r + c) % 2 + (r * c) % 3) % 2 == 0;
    }
}

static void apply_mask(sym_t *s, int mask)
{
    for (int r = 0; r < s->n; ++r)
        for (int c = 0; c < s->n; ++c)
            if (!s->fn[r][c] && mask_bit(mask, r, c)) s->m[r][c] ^= 1;
}

static int penalty(const sym_t *s)
{
    int n = s->n, p = 0, dark = 0;
    for (int pass = 0; pass < 2; ++pass)                /* rows, then columns */
        for (int a = 0; a < n; ++a) {
            int run = 1;
            for (int b = 0; b < n; ++b) {
                int v = pass ? s->m[b][a] : s->m[a][b];
                if (b > 0) {
                    int u = pass ? s->m[b - 1][a] : s->m[a][b - 1];
                    if (v == u) { if (++run == 5) p += 3; else if (run > 5) p += 1; }
                    else run = 1;
                }
                /* 1:1:3:1:1 with 4 light modules before or after */
                if (b + 10 < n) {
                    static const uint8_t P1[11] = { 1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0 };
                    static const uint8_t P2[11] = { 0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1 };
                    int m1 = 1, m2 = 1;
                    for (int k = 0; k < 11; ++k) {
                        int w = pass ? s->m[b + k][a] : s->m[a][b + k];
                        m1 &= w == P1[k]; m2 &= w == P2[k];
                    }
                    p += 40 * (m1 + m2);
                }
            }
        }
    for (int r = 0; r < n; ++r)
        for (int c = 0; c < n; ++c) {
            dark += s->m[r][c];
            if (r + 1 < n && c + 1 < n) {
                int v = s->m[r][c];
                if (s->m[r][c + 1] == v && s->m[r + 1][c] == v && s->m[r + 1][c + 1] == v) p += 3;
            }
        }
    int pct = dark * 100 / (n * n), dev = pct > 50 ? pct - 50 : 50 - pct;
    return p + 10 * (dev / 5);
}

int qr_encode(const char *text, uint8_t out[QR_MAX_SIZE * QR_MAX_SIZE], int *size)
{
    size_t len = strlen(text);
    int ver = 1;
    while (ver <= 3 && (int)len > DATA_CW[ver] - 2) ++ver;   /* 4-bit mode + 8-bit count: 12 bits */
    if (ver > 3) return 0;
    int nd = DATA_CW[ver], ne = ECC_CW[ver];

    /* data codewords: 0100 (byte mode), count, bytes, 0000 terminator, pad EC 11 EC 11 ... */
    uint8_t cw[44 + 26];
    memset(cw, 0, sizeof cw);
    int bit = 0;
#define PUT(v, nb) do { for (int k_ = (nb) - 1; k_ >= 0; --k_, ++bit) if (((v) >> k_) & 1) cw[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7)); } while (0)
    PUT(4, 4);
    PUT((int)len, 8);
    for (size_t i = 0; i < len; ++i) PUT((uint8_t)text[i], 8);
    int term = nd * 8 - bit; if (term > 4) term = 4;
    bit += term;
    bit = (bit + 7) & ~7;
    for (int i = bit / 8, k = 0; i < nd; ++i, ++k) cw[i] = k % 2 ? 0x11 : 0xEC;
#undef PUT
    qr_rs_ecc(cw, nd, cw + nd, ne);

    static sym_t s, best;                               /* 2 x 1.7 KB: off the stack */
    int bp = -1;
    s.n = 17 + 4 * ver;
    for (int mask = 0; mask < 8; ++mask) {
        function_patterns(&s, ver);
        place(&s, cw, nd + ne);
        apply_mask(&s, mask);
        format(&s, mask);
        int p = penalty(&s);
        if (bp < 0 || p < bp) { bp = p; best = s; }
    }
    *size = best.n;
    for (int r = 0; r < best.n; ++r)
        for (int c = 0; c < best.n; ++c) out[r * best.n + c] = best.m[r][c];
    return ver;
}
