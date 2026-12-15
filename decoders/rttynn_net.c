/* rttynn_net.c — RTTY-DEEP model inference and front end (see rttynn_net.h).
 *
 * A hand port of tools/rtty_nn/rttynn.py (front_end, normalise, Net); the host
 * test (host/test_rttynn.c) checks it against the Python output in
 * host/rttynn_golden.bin.
 *
 * Buffers (T input frames, T1 = conv1 rows, N = output frames):
 *   the input: the caller's ring of half-float frames, read in place (and
 *                normalised on the fly) while the run lasts
 *   x[N][48]     residual stream
 *   o[N][48]     attention output / conv module output
 *   k[N][12], v[N][12]  one head's keys and values
 * x, o, k and v are adjacent: the noise estimate uses them as scratch first.
 * The conv frontend (group norm over the whole window) would need ~330 KB for
 * its feature maps, so it is computed three times, a row at a time: once for
 * the first group norm's statistics, once for the second's, and once for the
 * output. Everything else works on tiles of TT frames, so the weights (in
 * flash) are read once per tile and the scratch is small.
 */
#include "rttynn_net.h"

#include <math.h>
#include <string.h>

#define D    48
#define FF   96
#define NB   3
#define NH   4
#define HD   12
#define KDW  15
#define C1   12
#define C2   24
#define NBIN RTTYNN_NBINS
#define F1   13           /* frequency columns after conv1 */
#define F2   7            /* after conv2 */
#define G1   6            /* group norm groups: 2 channels each */
#define G2   8            /* 3 channels each */
#define NCLS RTTYNN_NCLS
/* the converted weights live in AXI SRAM on the radio (DTCM is full) */
#if defined(__arm__) && !defined(NN_NO_AXI)
#define RAM_AXI __attribute__((section(".axisram")))
#else
#define RAM_AXI
#endif
#define WFMAX (C2 * F2)     /* longest matrix row */
#define TT   32           /* frames per tile */
#define TC   8            /* conv2 rows per step of the second and third pass (~3 ms) */
#define TR   64           /* conv1 rows per step of the first pass */

/* ================================================================ front end */

#define FIR_N  241
#define DEC    20
#define WIN    24
#define HOPD   6
#define NFFT   64

void rttynn_fe_init(rttynn_fe_t *fe, float centre_hz)
{
    memset(fe, 0, sizeof *fe);
    const double pi = 3.14159265358979323846;
    double w = -2.0 * pi * centre_hz / RTTYNN_FS;
    fe->lo_re = 1.0f; fe->lo_im = 0.0f;
    fe->rot_re = (float)cos(w); fe->rot_im = (float)sin(w);
    /* windowed sinc, as rttynn.fir(): 2 fc sinc(2 fc x) * blackman, sum 1 */
    double fc = 330.0 / RTTYNN_FS, sum = 0, hd[FIR_N];
    for (int i = 0; i < FIR_N; ++i) {
        double x = i - (FIR_N - 1) / 2.0, a = 2 * pi * fc * x;
        double s = x == 0 ? 2 * fc : sin(a) / (pi * x);
        double bw = 0.42 - 0.5 * cos(2 * pi * i / (FIR_N - 1)) + 0.08 * cos(4 * pi * i / (FIR_N - 1));
        hd[i] = s * bw; sum += hd[i];
    }
    for (int i = 0; i < FIR_N; ++i) fe->h[i] = (float)(hd[i] / sum);
    /* periodic Hann x e^{-2 pi i k n / 64}, k = -12..12 */
    for (int b = 0; b < NBIN; ++b)
        for (int n = 0; n < WIN; ++n) {
            double hw = 0.5 - 0.5 * cos(2 * pi * n / WIN), ph = -2 * pi * (b - NBIN / 2) * n / NFFT;
            fe->tw[b][n][0] = (float)(hw * cos(ph));
            fe->tw[b][n][1] = (float)(hw * sin(ph));
        }
}

int rttynn_fe_push(rttynn_fe_t *fe, const float *x, int n, float *frames, int max)
{
    int nf = 0;
    for (int i = 0; i < n; ++i) {
        /* mix: z = x * lo, lo *= rot */
        float s = x[i];
        int p = fe->zp;
        fe->zr[p] = fe->zr[p + 256] = s * fe->lo_re;
        fe->zi[p] = fe->zi[p + 256] = s * fe->lo_im;
        float re = fe->lo_re * fe->rot_re - fe->lo_im * fe->rot_im;
        float im = fe->lo_re * fe->rot_im + fe->lo_im * fe->rot_re;
        if (++fe->lo_n >= 256) {                 /* hold |lo| at 1 */
            float g = 1.0f / sqrtf(re * re + im * im);
            re *= g; im *= g; fe->lo_n = 0;
        }
        fe->lo_re = re; fe->lo_im = im;
        fe->zp = (p + 1) & 255;
        if (++fe->nin < FIR_N || (fe->nin - FIR_N) % DEC) continue;
        /* low pass over the last 241 samples: [p + 16 .. p + 256] */
        const float *zr = fe->zr + p + 256 - (FIR_N - 1), *zi = fe->zi + p + 256 - (FIR_N - 1);
        float ar = 0, ai = 0;
        for (int k = 0; k < FIR_N; ++k) { ar += fe->h[k] * zr[k]; ai += fe->h[k] * zi[k]; }
        int q = fe->bp;
        fe->br[q] = fe->br[q + 32] = ar;
        fe->bi[q] = fe->bi[q + 32] = ai;
        fe->bp = (q + 1) & 31;
        if (++fe->nout < WIN || (fe->nout - WIN) % HOPD) continue;
        if (nf >= max) continue;
        const float *br = fe->br + q + 32 - (WIN - 1), *bi = fe->bi + q + 32 - (WIN - 1);
        float *out = frames + (size_t)nf * NBIN;
        for (int b = 0; b < NBIN; ++b) {
            float sr = 0, si = 0;
            for (int k = 0; k < WIN; ++k) {
                float c = fe->tw[b][k][0], d = fe->tw[b][k][1];
                sr += br[k] * c - bi[k] * d;
                si += br[k] * d + bi[k] * c;
            }
            out[b] = sqrtf(sr * sr + si * si);
        }
        nf++;
    }
    return nf;
}

/* ================================================================ weights */

typedef struct { const float *s; const int8_t *q; } q8_t;   /* w[r][c] = q[r][c] * s[r] */

typedef struct {
    const float *ffn_g[2], *ffn_b[2], *ffn_b1[2], *ffn_b2[2];
    q8_t ffn_w1[2], ffn_w2[2];
    const float *att_g, *att_b, *in_b, *out_b;
    q8_t in_w, out_w;
    const float *cv_g, *cv_b, *pwi_b, *dw_w, *dw_b, *pwo_b;
    q8_t pwi_w, pwo_w;
    const float *fin_g, *fin_b;
} blk_w_t;

static struct {
    const float *c1, *gn1_g, *gn1_b, *gn2_g, *gn2_b;
    q8_t c2, ip;
    const float *ip_b, *in_g, *in_b, *pe_div;
    blk_w_t blk[NB];
    const float *on_g, *on_b, *cls_b;
    q8_t cls;
    int ok;                     /* 0 unknown, 1 good, -1 bad */
} W;

extern const uint8_t rttynn_model_blob[], rttynn_model_blob_end[];

static uint32_t crc32_buf(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;               /* bitwise: run once, no table in RAM */
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}

static const uint8_t *s_cur;
static const float *take(size_t n) { const float *r = (const float *)(const void *)s_cur; s_cur += n * 4; return r; }
static q8_t takeq(size_t rows, size_t cols)
{
    q8_t w;
    w.s = take(rows);
    w.q = (const int8_t *)s_cur;
    s_cur += (rows * cols + 3) & ~(size_t)3;
    return w;
}

bool rttynn_model_ok(void)
{
    if (W.ok) return W.ok > 0;
    W.ok = -1;
    const uint8_t *b = rttynn_model_blob;
    size_t len = (size_t)(rttynn_model_blob_end - rttynn_model_blob);
    if (len < 48 || memcmp(b, "RNN1", 4) != 0) return false;
    uint32_t nb, crc;
    memcpy(&nb, b + 4, 4); memcpy(&crc, b + 8, 4);
    if ((size_t)nb + 12 != len || crc32_buf(b + 12, nb) != crc) return false;
    static const int32_t want[9] = { D, FF, NH, NB, KDW, C1, C2, NBIN, NCLS };
    if (memcmp(b + 12, want, sizeof want) != 0) return false;

    s_cur = b + 12 + sizeof want;
    W.c1 = take(C1 * 9);           W.gn1_g = take(C1); W.gn1_b = take(C1);
    W.c2 = takeq(C2, C1 * 9);      W.gn2_g = take(C2); W.gn2_b = take(C2);
    W.ip = takeq(D, C2 * F2);      W.ip_b = take(D);
    W.in_g = take(D);              W.in_b = take(D);
    W.pe_div = take(D / 2);
    for (int i = 0; i < NB; ++i) {
        blk_w_t *k = &W.blk[i];
        for (int f = 0; f < 2; ++f) {
            if (f == 1) {           /* ffn1, attention, conv, ffn2: as export.py */
                k->att_g = take(D);  k->att_b = take(D);
                k->in_w = takeq(3 * D, D);  k->in_b = take(3 * D);
                k->out_w = takeq(D, D);     k->out_b = take(D);
                k->cv_g = take(D);   k->cv_b = take(D);
                k->pwi_w = takeq(2 * D, D); k->pwi_b = take(2 * D);
                k->dw_w = take(D * KDW);    k->dw_b = take(D);
                k->pwo_w = takeq(D, D);     k->pwo_b = take(D);
            }
            k->ffn_g[f] = take(D);  k->ffn_b[f] = take(D);
            k->ffn_w1[f] = takeq(FF, D); k->ffn_b1[f] = take(FF);
            k->ffn_w2[f] = takeq(D, FF); k->ffn_b2[f] = take(D);
        }
        k->fin_g = take(D); k->fin_b = take(D);
    }
    W.on_g = take(D); W.on_b = take(D);
    W.cls = takeq(NCLS, D); W.cls_b = take(NCLS);
    if (s_cur != b + len) return false;
    W.ok = 1;
    return true;
}

/* ================================================================ the network */

enum { ST_IDLE, ST_NORM, ST_GN1, ST_GN2, ST_PROJ, ST_FFN1, ST_KV, ST_ATT, ST_OUTP, ST_CVIN, ST_DW, ST_CVOUT, ST_FFN2, ST_OUT };

typedef struct { float n, mean, m2; } stat_t;

struct rttynn_net {
    int max_frames, nmax;
    int T, T1, N;               /* input frames, conv1 rows, output frames of this run */
    int st, blk, head, t0;      /* stage, block, head, next tile start */
    float *logp;
    float *x, *o, *k, *v, *sc;              /* sc: [2N + 32] attention scores / depthwise column */
    const rttynn_half_t *ring;              /* input frames: ring[(start + i) % cap] */
    int cap, start;
    float rnoise;                           /* 1 / noise estimate */
    uint8_t *best, *conf;
    stat_t s1[G1], s2[G2];
    float m1[G1], r1[G1], m2[G2], r2[G2];   /* group norm mean, 1/std */
    float c1r[3][C1][F1 + 2];               /* conv1 rows 2h-1..2h+1, zero padded */
    int c1_last;                            /* the conv1 row in c1r[2] */
    float c2r[C2][F2];
    float c2w[C2][C1 * 9];                  /* conv2 weights, dequantised */
    float feat[4][C2 * F2];
    float ln[TT][D];
    float h[TT][FF];
    float q[TT][HD];
};

static size_t al8(size_t n) { return (n + 7) & ~(size_t)7; }

size_t rttynn_net_size(int max_frames)
{
    size_t n = (size_t)rttynn_out_frames(max_frames);
    size_t act = n * (2 * D + 2 * HD), in = (size_t)max_frames * NBIN;   /* x..v; the noise estimate's scratch */
    return al8(sizeof(rttynn_net_t)) + al8((act > in ? act : in) * 4) + 2 * al8(n) + al8((2 * n + 32) * 4);
}

rttynn_net_t *rttynn_net_init(void *mem, int max_frames)
{
    if (!rttynn_model_ok() || max_frames < 8) return NULL;
    uint8_t *p = mem;
    rttynn_net_t *net = (rttynn_net_t *)(void *)p; p += al8(sizeof *net);
    memset(net, 0, sizeof *net);
    int n = rttynn_out_frames(max_frames);
    net->max_frames = max_frames; net->nmax = n;
    net->x = (float *)(void *)p;
    net->o = net->x + (size_t)n * D;
    net->k = net->o + (size_t)n * D;
    net->v = net->k + (size_t)n * HD;
    size_t act = (size_t)n * (2 * D + 2 * HD), in = (size_t)max_frames * NBIN;
    p += al8((act > in ? act : in) * 4);
    net->best = p;                  p += al8((size_t)n);
    net->conf = p;                  p += al8((size_t)n);
    net->sc = (float *)(void *)p;
    net->st = ST_IDLE;
    return net;
}

void rttynn_net_begin(rttynn_net_t *net, const rttynn_half_t *ring, int cap, int start, int T, float *logp)
{
    if (T > net->max_frames) T = net->max_frames;
    if (T < 8) { net->N = 0; net->st = ST_IDLE; return; }
    if (T > cap) T = cap;
    net->ring = ring; net->cap = cap; net->start = start % cap;
    net->T = T; net->T1 = (T - 1) / 2 + 1; net->N = rttynn_out_frames(T);
    net->logp = logp;
    net->st = ST_NORM; net->blk = 0; net->head = 0; net->t0 = 0;
}

bool rttynn_net_busy(const rttynn_net_t *net) { return net->st != ST_IDLE; }

void rttynn_net_cancel(rttynn_net_t *net) { net->st = ST_IDLE; net->N = 0; }

const uint8_t *rttynn_net_best(const rttynn_net_t *net, int *n) { *n = net->N; return net->best; }

const uint8_t *rttynn_net_conf(const rttynn_net_t *net) { return net->conf; }

float rttynn_net_noise(const rttynn_net_t *net) { return 1.0f / net->rnoise; }

const char *rttynn_net_stage(const rttynn_net_t *net)
{
    static const char *const n[] = { "idle", "norm", "gn1", "gn2", "proj", "ffn1", "kv", "att", "outp", "cvin", "dw", "cvout", "ffn2", "out" };
    return n[net->st];
}

int rttynn_net_units(int T)
{
    int t1 = (T - 1) / 2 + 1, n = rttynn_out_frames(T), tiles = (n + TT - 1) / TT;
    int ctiles = (n + TC - 1) / TC;
    return 1 + (t1 + TR - 1) / TR + 2 * ctiles + NB * (tiles * (1 + 2 * NH + 4) + D / 16) + tiles;
}

/* ---------------------------------------------------------------- kernels */

/* exp(x): 2^n * e^r, r in [-ln2/2, ln2/2], degree-6 polynomial; relative
 * error ~2e-7 (expf from newlib-nano costs ~10x more on the M7) */
static inline float fexp(float x)
{
    if (x < -87.0f) return 0.0f;
    if (x > 88.0f) x = 88.0f;
    float n = rintf(x * 1.44269504f);
    float r = (x - n * 0.693145752f) - n * 1.42860677e-6f;
    float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.166666672f + r * (0.0416666232f + r * (0.00833336823f + r * 0.00138888892f)))));
    union { float f; int32_t i; } u = { p };
    u.i += (int32_t)((uint32_t)(int32_t)n << 23);
    return u.f;
}

static float sigm(float x) { return 1.0f / (1.0f + fexp(-x)); }

static void layernorm(float *y, const float *x, const float *g, const float *b)
{
    float m = 0, v = 0;
    for (int i = 0; i < D; ++i) m += x[i];
    m /= D;
    for (int i = 0; i < D; ++i) { float d = x[i] - m; v += d * d; }
    v /= D;
    float r = 1.0f / sqrtf(v + 1e-5f);
    for (int i = 0; i < D; ++i) y[i] = (x[i] - m) * r * g[i] + b[i];
}

static q8_t q8_rows(q8_t w, int row0, int ni) { w.s += row0; w.q += (size_t)row0 * ni; return w; }

/* y[t][o] = b[o] + s[o] * sum_i x[t][i] q[o][i] for t < nt, o < no (rows of
 * ni <= WFMAX). For each 4 output rows the int8 weights are converted to float
 * once (wf, scaled), then used for all nt frames: blocks of 4 frames x 4
 * outputs, 8 float loads per 16 multiply-adds. */
static void linear(float *y, int ys, const float *x, int xs, int nt, q8_t w, const float *b, int ni, int no)
{
    static float wf[4][WFMAX] RAM_AXI;
    int o = 0;
    for (; o + 4 <= no; o += 4) {
        for (int r = 0; r < 4; ++r) {
            const int8_t *wq = w.q + (size_t)(o + r) * ni;
            const float s = w.s[o + r];
            for (int i = 0; i < ni; ++i) wf[r][i] = (float)wq[i] * s;
        }
        const float *w0 = wf[0], *w1 = wf[1], *w2 = wf[2], *w3 = wf[3];
        const float b0 = b[o], b1 = b[o + 1], b2 = b[o + 2], b3 = b[o + 3];
        int t = 0;
        for (; t + 4 <= nt; t += 4) {
            const float *x0 = x + (size_t)t * xs, *x1 = x0 + xs, *x2 = x1 + xs, *x3 = x2 + xs;
            float a00 = b0, a01 = b1, a02 = b2, a03 = b3, a10 = b0, a11 = b1, a12 = b2, a13 = b3;
            float a20 = b0, a21 = b1, a22 = b2, a23 = b3, a30 = b0, a31 = b1, a32 = b2, a33 = b3;
            for (int i = 0; i < ni; ++i) {
                float v0 = x0[i], v1 = x1[i], v2 = x2[i], v3 = x3[i];
                float c0 = w0[i], c1 = w1[i], c2 = w2[i], c3 = w3[i];
                a00 += v0 * c0; a01 += v0 * c1; a02 += v0 * c2; a03 += v0 * c3;
                a10 += v1 * c0; a11 += v1 * c1; a12 += v1 * c2; a13 += v1 * c3;
                a20 += v2 * c0; a21 += v2 * c1; a22 += v2 * c2; a23 += v2 * c3;
                a30 += v3 * c0; a31 += v3 * c1; a32 += v3 * c2; a33 += v3 * c3;
            }
            float *y0 = y + (size_t)t * ys + o, *y1 = y0 + ys, *y2 = y1 + ys, *y3 = y2 + ys;
            y0[0] = a00; y0[1] = a01; y0[2] = a02; y0[3] = a03;
            y1[0] = a10; y1[1] = a11; y1[2] = a12; y1[3] = a13;
            y2[0] = a20; y2[1] = a21; y2[2] = a22; y2[3] = a23;
            y3[0] = a30; y3[1] = a31; y3[2] = a32; y3[3] = a33;
        }
        for (; t < nt; ++t) {
            const float *x0 = x + (size_t)t * xs;
            float a0 = b0, a1 = b1, a2 = b2, a3 = b3;
            for (int i = 0; i < ni; ++i) {
                float v = x0[i];
                a0 += v * w0[i]; a1 += v * w1[i]; a2 += v * w2[i]; a3 += v * w3[i];
            }
            float *y0 = y + (size_t)t * ys + o;
            y0[0] = a0; y0[1] = a1; y0[2] = a2; y0[3] = a3;
        }
    }
    for (; o < no; ++o) {
        const int8_t *wr = w.q + (size_t)o * ni;
        for (int i = 0; i < ni; ++i) wf[0][i] = (float)wr[i] * w.s[o];
        for (int t = 0; t < nt; ++t) {
            const float *xr = x + (size_t)t * xs;
            float a = b[o];
            for (int i = 0; i < ni; ++i) a += xr[i] * wf[0][i];
            y[(size_t)t * ys + o] = a;
        }
    }
}


/* add a row's values (n of them) to running statistics (Chan et al.) */
static void stat_add(stat_t *s, const float *a, int n, int stride, int cnt)
{
    float m = 0, m2 = 0;
    for (int c = 0; c < cnt; ++c) for (int i = 0; i < n; ++i) m += a[c * stride + i];
    m /= (float)(n * cnt);
    for (int c = 0; c < cnt; ++c) for (int i = 0; i < n; ++i) { float d = a[c * stride + i] - m; m2 += d * d; }
    float nb = (float)(n * cnt), nn = s->n + nb, d = m - s->mean;
    s->mean += d * nb / nn;
    s->m2 += m2 + d * d * s->n * nb / nn;
    s->n = nn;
}

static void stat_end(const stat_t *s, float *mean, float *rstd)
{
    *mean = s->mean;
    *rstd = 1.0f / sqrtf(s->m2 / s->n + 1e-5f);
}

/* ---------------------------------------------------------------- frontend */

/* k-th smallest of a[0..n) (rearranges a) */
static float select_k(float *a, int n, int k)
{
    int lo = 0, hi = n - 1;
    while (hi > lo) {
        int mid = lo + (hi - lo) / 2;
        float p0 = a[lo], p1 = a[mid], p2 = a[hi];          /* median of three */
        float piv = p0 < p1 ? (p1 < p2 ? p1 : p0 < p2 ? p2 : p0) : (p0 < p2 ? p0 : p1 < p2 ? p2 : p1);
        int i = lo, j = hi;
        while (i <= j) {
            while (a[i] < piv) i++;
            while (a[j] > piv) j--;
            if (i <= j) { float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (k <= j) hi = j;
        else if (k >= i) lo = i;
        else return a[k];
    }
    return a[k];
}

static const rttynn_half_t *frame(const rttynn_net_t *net, int i)
{
    int k = net->start + i;
    if (k >= net->cap) k -= net->cap;
    return net->ring + (size_t)k * NBIN;
}

/* noise = max(q25 / 0.7586, max / 1000, 1e-9); the input is log1p(spec / noise) */
static void st_norm(rttynn_net_t *net)
{
    const int n = net->T * NBIN;
    float *a = net->x, mx = 0;                        /* x, o, k, v: >= n floats */
    for (int t = 0; t < net->T; ++t) {
        const rttynn_half_t *f = frame(net, t);
        for (int b = 0; b < NBIN; ++b) { float v = f[b]; a[t * NBIN + b] = v; if (v > mx) mx = v; }
    }
    float pos = 0.25f * (float)(n - 1);
    int k = (int)pos;
    float frac = pos - (float)k;
    float q = select_k(a, n, k);
    if (frac > 0 && k + 1 < n) {                      /* linear interpolation, as torch.quantile */
        float nx = a[k + 1];
        for (int i = k + 2; i < n; ++i) if (a[i] < nx) nx = a[i];
        q += frac * (nx - q);
    }
    float noise = q / 0.7585276164f;
    if (noise < mx * 1e-3f) noise = mx * 1e-3f;
    if (noise < 1e-9f) noise = 1e-9f;
    net->rnoise = 1.0f / noise;
}

/* conv1 row r (raw, before group norm) into out[C1][F1 + 2]: columns 1..F1,
 * with 0 and F1 + 1 left for conv2's zero padding */
static void conv1_row(const rttynn_net_t *net, int r, float out[C1][F1 + 2])
{
    float pad[3][NBIN + 3];                     /* input rows 2r-1..2r+1, zero padded */
    for (int kh = 0; kh < 3; ++kh) {
        int ih = 2 * r - 1 + kh;
        pad[kh][0] = pad[kh][NBIN + 1] = pad[kh][NBIN + 2] = 0;
        if (ih < 0 || ih >= net->T) memset(&pad[kh][1], 0, sizeof(float) * NBIN);
        else {
            const rttynn_half_t *f = frame(net, ih);
            for (int b = 0; b < NBIN; ++b) pad[kh][1 + b] = log1pf((float)f[b] * net->rnoise);
        }
    }
    for (int c = 0; c < C1; ++c) {
        const float *w = W.c1 + c * 9;
        const float w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3], w4 = w[4], w5 = w[5], w6 = w[6], w7 = w[7], w8 = w[8];
        out[c][0] = out[c][F1 + 1] = 0;
        for (int f = 0; f < F1; ++f) {
            const float *a = &pad[0][2 * f], *b = &pad[1][2 * f], *d = &pad[2][2 * f];
            out[c][f + 1] = a[0] * w0 + a[1] * w1 + a[2] * w2 + b[0] * w3 + b[1] * w4 + b[2] * w5
                          + d[0] * w6 + d[1] * w7 + d[2] * w8;
        }
    }
}

/* conv1 row r after group norm and ReLU; zeros outside 0..T1-1 (conv2's padding) */
static void conv1n_row(const rttynn_net_t *net, int r, float out[C1][F1 + 2])
{
    if (r < 0 || r >= net->T1) { memset(out, 0, sizeof(float) * C1 * (F1 + 2)); return; }
    conv1_row(net, r, out);
    for (int c = 0; c < C1; ++c) {
        int g = c / 2;
        float a = net->r1[g] * W.gn1_g[c], b = W.gn1_b[c] - net->m1[g] * a;
        for (int f = 1; f <= F1; ++f) { float y = out[c][f] * a + b; out[c][f] = y > 0 ? y : 0; }
    }
}

/* conv2 row h (raw): net->c2r[C2][F2]. Consecutive rows share a conv1 row. */
static void conv2_row(rttynn_net_t *net, int h)
{
    int kh0 = 0;
    if (net->c1_last == 2 * h - 1) {
        memcpy(net->c1r[0], net->c1r[2], sizeof net->c1r[0]);
        kh0 = 1;
    }
    for (int kh = kh0; kh < 3; ++kh) conv1n_row(net, 2 * h - 1 + kh, net->c1r[kh]);
    net->c1_last = 2 * h + 1;
    for (int c = 0; c < C2; ++c) {
        const float *w = net->c2w[c];
        float acc[F2] = { 0 };
        for (int ci = 0; ci < C1; ++ci)
            for (int kh = 0; kh < 3; ++kh) {
                const float *ir = net->c1r[kh][ci];
                const float w0 = w[ci * 9 + kh * 3], w1 = w[ci * 9 + kh * 3 + 1], w2 = w[ci * 9 + kh * 3 + 2];
#pragma GCC unroll 7
                for (int f = 0; f < F2; ++f) acc[f] += ir[2 * f] * w0 + ir[2 * f + 1] * w1 + ir[2 * f + 2] * w2;
            }
        for (int f = 0; f < F2; ++f) net->c2r[c][f] = acc[f];
    }
}

static void st_gn1(rttynn_net_t *net, int r0, int nr)
{
    if (r0 == 0) {
        memset(net->s1, 0, sizeof net->s1);
        for (int c = 0; c < C2; ++c)            /* conv2's weights as floats, for this run */
            for (int i = 0; i < C1 * 9; ++i) net->c2w[c][i] = W.c2.q[c * C1 * 9 + i] * W.c2.s[c];
    }
    for (int r = r0; r < r0 + nr; ++r) {
        conv1_row(net, r, net->c1r[0]);
        for (int g = 0; g < G1; ++g) stat_add(&net->s1[g], &net->c1r[0][2 * g][1], F1, F1 + 2, 2);
    }
    if (r0 + nr >= net->T1)
        for (int g = 0; g < G1; ++g) stat_end(&net->s1[g], &net->m1[g], &net->r1[g]);
}

static void st_gn2(rttynn_net_t *net, int t0, int nt)
{
    if (t0 == 0) { memset(net->s2, 0, sizeof net->s2); net->c1_last = -100; }
    for (int h = t0; h < t0 + nt; ++h) {
        conv2_row(net, h);
        for (int g = 0; g < G2; ++g) stat_add(&net->s2[g], net->c2r[3 * g], F2, F2, 3);
    }
    if (t0 + nt >= net->N)
        for (int g = 0; g < G2; ++g) stat_end(&net->s2[g], &net->m2[g], &net->r2[g]);
}

/* features (c * 7 + f) -> linear -> layer norm -> + position -> x, 4 frames
 * at a time (the linear is cheaper on blocks of 4) */
static void st_proj(rttynn_net_t *net, int t0, int nt)
{
    if (t0 == 0) net->c1_last = -100;
    for (int t = 0; t < nt; t += 4) {
        int n4 = nt - t < 4 ? nt - t : 4;
        for (int u = 0; u < n4; ++u) {
            conv2_row(net, t0 + t + u);
            float *feat = net->feat[u];
            for (int c = 0; c < C2; ++c) {
                int g = c / 3;
                float a = net->r2[g] * W.gn2_g[c], b = W.gn2_b[c] - net->m2[g] * a;
                for (int f = 0; f < F2; ++f) { float y = net->c2r[c][f] * a + b; feat[c * F2 + f] = y > 0 ? y : 0; }
            }
        }
        linear(&net->ln[0][0], D, &net->feat[0][0], C2 * F2, n4, W.ip, W.ip_b, C2 * F2, D);
        for (int u = 0; u < n4; ++u) {
            int tt = t0 + t + u;
            float *xr = net->x + (size_t)tt * D;
            layernorm(xr, net->ln[u], W.in_g, W.in_b);
            for (int i = 0; i < D / 2; ++i) {
                float ang = (float)tt * W.pe_div[i];
                xr[2 * i] += sinf(ang);
                xr[2 * i + 1] += cosf(ang);
            }
        }
    }
}

/* ---------------------------------------------------------------- blocks */

static void st_ffn(rttynn_net_t *net, int f, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    float *x = net->x + (size_t)t0 * D;
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], x + t * D, k->ffn_g[f], k->ffn_b[f]);
    linear(&net->h[0][0], FF, &net->ln[0][0], D, nt, k->ffn_w1[f], k->ffn_b1[f], D, FF);
    for (int t = 0; t < nt; ++t)
        for (int i = 0; i < FF; ++i) { float u = net->h[t][i]; net->h[t][i] = u * sigm(u); }
    linear(&net->ln[0][0], D, &net->h[0][0], FF, nt, k->ffn_w2[f], k->ffn_b2[f], FF, D);
    for (int t = 0; t < nt; ++t)
        for (int i = 0; i < D; ++i) x[t * D + i] += 0.5f * net->ln[t][i];
    if (f == 1)                                 /* end of the block: final norm */
        for (int t = 0; t < nt; ++t) {
            float tmp[D];
            memcpy(tmp, x + t * D, sizeof tmp);
            layernorm(x + t * D, tmp, k->fin_g, k->fin_b);
        }
}

/* keys and values of head `head` for frames t0.. */
static void st_kv(rttynn_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, k->att_g, k->att_b);
    int hk = D + net->head * HD, hv = 2 * D + net->head * HD;
    linear(net->k + (size_t)t0 * HD, HD, &net->ln[0][0], D, nt, q8_rows(k->in_w, hk, D), k->in_b + hk, D, HD);
    linear(net->v + (size_t)t0 * HD, HD, &net->ln[0][0], D, nt, q8_rows(k->in_w, hv, D), k->in_b + hv, D, HD);
}

static void st_att(rttynn_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    const int N = net->N, hq = net->head * HD;
    const float scale = 0.288675135f;           /* 1 / sqrt(12) */
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, k->att_g, k->att_b);
    linear(&net->q[0][0], HD, &net->ln[0][0], D, nt, q8_rows(k->in_w, hq, D), k->in_b + hq, D, HD);
    /* two query frames per pass over the keys and values (half the loads; the
     * keys and values of a head, 13 KB each at 8 s, mostly stay in the 16 KB
     * D-cache: blocking by keys was slower here, see CW-DEEP's);
     * scores in sc[0..N) and sc[N + 16..2N + 16) */
    float *s0 = net->sc, *s1 = net->sc + N + 16;
    for (int t = 0; t < nt; t += 2) {
        const int two = t + 1 < nt;
        float qa[HD], qb[HD], aa[HD], ab[HD];
        for (int i = 0; i < HD; ++i) { qa[i] = net->q[t][i] * scale; qb[i] = two ? net->q[t + 1][i] * scale : 0; }
        float ma = -INFINITY, mb = -INFINITY;
        for (int j = 0; j < N; ++j) {
            const float *kr = net->k + (size_t)j * HD;
            float sa = 0, sb = 0, ta = 0, tb = 0, ua = 0, ub = 0;   /* six chains: the FPU need not wait on each add */
#pragma GCC unroll 4
            for (int i = 0; i < HD; i += 3) {
                sa += qa[i] * kr[i]; sb += qb[i] * kr[i];
                ta += qa[i + 1] * kr[i + 1]; tb += qb[i + 1] * kr[i + 1];
                ua += qa[i + 2] * kr[i + 2]; ub += qb[i + 2] * kr[i + 2];
            }
            sa += ta + ua; sb += tb + ub;
            s0[j] = sa; s1[j] = sb;
            if (sa > ma) ma = sa;
            if (sb > mb) mb = sb;
        }
        float suma = 0, sumb = 0;
        for (int j = 0; j < N; ++j) {
            s0[j] = fexp(s0[j] - ma); suma += s0[j];
            s1[j] = fexp(s1[j] - mb); sumb += s1[j];
        }
#pragma GCC unroll 12
        for (int i = 0; i < HD; ++i) aa[i] = ab[i] = 0;
        for (int j = 0; j < N; ++j) {
            const float *vr = net->v + (size_t)j * HD;
            float pa = s0[j], pb = s1[j];
#pragma GCC unroll 12
            for (int i = 0; i < HD; ++i) { float vv = vr[i]; aa[i] += pa * vv; ab[i] += pb * vv; }
        }
        float ra = 1.0f / suma, rb = 1.0f / sumb;
        float *oa = net->o + (size_t)(t0 + t) * D + hq;
        for (int i = 0; i < HD; ++i) oa[i] = aa[i] * ra;
        if (two) {
            float *ob = oa + D;
            for (int i = 0; i < HD; ++i) ob[i] = ab[i] * rb;
        }
    }
}

static void st_outp(rttynn_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    linear(&net->ln[0][0], D, net->o + (size_t)t0 * D, D, nt, k->out_w, k->out_b, D, D);
    float *x = net->x + (size_t)t0 * D;
    for (int t = 0; t < nt; ++t)
        for (int i = 0; i < D; ++i) x[t * D + i] += net->ln[t][i];
}

/* conv module, first half: o = GLU(pointwise_in(LN(x))) */
static void st_cvin(rttynn_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, k->cv_g, k->cv_b);
    linear(&net->h[0][0], FF, &net->ln[0][0], D, nt, k->pwi_w, k->pwi_b, D, 2 * D);
    for (int t = 0; t < nt; ++t) {
        float *orow = net->o + (size_t)(t0 + t) * D;
        for (int i = 0; i < D; ++i) orow[i] = net->h[t][i] * sigm(net->h[t][D + i]);
    }
}

/* depthwise conv (15 taps, pad 7) + SiLU over the whole sequence, in place,
 * channels c0.. (16 a step), one at a time through a zero-padded copy of its column */
static void st_dw(rttynn_net_t *net, int c0, int nc)
{
    const blk_w_t *k = &W.blk[net->blk];
    const int N = net->N, P = KDW / 2;
    float *col = net->sc;                       /* [N + 14] */
    for (int c = c0; c < c0 + nc; ++c) {
        float w[KDW];
        memcpy(w, k->dw_w + c * KDW, sizeof w);
        const float bc = k->dw_b[c];
        for (int j = 0; j < P; ++j) col[j] = col[N + P + j] = 0;
        for (int t = 0; t < N; ++t) col[P + t] = net->o[(size_t)t * D + c];
        for (int t = 0; t < N; ++t) {
            const float *xc = col + t;
            float s = 0;
#pragma GCC unroll 15
            for (int j = 0; j < KDW; ++j) s += xc[j] * w[j];
            s += bc;
            net->o[(size_t)t * D + c] = s * sigm(s);
        }
    }
}

static void st_cvout(rttynn_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    linear(&net->ln[0][0], D, net->o + (size_t)t0 * D, D, nt, k->pwo_w, k->pwo_b, D, D);
    float *x = net->x + (size_t)t0 * D;
    for (int t = 0; t < nt; ++t)
        for (int i = 0; i < D; ++i) x[t * D + i] += net->ln[t][i];
}

static void st_out(rttynn_net_t *net, int t0, int nt)
{
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, W.on_g, W.on_b);
    linear(&net->h[0][0], FF, &net->ln[0][0], D, nt, W.cls, W.cls_b, D, NCLS);
    for (int t = 0; t < nt; ++t) {
        const float *z = net->h[t];
        int bi = 0;
        for (int c = 1; c < NCLS; ++c) if (z[c] > z[bi]) bi = c;
        net->best[t0 + t] = (uint8_t)bi;
        float s = 0;
        for (int c = 0; c < NCLS; ++c) s += fexp(z[c] - z[bi]);
        net->conf[t0 + t] = (uint8_t)(255.0f / s + 0.5f);       /* probability of the best class */
        if (net->logp) {
            float ls = logf(s);
            for (int c = 0; c < NCLS; ++c) net->logp[(size_t)(t0 + t) * NCLS + c] = z[c] - z[bi] - ls;
        }
    }
}

/* one step of the current stage; advances the stage machine */
static void step1(rttynn_net_t *net)
{
    const int N = net->N;
    int len = net->st == ST_GN1 ? net->T1 : net->st == ST_DW ? D : N;
    int tile = net->st == ST_GN1 ? TR : net->st == ST_DW ? 16 : (net->st == ST_GN2 || net->st == ST_PROJ) ? TC : TT;
    int t0 = net->t0, nt = len - t0 < tile ? len - t0 : tile;
    bool tiled = true;
    switch (net->st) {
    case ST_NORM:  st_norm(net); tiled = false; break;
    case ST_GN1:   st_gn1(net, t0, nt); break;
    case ST_GN2:   st_gn2(net, t0, nt); break;
    case ST_PROJ:  st_proj(net, t0, nt); break;
    case ST_FFN1:  st_ffn(net, 0, t0, nt); break;
    case ST_KV:    st_kv(net, t0, nt); break;
    case ST_ATT:   st_att(net, t0, nt); break;
    case ST_OUTP:  st_outp(net, t0, nt); break;
    case ST_CVIN:  st_cvin(net, t0, nt); break;
    case ST_DW:    st_dw(net, t0, nt); break;
    case ST_CVOUT: st_cvout(net, t0, nt); break;
    case ST_FFN2:  st_ffn(net, 1, t0, nt); break;
    case ST_OUT:   st_out(net, t0, nt); break;
    default: return;
    }
    if (tiled) {
        net->t0 += nt;
        if (net->t0 < len) return;
    }
    net->t0 = 0;
    switch (net->st) {          /* next stage */
    case ST_NORM:  net->st = ST_GN1; break;
    case ST_GN1:   net->st = ST_GN2; break;
    case ST_GN2:   net->st = ST_PROJ; break;
    case ST_PROJ:  net->st = ST_FFN1; break;
    case ST_FFN1:  net->st = ST_KV; net->head = 0; break;
    case ST_KV:    net->st = ST_ATT; break;
    case ST_ATT:
        if (++net->head < NH) net->st = ST_KV;
        else net->st = ST_OUTP;
        break;
    case ST_OUTP:  net->st = ST_CVIN; break;
    case ST_CVIN:  net->st = ST_DW; break;
    case ST_DW:    net->st = ST_CVOUT; break;
    case ST_CVOUT: net->st = ST_FFN2; break;
    case ST_FFN2:
        if (++net->blk < NB) net->st = ST_FFN1;
        else net->st = ST_OUT;
        break;
    case ST_OUT:   net->st = ST_IDLE; break;
    }
}

bool rttynn_net_step(rttynn_net_t *net, int units)
{
    while (units-- > 0 && net->st != ST_IDLE) step1(net);
    return net->st == ST_IDLE;
}
