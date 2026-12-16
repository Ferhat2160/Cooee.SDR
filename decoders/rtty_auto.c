/* rtty_auto.c — see rtty_auto.h. */
#include "rtty_auto.h"

#include <math.h>
#include <string.h>

#include "fft/kiss_fftr.h"

#define TWO_PI   6.28318530718f
#define FS8      8000                       /* spectrum and timing rate */
#define TICK_HZ  2000
#define HOP      (RTTY_AUTO_NFFT / 2)
#define NB       (RTTY_AUTO_NFFT / 2)
#define DF       ((float)FS8 / (float)RTTY_AUTO_NFFT)
#define EVAL_HOPS 8                         /* 0.512 s */
#define MIN_FRAMES 12
#define PEAK_MIN 3.16f                      /* 5 dB over the floor (3 bins) */
#define PAIR_RATIO 8.0f                     /* 9 dB */
#define MAXPK 24

static const float k_shift[] = { 85, 170, 200, 340, 425, 450, 850 };
static const float k_baud[] = { 45.45f, 50, 75, 100 };

void rtty_auto_default_cfg(rtty_auto_cfg_t *c)
{
    memset(c, 0, sizeof *c);
    c->sample_rate = 16000;
    c->fmin_hz = 200; c->fmax_hz = 3000;
    c->baud = 0; c->shift_hz = 0;
    c->centre_hz = 2210;
    c->reverse = -1;
    c->unshift_on_space = true;
    c->min_snr_db = RTTY_RX_DEFAULT_MIN_SNR;
}

static void fwd(const char *t, void *u)
{
    rtty_auto_t *a = (rtty_auto_t *)u;
    if (a->locked && !a->mute && a->cb) a->cb(t, a->user);
}

static bool same(float c1, float s1, float b1, float c2, float s2, float b2)
{
    float s = s1 > s2 ? s1 : s2;
    float tc = 0.08f * s, ts = 0.06f * s;
    if (tc < 8) tc = 8;
    if (ts < 8) ts = 8;
    if (fabsf(c1 - c2) > tc || fabsf(s1 - s2) > ts) return false;
    if (b1 > 0 && b2 > 0 && fabsf(b1 - b2) > 0.03f * b1) return false;
    return true;
}

/* ---- the decoder ---------------------------------------------------------- */
static void apply(rtty_auto_t *a, float c, float r, float s, float b)
{
    rtty_rx_status_t st; rtty_rx_get_status(&a->rx, &st);
    rtty_rx_cfg_t rc; rtty_rx_default_cfg(&rc);
    rc.sample_rate = a->cfg.sample_rate;
    rc.baud = b; rc.shift_hz = s; rc.center_hz = c;
    rc.reverse = a->cfg.reverse >= 0 ? a->cfg.reverse != 0 : a->locked ? st.reversed : a->cfg.reverse_guess;
    rc.auto_reverse = a->cfg.reverse < 0;
    rc.unshift_on_space = a->cfg.unshift_on_space;
    rc.min_snr_db = a->cfg.min_snr_db;
    rtty_rx_configure(&a->rx, &rc);
    a->locked = true;
    a->lk_c = c; a->lk_r = r; a->lk_s = s; a->lk_b = b;
    a->nc_rep = 0;
    a->gen++;
}

/* ---- timing: two tones at the trial pair, transitions -> intervals -------- */
static void set_trial(rtty_auto_t *a, float c, float s)
{
    a->trial_c = c; a->trial_s = s;
    for (int i = 0; i < 2; ++i) {
        float f = c + (i ? 0.5f : -0.5f) * s;
        float w = TWO_PI * f / (float)FS8;
        a->rre[i] = cosf(w); a->rim[i] = -sinf(w);
        a->nre[i] = 1; a->nim[i] = 0;
        a->are[i] = a->aim[i] = a->sre[i] = a->sim[i] = 0;
    }
    memset(a->rgre, 0, sizeof a->rgre);
    memset(a->rgim, 0, sizeof a->rgim);
    int L = (int)((float)TICK_HZ / s + 0.5f);        /* about 1/shift: nulls the other tone */
    a->L = L < 3 ? 3 : L > RTTY_AUTO_RING ? RTTY_AUTO_RING : L;
    a->an = 0; a->rp = 0; a->resum = 0;
    a->d_prev = 0; a->dstate = 0; a->tl_ok = false;
    a->niv = 0; a->ivp = 0;
    a->baud_est = a->baud_prev = 0;
}

static void push_iv(rtty_auto_t *a, float d)
{
    a->iv[a->ivp] = d;
    a->ivp = (a->ivp + 1) % RTTY_AUTO_NIV;
    if (a->niv < RTTY_AUTO_NIV) a->niv++;
}

static void timing_tick(rtty_auto_t *a, const float *yr, const float *yi)
{
    int p = a->rp, L = a->L, old = (p - L) & (RTTY_AUTO_RING - 1);
    bool rs = ++a->resum >= 1024;
    if (rs) a->resum = 0;
    float e[2];
    for (int i = 0; i < 2; ++i) {
        a->sre[i] += yr[i] - a->rgre[i][old];
        a->sim[i] += yi[i] - a->rgim[i][old];
        a->rgre[i][p] = yr[i]; a->rgim[i][p] = yi[i];
        if (rs) {
            float sr = 0, si = 0;
            for (int k = 0; k < L; ++k) { int j = (p - k) & (RTTY_AUTO_RING - 1); sr += a->rgre[i][j]; si += a->rgim[i][j]; }
            a->sre[i] = sr; a->sim[i] = si;
        }
        e[i] = sqrtf(a->sre[i] * a->sre[i] + a->sim[i] * a->sim[i]);
    }
    a->rp = (p + 1) & (RTTY_AUTO_RING - 1);
    uint32_t n = a->tick++;
    float d = (e[0] - e[1]) / (e[0] + e[1] + 1e-12f);
    if ((d > 0) != (a->d_prev > 0) && a->d_prev != d) {          /* zero crossing between n-1 and n */
        a->tz_i = n - 1; a->tz_f = a->d_prev / (a->d_prev - d);
    }
    a->d_prev = d;
    int sg = d > 0.3f ? 1 : d < -0.3f ? -1 : 0;                 /* hysteresis */
    if (sg && sg != a->dstate) {
        if (a->dstate && a->tl_ok)
            push_iv(a, (float)(int32_t)(a->tz_i - a->tl_i) + (a->tz_f - a->tl_f));
        a->tl_i = a->tz_i; a->tl_f = a->tz_f; a->tl_ok = a->dstate != 0;
        a->dstate = sg;
    }
}

static void timing_push(rtty_auto_t *a, float x)
{
    for (int i = 0; i < 2; ++i) {
        a->are[i] += x * a->nre[i]; a->aim[i] += x * a->nim[i];
        float t = a->nre[i] * a->rre[i] - a->nim[i] * a->rim[i];
        a->nim[i] = a->nre[i] * a->rim[i] + a->nim[i] * a->rre[i];
        a->nre[i] = t;
    }
    if (++a->an < FS8 / TICK_HZ) return;
    a->an = 0;
    if ((a->tick & 127) == 0)
        for (int i = 0; i < 2; ++i) {
            float g = 1.5f - 0.5f * (a->nre[i] * a->nre[i] + a->nim[i] * a->nim[i]);
            a->nre[i] *= g; a->nim[i] *= g;
        }
    float yr[2] = { a->are[0], a->are[1] }, yi[2] = { a->aim[0], a->aim[1] };
    a->are[0] = a->are[1] = a->aim[0] = a->aim[1] = 0;
    timing_tick(a, yr, yi);
}

/* Score of bit T (ticks): mean cos(2 pi D/T) + mean cos(4 pi D/T) over
 * 0.5T < D < 8.5T; -1 when too few intervals or too few near one bit. */
static float baud_score(const rtty_auto_t *a, float T)
{
    float F = 0, G = 0, inv = 1.0f / T;
    int m = 0, near = 0;
    for (int k = 0; k < a->niv; ++k) {
        float x = a->iv[k] * inv;
        if (x < 0.5f || x > 8.5f) continue;
        float c = cosf(TWO_PI * x);
        G += c; F += 2 * c * c - 1;
        m++;
        if (fabsf(x - 1.0f) < 0.3f) near++;
    }
    if (m < 30 || near * 10 < m) return -1;
    return (F + G) / (float)m;
}

static float baud_search(const rtty_auto_t *a)
{
    float best = -1, bb = 0;
    for (float b = 34.0f; b <= 100.01f; b += 0.25f) {
        float s = baud_score(a, (float)TICK_HZ / b);
        if (s > best) { best = s; bb = b; }
    }
    if (best < 0.5f) return 0;
    float b0 = bb;
    for (float b = b0 - 0.25f; b <= b0 + 0.25f; b += 0.05f) {
        float s = baud_score(a, (float)TICK_HZ / b);
        if (s > best) { best = s; bb = b; }
    }
    for (size_t i = 0; i < sizeof k_baud / sizeof k_baud[0]; ++i)
        if (fabsf(bb - k_baud[i]) <= 0.03f * k_baud[i]) return k_baud[i];
    return bb;
}

/* ---- spectrum: the tone pair --------------------------------------------- */
static float qselect(float *v, int n, int k)
{
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        float piv = v[(lo + hi) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (v[i] < piv) i++;
            while (v[j] > piv) j--;
            if (i <= j) { float t = v[i]; v[i] = v[j]; v[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else break;
    }
    return v[k];
}

static bool find_pair(rtty_auto_t *a, float *pc, float *praw, float *ps, float *snr)
{
    int k0 = (int)(a->cfg.fmin_hz / DF), k1 = (int)(a->cfg.fmax_hz / DF);
    if (k0 < 2) k0 = 2;
    if (k1 > NB - 3) k1 = NB - 3;
    if (k1 - k0 < 16) return false;
    int nn = 0;
    for (int k = k0; k <= k1; ++k) a->tmp[nn++] = a->avg[k];
    float fl = qselect(a->tmp, nn, nn / 2) * 3.0f;
    if (fl <= 0) return false;
    float pf[MAXPK], pr[MAXPK]; int np = 0;
    const float *v = a->avg;
    for (int k = k0 + 1; k < k1; ++k) {
        float s0 = v[k - 1] + v[k] + v[k + 1];
        float sm = v[k - 2] + v[k - 1] + v[k], sp = v[k] + v[k + 1] + v[k + 2];
        if (!(s0 >= sm && s0 > sp)) continue;
        float r = s0 / fl;
        if (r < PEAK_MIN) continue;
        float l0 = logf(v[k - 1] + 1e-30f), l1 = logf(v[k] + 1e-30f), l2 = logf(v[k + 1] + 1e-30f);
        float den = l0 - 2 * l1 + l2, off = den < 0 ? 0.5f * (l0 - l2) / den : 0;
        if (off > 0.5f) off = 0.5f;
        if (off < -0.5f) off = -0.5f;
        int slot = np;
        if (np == MAXPK) {                                  /* replace the weakest */
            slot = 0;
            for (int i = 1; i < np; ++i) if (pr[i] < pr[slot]) slot = i;
            if (pr[slot] >= r) continue;
        } else np++;
        pf[slot] = ((float)k + off) * DF; pr[slot] = r;
    }
    float best = 0, bc = 0, bs = 0;
    for (int i = 0; i < np; ++i)
        for (int j = 0; j < np; ++j) {
            if (pf[j] <= pf[i]) continue;
            float sp = pf[j] - pf[i];
            if (a->cfg.shift_hz > 0) {
                float tol = 0.06f * a->cfg.shift_hz;
                if (tol < 12) tol = 12;
                if (fabsf(sp - a->cfg.shift_hz) > tol) continue;
            } else if (sp < 70 || sp > 1000) continue;
            float lo = pr[i] < pr[j] ? pr[i] : pr[j], hi = pr[i] < pr[j] ? pr[j] : pr[i];
            if (hi > PAIR_RATIO * lo) continue;
            if (lo > best) { best = lo; bc = 0.5f * (pf[i] + pf[j]); bs = sp; }
        }
    if (best <= 0) return false;
    *praw = bs;
    if (a->cfg.shift_hz > 0) bs = a->cfg.shift_hz;
    else {          /* the nearest standard shift within 12 % (keying at 75-100 Bd pulls the peaks) */
        float bd = 1e9f, bv = bs;
        for (size_t i = 0; i < sizeof k_shift / sizeof k_shift[0]; ++i) {
            float d = fabsf(bs - k_shift[i]);
            if (d <= 0.12f * k_shift[i] && d < bd) { bd = d; bv = k_shift[i]; }
        }
        bs = bv;
    }
    *pc = bc; *ps = bs; *snr = 10.0f * log10f(best);
    return true;
}

static void evaluate(rtty_auto_t *a)
{
    a->evals++;
    float c, r, s, snr;                                        /* r: the measured shift, s: snapped */
    if (a->nframes >= MIN_FRAMES && find_pair(a, &c, &r, &s, &snr)) {
        if (a->pair_rep && same(a->cand_c, a->cand_s, 0, c, r, 0)) a->pair_rep++;
        else a->pair_rep = 1;
        a->cand_c = c; a->cand_s = r; a->tone_snr = snr;
    } else a->pair_rep = 0;
    if (a->pair_rep < 2) return;
    if (a->trial_s <= 0 || !same(a->trial_c, a->trial_s, 0, c, r, 0)) { set_trial(a, c, r); return; }

    float b = a->cfg.baud;
    if (b <= 0) {
        if (a->evals & 1) {                                   /* a search once a second */
            a->baud_prev = a->baud_est;
            a->baud_est = baud_search(a);
        }
        if (a->baud_est <= 0 || a->baud_prev <= 0 || fabsf(a->baud_est - a->baud_prev) > 0.03f * a->baud_est) return;
        b = a->baud_est;
    }
    if (!a->locked) { apply(a, c, r, s, b); return; }
    if (same(a->lk_c, a->lk_r, a->lk_b, c, r, b)) { a->nc_rep = 0; return; }
    if (a->nc_rep && same(a->nc_c, a->nc_s, a->nc_b, c, r, b)) a->nc_rep++;
    else { a->nc_rep = 1; a->nc_c = c; a->nc_s = r; a->nc_b = b; }
    if (a->nc_rep >= 2) apply(a, c, r, s, b);
}

static void spectrum_hop(rtty_auto_t *a)
{
    for (int i = 0; i < RTTY_AUTO_NFFT; ++i)                  /* Hann */
        a->tmp[i] = a->fbuf[(a->fpos + i) % RTTY_AUTO_NFFT] * (0.5f - 0.5f * cosf(TWO_PI * (float)i / (float)RTTY_AUTO_NFFT));
    kiss_fft_cpx *o = (kiss_fft_cpx *)(void *)a->fft_out;
    kiss_fftr((kiss_fftr_cfg)a->fft, a->tmp, o);
    float al = 1.0f / (float)(a->nframes + 1);
    if (al < 1.0f / 16.0f) al = 1.0f / 16.0f;
    for (int k = 0; k < NB; ++k) {
        float p = o[k].r * o[k].r + o[k].i * o[k].i;
        a->avg[k] += al * (p - a->avg[k]);
    }
    a->nframes++;
    if (++a->hops >= EVAL_HOPS) { a->hops = 0; evaluate(a); }
}

static void push8(rtty_auto_t *a, float x)
{
    a->fbuf[a->fpos] = x;
    a->fpos = (a->fpos + 1) % RTTY_AUTO_NFFT;
    if (++a->fnew >= HOP) { a->fnew = 0; spectrum_hop(a); }
    if (a->trial_s > 0) timing_push(a, x);
}

/* ---- public --------------------------------------------------------------- */
void rtty_auto_init(rtty_auto_t *a, const rtty_auto_cfg_t *cfg, rtty_rx_cb cb, void *user)
{
    memset(a, 0, sizeof *a);
    a->cfg = *cfg;
    a->cb = cb; a->user = user;
    if (a->cfg.sample_rate < FS8 || a->cfg.sample_rate % FS8) a->cfg.sample_rate = 16000;
    a->ddec = a->cfg.sample_rate / FS8;
    rtty_rx_cfg_t rc; rtty_rx_default_cfg(&rc);
    rc.sample_rate = a->cfg.sample_rate;
    rtty_rx_init(&a->rx, &rc, fwd, a);
    a->search = a->cfg.baud <= 0 || a->cfg.shift_hz <= 0;
    if (a->search) {
        size_t len = sizeof a->fft_mem;
        a->fft = kiss_fftr_alloc(RTTY_AUTO_NFFT, 0, a->fft_mem, &len);
        if (!a->fft) a->search = false;                    /* (fft_mem too small: fixed defaults) */
    }
    if (!a->search) {
        float s = a->cfg.shift_hz > 0 ? a->cfg.shift_hz : 170.0f;
        apply(a, a->cfg.centre_hz, s, s, a->cfg.baud > 0 ? a->cfg.baud : 45.45f);
    }
}

void rtty_auto_push(rtty_auto_t *a, const float *x, size_t n)
{
    if (a->search) {
        if (a->ddec == 2)
            for (size_t k = 0; k < n; ++k) {                     /* [1 2 1]/4, then every second */
                if (++a->dphase >= 2) { a->dphase = 0; push8(a, 0.25f * a->x2 + 0.5f * a->x1 + 0.25f * x[k]); }
                a->x2 = a->x1; a->x1 = x[k];
            }
        else
            for (size_t k = 0; k < n; ++k) {                     /* boxcar */
                a->x1 += x[k];
                if (++a->dphase >= a->ddec) { a->dphase = 0; push8(a, a->x1 / (float)a->ddec); a->x1 = 0; }
            }
    }
    if (a->locked) rtty_rx_push(&a->rx, x, n);
}

void rtty_auto_get_status(const rtty_auto_t *a, rtty_auto_status_t *st)
{
    memset(st, 0, sizeof *st);
    rtty_rx_get_status(&a->rx, &st->rx);
    st->locked = a->locked;
    st->centre_hz = a->lk_c; st->shift_hz = a->lk_s; st->baud = a->lk_b;
    st->stop_bits = st->rx.stop_bits;
    st->reversed = st->rx.reversed;
    st->tone_snr_db = a->tone_snr;
    st->gen = a->gen;
}

void rtty_auto_mute(rtty_auto_t *a, bool mute) { a->mute = mute; }
