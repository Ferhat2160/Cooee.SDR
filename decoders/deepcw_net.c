/* deepcw_net.c — DeepCW narrow model inference (see deepcw_net.h).
 *
 * A hand port of the ONNX graph exported from DeepCW's PyTorch model; the
 * layer order and constants follow that graph (tools/deepcw_export.py checks
 * the constants hard-wired here and runs the graph itself for the host test).
 *
 * Buffers (N = output frames):
 *   x[N][64]   residual stream
 *   o[N][64]   attention output / conv module output; the frontend's
 *              feature maps live here first
 *   k[N][16], v[N][16]  one head's keys and values
 * Everything else works on tiles of TT frames, so the weights (in flash) are
 * read once per tile and the scratch is small.
 */
#include "deepcw_net.h"

#include <math.h>
#include <string.h>

#define D    64
#define FF   128
#define NB   3
#define NH   4
#define HD   16
#define KDW  15
/* the converted weights live in AXI SRAM on the radio (DTCM is full) */
#if defined(__arm__) && !defined(NN_NO_AXI)
#define RAM_AXI __attribute__((section(".axisram")))
#else
#define RAM_AXI
#endif
#define WFMAX FF     /* longest matrix row */
#define QB   8            /* attention: queries per pass over the keys */
#define KB   64           /* attention: keys per block (4 KB at 16 floats) */
#define TT   32           /* frames per tile: weights are read from flash once per tile */
#define C1   12
#define C2   24

extern const uint8_t deepcw_model_blob[], deepcw_model_blob_end[];

/* the matrices are int8 in flash, with a float scale per output row:
 * w[r][c] = q[r][c] * s[r] (tools/deepcw_export.py) */
typedef struct { const float *s; const int8_t *q; } q8_t;

/* ------------------------------------------------------------- weights */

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
    const float *c1, *gn1_g, *gn1_b, *c2, *gn2_g, *gn2_b, *qs1, *qs2;
    const float *ip_b, *in_g, *in_b, *pe_exp;
    q8_t ip_w, cls_w;
    blk_w_t blk[NB];
    const float *on_g, *on_b, *cls_b;
    int ok;                     /* 0 unknown, 1 good, -1 bad */
} W;

static uint32_t crc32_buf(const uint8_t *p, size_t n)
{
    static uint32_t tab[256];
    if (!tab[1])
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = tab[(c ^ *p++) & 0xFF] ^ (c >> 8);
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

bool deepcw_model_ok(void)
{
    if (W.ok) return W.ok > 0;
    W.ok = -1;
    const uint8_t *b = deepcw_model_blob;
    size_t len = (size_t)(deepcw_model_blob_end - deepcw_model_blob);
    if (len < 12 || memcmp(b, "DCW3", 4) != 0) return false;
    uint32_t nb, crc;
    memcpy(&nb, b + 4, 4); memcpy(&crc, b + 8, 4);
    if ((size_t)nb + 12 != len || crc32_buf(b + 12, nb) != crc) return false;

    s_cur = b + 12;
    W.c1 = take(C1 * 9);       W.gn1_g = take(C1); W.gn1_b = take(C1);
    W.c2 = take(C2 * C1 * 9);  W.gn2_g = take(C2); W.gn2_b = take(C2);
    W.qs1 = take(1);           W.qs2 = take(1);
    W.ip_w = takeq(D, C2);     W.ip_b = take(D);
    W.in_g = take(D);          W.in_b = take(D);
    W.pe_exp = take(D / 2);
    for (int i = 0; i < NB; ++i) {
        blk_w_t *k = &W.blk[i];
        for (int f = 0; f < 2; ++f) {
            if (f == 1) {           /* ffn1, attention, conv, ffn2: as the .bin */
                k->att_g = take(D);  k->att_b = take(D);
                k->in_w = takeq(3 * D, D); k->in_b = take(3 * D);
                k->out_w = takeq(D, D);    k->out_b = take(D);
                k->cv_g = take(D);   k->cv_b = take(D);
                k->pwi_w = takeq(2 * D, D); k->pwi_b = take(2 * D);
                k->dw_w = take(D * KDW);     k->dw_b = take(D);
                k->pwo_w = takeq(D, D);     k->pwo_b = take(D);
            }
            k->ffn_g[f] = take(D);  k->ffn_b[f] = take(D);
            k->ffn_w1[f] = takeq(FF, D); k->ffn_b1[f] = take(FF);
            k->ffn_w2[f] = takeq(D, FF); k->ffn_b2[f] = take(D);
        }
        k->fin_g = take(D); k->fin_b = take(D);
    }
    W.on_g = take(D); W.on_b = take(D);
    W.cls_w = takeq(DEEPCW_NCLS, D); W.cls_b = take(DEEPCW_NCLS);
    if (s_cur != b + len) return false;
    W.ok = 1;
    return true;
}

/* ---------------------------------------------------------- the network */

enum { ST_IDLE, ST_FRONT, ST_CONV2, ST_PROJ, ST_FFN1, ST_KV, ST_ATT, ST_OUTP, ST_CVIN, ST_DW, ST_CVOUT, ST_FFN2, ST_OUT };

struct deepcw_net {
    int max_frames, nmax;
    int T, N;                   /* input frames, output frames of this run */
    int st, blk, head, t0;      /* stage, block, head, next tile start */
    float *logp;
    float *x, *o, *k, *v, *spec;
    uint8_t *best;
    float ln[TT][D];
    float h[TT][FF];
    float q[TT][HD];
    float pe_rot[D / 2][2];     /* cos, sin of each position frequency: one frame's turn */
    float *sc;                  /* [nmax + 16] attention scores / depthwise column */
};

static size_t al8(size_t n) { return (n + 7) & ~(size_t)7; }

size_t deepcw_net_size(int max_frames)
{
    size_t n = (size_t)deepcw_out_frames(max_frames);
    return al8(sizeof(deepcw_net_t)) + 2 * al8(n * D * 4) + 2 * al8(n * HD * 4)
         + al8((size_t)max_frames * DEEPCW_NBINS * 4) + al8(n) + al8(QB * (n + 16) * 4);
}

deepcw_net_t *deepcw_net_init(void *mem, int max_frames)
{
    if (!deepcw_model_ok() || max_frames < 3) return NULL;
    uint8_t *p = mem;
    deepcw_net_t *net = (deepcw_net_t *)(void *)p; p += al8(sizeof *net);
    memset(net, 0, sizeof *net);
    int n = deepcw_out_frames(max_frames);
    net->max_frames = max_frames; net->nmax = n;
    net->x = (float *)(void *)p;    p += al8((size_t)n * D * 4);
    net->o = (float *)(void *)p;    p += al8((size_t)n * D * 4);
    net->k = (float *)(void *)p;    p += al8((size_t)n * HD * 4);
    net->v = (float *)(void *)p;    p += al8((size_t)n * HD * 4);
    net->spec = (float *)(void *)p; p += al8((size_t)max_frames * DEEPCW_NBINS * 4);
    net->best = p;                  p += al8((size_t)n);
    net->sc = (float *)(void *)p;
    net->st = ST_IDLE;
    return net;
}

void *deepcw_net_scratch(deepcw_net_t *net, size_t *bytes)
{
    *bytes = (size_t)net->nmax * D * 4 * 2;        /* x and o are adjacent */
    return net->x;
}

void deepcw_net_begin(deepcw_net_t *net, const float *spec, int T, float *logp)
{
    if (T > net->max_frames) T = net->max_frames;
    if (T < 6) { net->N = 0; net->st = ST_IDLE; return; }
    memcpy(net->spec, spec, (size_t)T * DEEPCW_NBINS * 4);
    net->T = T; net->N = deepcw_out_frames(T);
    net->logp = logp;
    net->st = ST_FRONT; net->blk = 0; net->head = 0; net->t0 = 0;
}

bool deepcw_net_busy(const deepcw_net_t *net) { return net->st != ST_IDLE; }

void deepcw_net_cancel(deepcw_net_t *net) { net->st = ST_IDLE; net->N = 0; }

const uint8_t *deepcw_net_best(const deepcw_net_t *net, int *n) { *n = net->N; return net->best; }

const char *deepcw_net_stage(const deepcw_net_t *net)
{
    static const char *const n[] = { "idle", "front", "conv2", "proj", "ffn1", "kv", "att", "outp", "cvin", "dw", "cvout", "ffn2", "out" };
    return n[net->st];
}

int deepcw_net_units(int T)
{
    int n = deepcw_out_frames(T), tiles = (n + TT - 1) / TT;
    return 2 + tiles + NB * (tiles * (1 + 2 * NH + 4) + D / 16) + tiles;
}

/* --- kernels */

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


static float qdq(float x, float s)
{
    float q = rintf(x / s);
    if (q < 0) q = 0;
    if (q > 255) q = 255;
    return q * s;
}

/* group norm over n channels of len values each (one group; channel c at
 * a + c * stride), then the per-channel affine and ReLU */
static void groupnorm_relu(float *a, int n, int len, int stride, const float *g, const float *b)
{
    float m = 0, v = 0;           /* float: the M7 build has no double FPU */
    for (int c = 0; c < n; ++c) for (int i = 0; i < len; ++i) m += a[c * stride + i];
    m /= (float)(n * len);
    for (int c = 0; c < n; ++c) for (int i = 0; i < len; ++i) { float d = a[c * stride + i] - m; v += d * d; }
    v /= (float)(n * len);
    float r = 1.0f / sqrtf(v + 1e-5f);
    for (int c = 0; c < n; ++c) {
        float ga = r * g[c], gb = b[c] - m * ga;
        for (int i = 0; i < len; ++i) {
            float y = a[c * stride + i] * ga + gb;
            a[c * stride + i] = y > 0 ? y : 0;
        }
    }
}

/* --- stages
 * The frontend's feature maps live in o (64 N floats; N >= 3):
 *   a1 [12][N + 2][2]  conv1 out, a zero row before and after each channel (conv2's padding)
 *   a2 [24][N]         conv2 out
 * and the zero-padded input [2N + 1][5] in x (free until the projection). */

static float *a1_of(deepcw_net_t *net) { return net->o; }
static float *a2_of(deepcw_net_t *net) { return net->o + C1 * (net->N + 2) * 2; }

/* quantise, pad, conv1 (1->12, 3x3, stride 2x2, pad 1), group norm, quantise */
static void st_front(deepcw_net_t *net)
{
    const int T = net->T, N = net->N;
    float *pin = net->x;                    /* row r = input frame r - 1, columns 0 and 4 zero */
    for (int r = 0; r < 2 * N + 1; ++r) {
        float *pr = pin + r * 5;
        int ih = r - 1;
        pr[0] = pr[4] = 0;
        for (int b = 0; b < 3; ++b) pr[1 + b] = ih >= 0 && ih < T ? qdq(net->spec[ih * 3 + b], W.qs1[0]) : 0;
    }
    float *a1 = a1_of(net);
    for (int c = 0; c < C1; ++c) {
        const float *w = W.c1 + c * 9;
        const float w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3], w4 = w[4], w5 = w[5], w6 = w[6], w7 = w[7], w8 = w[8];
        float *ac = a1 + c * (N + 2) * 2;
        ac[0] = ac[1] = ac[(N + 1) * 2] = ac[(N + 1) * 2 + 1] = 0;
        for (int h = 0; h < N; ++h) {
            const float *r0 = pin + 2 * h * 5, *r1 = r0 + 5, *r2 = r1 + 5;   /* input rows 2h-1 .. 2h+1 */
            ac[(h + 1) * 2]     = r0[0] * w0 + r0[1] * w1 + r0[2] * w2 + r1[0] * w3 + r1[1] * w4 + r1[2] * w5
                                + r2[0] * w6 + r2[1] * w7 + r2[2] * w8;
            ac[(h + 1) * 2 + 1] = r0[2] * w0 + r0[3] * w1 + r0[4] * w2 + r1[2] * w3 + r1[3] * w4 + r1[4] * w5
                                + r2[2] * w6 + r2[3] * w7 + r2[4] * w8;
        }
    }
    for (int g = 0; g < 6; ++g)
        groupnorm_relu(a1 + (2 * g * (N + 2) + 1) * 2, 2, N * 2, (N + 2) * 2, W.gn1_g + 2 * g, W.gn1_b + 2 * g);
    for (int c = 0; c < C1; ++c)
        for (int i = 2; i < (N + 1) * 2; ++i) a1[c * (N + 2) * 2 + i] = qdq(a1[c * (N + 2) * 2 + i], W.qs2[0]);
    for (int i = 0; i < D / 2; ++i) { net->pe_rot[i][0] = cosf(W.pe_exp[i]); net->pe_rot[i][1] = sinf(W.pe_exp[i]); }
}

/* conv2: 12->24, 3x3, stride 1x2, pad 1: [24][N] (one freq column: w = 0 sees
 * columns -1..1, and column -1 is padding), then group norm */
static void st_conv2(deepcw_net_t *net)
{
    const int N = net->N;
    const float *a1 = a1_of(net);
    float *a2 = a2_of(net);
    for (int c = 0; c < C2; ++c) {
        float w[C1 * 3][2];
        for (int k = 0; k < C1 * 3; ++k) { w[k][0] = W.c2[(c * C1 * 3 + k) * 3 + 1]; w[k][1] = W.c2[(c * C1 * 3 + k) * 3 + 2]; }
        float *out = a2 + c * N;
        for (int h = 0; h < N; ++h) {
            float s = 0;
            for (int ci = 0; ci < C1; ++ci) {
                const float *ir = a1 + (ci * (N + 2) + h) * 2;      /* padded rows h .. h+2 = input rows h-1 .. h+1 */
                const float (*wk)[2] = w + ci * 3;
                s += ir[0] * wk[0][0] + ir[1] * wk[0][1] + ir[2] * wk[1][0] + ir[3] * wk[1][1] + ir[4] * wk[2][0] + ir[5] * wk[2][1];
            }
            out[h] = s;
        }
    }
    for (int g = 0; g < 8; ++g) groupnorm_relu(a2 + g * 3 * N, 3, N, N, W.gn2_g + 3 * g, W.gn2_b + 3 * g);
}

/* projection, layer norm, position (turned frame by frame from the tile's first) */
static void st_proj(deepcw_net_t *net, int t0, int nt)
{
    const int N = net->N;
    const float *a2 = a2_of(net);
    float *f = &net->ln[0][0];                  /* [nt][24] */
    for (int t = 0; t < nt; ++t)
        for (int c = 0; c < C2; ++c) f[t * C2 + c] = a2[c * N + t0 + t];
    linear(&net->h[0][0], D, f, C2, nt, W.ip_w, W.ip_b, C2, D);
    float ps[D / 2], pc[D / 2];
    for (int i = 0; i < D / 2; ++i) { float a = (float)t0 * W.pe_exp[i]; ps[i] = sinf(a); pc[i] = cosf(a); }
    for (int t = 0; t < nt; ++t) {
        float *xr = net->x + (size_t)(t0 + t) * D;
        layernorm(xr, &net->h[0][0] + t * D, W.in_g, W.in_b);
        for (int i = 0; i < D / 2; ++i) {
            xr[2 * i] += ps[i];
            xr[2 * i + 1] += pc[i];
            float c = net->pe_rot[i][0], sn = net->pe_rot[i][1];
            float s2 = ps[i] * c + pc[i] * sn, c2 = pc[i] * c - ps[i] * sn;
            ps[i] = s2; pc[i] = c2;
        }
    }
}

static void st_ffn(deepcw_net_t *net, int f, int t0, int nt)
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
static void st_kv(deepcw_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, k->att_g, k->att_b);
    int hk = D + net->head * HD, hv = 2 * D + net->head * HD;
    linear(net->k + (size_t)t0 * HD, HD, &net->ln[0][0], D, nt, q8_rows(k->in_w, hk, D), k->in_b + hk, D, HD);
    linear(net->v + (size_t)t0 * HD, HD, &net->ln[0][0], D, nt, q8_rows(k->in_w, hv, D), k->in_b + hv, D, HD);
}

static void st_att(deepcw_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    const int N = net->N, hq = net->head * HD, NS = N + 16;
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, k->att_g, k->att_b);
    linear(&net->q[0][0], HD, &net->ln[0][0], D, nt, q8_rows(k->in_w, hq, D), k->in_b + hq, D, HD);
    /* QB queries at a time against KB keys at a time: one block of keys (or
     * values) comes from RAM once and serves all QB queries from the cache
     * (at 8 s each head's keys and values, 17 KB each, do not fit the 16 KB D-cache). Scores: sc[QB][N + 16]. */
    for (int u0 = 0; u0 < nt; u0 += QB) {
        const int nq = nt - u0 < QB ? nt - u0 : QB;
        float mx[QB], sum[QB], acc[QB][HD];
        for (int u = 0; u < nq; ++u) mx[u] = -INFINITY;
        for (int j0 = 0; j0 < N; j0 += KB) {
            const int j1 = N - j0 < KB ? N : j0 + KB;
            for (int u = 0; u < nq; ++u) {
                float q[HD];
                for (int i = 0; i < HD; ++i) q[i] = net->q[u0 + u][i] * (0.25f);
                float *s = net->sc + u * NS, m = mx[u];
                for (int j = j0; j < j1; ++j) {
                    const float *kr = net->k + (size_t)j * HD;
                    float p0 = 0, p1 = 0, p2 = 0, p3 = 0;   /* four chains: the FPU need not wait on each add */
#pragma GCC unroll 4
                    for (int i = 0; i < HD; i += 4) { p0 += q[i] * kr[i]; p1 += q[i + 1] * kr[i + 1]; p2 += q[i + 2] * kr[i + 2]; p3 += q[i + 3] * kr[i + 3]; }
                    float v = (p0 + p1) + (p2 + p3);
                    s[j] = v;
                    if (v > m) m = v;
                }
                mx[u] = m;
            }
        }
        for (int u = 0; u < nq; ++u) {
            float *s = net->sc + u * NS, m = mx[u], sm = 0;
            for (int j = 0; j < N; ++j) { s[j] = fexp(s[j] - m); sm += s[j]; }
            sum[u] = sm;
            for (int i = 0; i < HD; ++i) acc[u][i] = 0;
        }
        for (int j0 = 0; j0 < N; j0 += KB) {
            const int j1 = N - j0 < KB ? N : j0 + KB;
            for (int u = 0; u < nq; ++u) {
                const float *s = net->sc + u * NS;
                float a[HD];                            /* in registers for the block */
                for (int i = 0; i < HD; ++i) a[i] = acc[u][i];
                for (int j = j0; j < j1; ++j) {
                    const float *vr = net->v + (size_t)j * HD;
                    float p = s[j];
#pragma GCC unroll 16
                    for (int i = 0; i < HD; ++i) a[i] += p * vr[i];
                }
                for (int i = 0; i < HD; ++i) acc[u][i] = a[i];
            }
        }
        for (int u = 0; u < nq; ++u) {
            float r = 1.0f / sum[u];
            float *orow = net->o + (size_t)(t0 + u0 + u) * D + hq;
            for (int i = 0; i < HD; ++i) orow[i] = acc[u][i] * r;
        }
    }
}

static void st_outp(deepcw_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    linear(&net->ln[0][0], D, net->o + (size_t)t0 * D, D, nt, k->out_w, k->out_b, D, D);
    float *x = net->x + (size_t)t0 * D;
    for (int t = 0; t < nt; ++t)
        for (int i = 0; i < D; ++i) x[t * D + i] += net->ln[t][i];
}

/* conv module, first half: o = GLU(pointwise_in(LN(x))) */
static void st_cvin(deepcw_net_t *net, int t0, int nt)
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
static void st_dw(deepcw_net_t *net, int c0, int nc)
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

static void st_cvout(deepcw_net_t *net, int t0, int nt)
{
    const blk_w_t *k = &W.blk[net->blk];
    linear(&net->ln[0][0], D, net->o + (size_t)t0 * D, D, nt, k->pwo_w, k->pwo_b, D, D);
    float *x = net->x + (size_t)t0 * D;
    for (int t = 0; t < nt; ++t)
        for (int i = 0; i < D; ++i) x[t * D + i] += net->ln[t][i];
}

static void st_out(deepcw_net_t *net, int t0, int nt)
{
    for (int t = 0; t < nt; ++t) layernorm(net->ln[t], net->x + (size_t)(t0 + t) * D, W.on_g, W.on_b);
    linear(&net->h[0][0], FF, &net->ln[0][0], D, nt, W.cls_w, W.cls_b, D, DEEPCW_NCLS);
    for (int t = 0; t < nt; ++t) {
        const float *z = net->h[t];
        int bi = 0;
        for (int c = 1; c < DEEPCW_NCLS; ++c) if (z[c] > z[bi]) bi = c;
        net->best[t0 + t] = (uint8_t)bi;
        if (net->logp) {
            float s = 0;
            for (int c = 0; c < DEEPCW_NCLS; ++c) s += expf(z[c] - z[bi]);
            float ls = logf(s);
            for (int c = 0; c < DEEPCW_NCLS; ++c) net->logp[(size_t)(t0 + t) * DEEPCW_NCLS + c] = z[c] - z[bi] - ls;
        }
    }
}

/* one step of the current stage; advances the stage machine */
static void step1(deepcw_net_t *net)
{
    const int N = net->N;
    int len = net->st == ST_DW ? D : N, tile = net->st == ST_DW ? 16 : TT;
    int t0 = net->t0, nt = len - t0 < tile ? len - t0 : tile;
    bool tiled = true;
    switch (net->st) {
    case ST_FRONT: st_front(net); tiled = false; break;
    case ST_CONV2: st_conv2(net); tiled = false; break;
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
    case ST_FRONT: net->st = ST_CONV2; break;
    case ST_CONV2: net->st = ST_PROJ; break;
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

bool deepcw_net_step(deepcw_net_t *net, int units)
{
    while (units-- > 0 && net->st != ST_IDLE) step1(net);
    return net->st == ST_IDLE;
}
