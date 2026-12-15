/* deepcw_rx.c — neural CW decoder front end and text commit (see deepcw_rx.h). */
#include "deepcw_rx.h"
#include "deepcw_net.h"

#include <math.h>
#include <string.h>

#define FS        3200
#define NFFT      256
#define HOP       48           /* model frames */
#define DHOP      64           /* pitch search frames */
#define OHOP      (2 * HOP)    /* samples per model output frame */
#define BIN_HZ    ((float)FS / NFFT)
#define MAXTAPS   160
#define MIN_PEND  (2 * FS)     /* STREAMING_MIN_PENDING / MIN_CONFIRMED: 2 s */
#define TAIL      4000         /* STREAMING_TAIL_GUARD: 1.25 s */
#define RUN_EVERY FS           /* at most one run per second of audio */
#define MARGIN    (3 * FS)     /* room for audio arriving during a run */
#define LOCK_DB   12.0f
#define HOLD_DB   9.0f
#define MASK_BINS 12           /* 150 Hz */
#define MASK_DB   18.0f
#define SCALE     8192.0f      /* int16 audio: +-4 full scale */
#define QUIET     (2 * FS)     /* tone off this long: the over is done, flush */

struct deepcw_rx {
    deepcw_rx_cfg_t cfg;
    deepcw_rx_cb cb;
    void *user;
    /* decimator */
    int dec, ntaps, hpos, phase;
    float taps[MAXTAPS], hist[2 * MAXTAPS];
    /* pending audio */
    int16_t *buf;
    int cap, len, maxlen;
    int since_run;
    bool dropped;              /* audio fell off the front during a run */
    /* tracking */
    int bin;                   /* locked bin, 0 = none */
    float snr_db;
    /* run in progress */
    deepcw_net_t *net;
    int max_frames, run_len;
    bool flush;                /* this run commits everything (the signal ended) */
    bool quiet;                /* the tracked tone has been off for QUIET samples */
    bool emitted;              /* any text emitted (for the space between commits) */
    uint32_t runs, commits;
};

/* FFT tables and work arrays (one decoder at a time) */
static float s_win[NFFT], s_cs[NFFT / 2], s_sn[NFFT / 2];
static float s_re[NFFT], s_im[NFFT];

static void fft_init(void)
{
    if (s_win[1] != 0) return;
    for (int i = 0; i < NFFT; ++i) s_win[i] = 0.5f * (1.0f - cosf(2.0f * (float)M_PI * i / NFFT));
    for (int i = 0; i < NFFT / 2; ++i) {
        s_cs[i] = cosf(2.0f * (float)M_PI * i / NFFT);
        s_sn[i] = -sinf(2.0f * (float)M_PI * i / NFFT);
    }
}

void deepcw_rx_default_cfg(deepcw_rx_cfg_t *c)
{
    c->sample_rate = 16000;
    c->search_lo_hz = 300.0f;
    c->search_hi_hz = 1200.0f;
    c->max_seconds = 10.0f;
}

static size_t al8(size_t n) { return (n + 7) & ~(size_t)7; }

static int maxlen_of(const deepcw_rx_cfg_t *c)
{
    float s = c->max_seconds < 3 ? 3 : c->max_seconds > 12 ? 12 : c->max_seconds;
    return (int)(s * FS);
}
static int frames_of(int len) { return len / HOP + 1; }  /* centred STFT */

size_t deepcw_rx_size(const deepcw_rx_cfg_t *c)
{
    int ml = maxlen_of(c);
    return al8(sizeof(deepcw_rx_t)) + al8((size_t)(ml + MARGIN) * 2) + deepcw_net_size(frames_of(ml));
}

void deepcw_rx_reset(deepcw_rx_t *rx)
{
    memset(rx->hist, 0, sizeof rx->hist);
    rx->hpos = 0; rx->phase = 0;
    rx->len = 0; rx->since_run = 0; rx->dropped = false;
    rx->bin = 0; rx->snr_db = 0; rx->quiet = false;
    rx->emitted = false;
    deepcw_net_cancel(rx->net);
    rx->run_len = 0; rx->flush = false;
}

deepcw_rx_t *deepcw_rx_init(void *mem, const deepcw_rx_cfg_t *cfg, deepcw_rx_cb cb, void *user)
{
    if (cfg->sample_rate < FS || cfg->sample_rate % FS) return NULL;
    uint8_t *p = mem;
    deepcw_rx_t *rx = (deepcw_rx_t *)(void *)p; p += al8(sizeof *rx);
    memset(rx, 0, sizeof *rx);
    rx->cfg = *cfg; rx->cb = cb; rx->user = user;
    rx->maxlen = maxlen_of(cfg);
    rx->cap = rx->maxlen + MARGIN;
    rx->buf = (int16_t *)(void *)p; p += al8((size_t)rx->cap * 2);
    rx->max_frames = frames_of(rx->maxlen);
    rx->net = deepcw_net_init(p, rx->max_frames);
    if (!rx->net) return NULL;
    /* decimating low-pass: Blackman-windowed sinc, cut-off 1600 Hz; flat to
     * ~1250 Hz, so nothing above ~1950 Hz folds into the search band */
    rx->dec = cfg->sample_rate / FS;
    int nt = 25 * rx->dec + 2;
    if (nt > MAXTAPS) nt = MAXTAPS;
    nt |= 1;
    rx->ntaps = nt;
    double fc = 1600.0 / cfg->sample_rate, sum = 0;
    for (int i = 0; i < nt; ++i) {
        double m = i - (nt - 1) / 2.0, x = 2 * M_PI * i / (nt - 1);
        double h = m == 0 ? 2 * fc : sin(2 * M_PI * fc * m) / (M_PI * m);
        h *= 0.42 - 0.5 * cos(x) + 0.08 * cos(2 * x);
        rx->taps[i] = (float)h; sum += h;
    }
    for (int i = 0; i < nt; ++i) rx->taps[i] = (float)(rx->taps[i] / sum);
    fft_init();
    deepcw_rx_reset(rx);
    return rx;
}

/* ------------------------------------------------------------ audio in */

static void put(deepcw_rx_t *rx, float y)
{
    if (rx->len == rx->cap) {                   /* full: drop the oldest second */
        memmove(rx->buf, rx->buf + FS, (size_t)(rx->len - FS) * 2);
        rx->len -= FS;
        if (deepcw_net_busy(rx->net)) rx->dropped = true;
    }
    float v = y * SCALE;
    rx->buf[rx->len++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : lrintf(v));
    rx->since_run++;
}

void deepcw_rx_push(deepcw_rx_t *rx, const float *x, size_t n)
{
    const int nt = rx->ntaps;
    for (size_t k = 0; k < n; ++k) {
        rx->hist[rx->hpos] = rx->hist[rx->hpos + nt] = x[k];
        if (++rx->hpos == nt) rx->hpos = 0;
        if (++rx->phase < rx->dec) continue;
        rx->phase = 0;
        const float *h = rx->hist + rx->hpos;   /* oldest .. newest */
        float s = 0;
        for (int i = 0; i < nt; ++i) s += h[i] * rx->taps[nt - 1 - i];
        put(rx, s);
    }
}

/* ------------------------------------------------------------------ FFT */

/* in-place radix-2 FFT of s_re/s_im (NFFT points) */
static void fft(void)
{
    float *re = s_re, *im = s_im;
    for (int i = 1, j = 0; i < NFFT; ++i) {
        int b = NFFT >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= NFFT; len <<= 1) {
        int half = len >> 1, step = NFFT / len;
        for (int i = 0; i < NFFT; i += len)
            for (int k = 0; k < half; ++k) {
                float wr = s_cs[k * step], wi = s_sn[k * step];
                int a = i + k, b = a + half;
                float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
            }
    }
}

static float smp(const deepcw_rx_t *rx, int i) { return rx->buf[i] * (1.0f / SCALE); }

/* --------------------------------------------------------- pitch search */

/* Per-bin keyed-on power (90th percentile over time) over the band median,
 * as DeepCW's estimateCwBinSnr; powers in 0.5 dB steps (uint8) in scratch. */
static void track(deepcw_rx_t *rx, int len)
{
    size_t sbytes;
    uint8_t *pw = deepcw_net_scratch(rx->net, &sbytes);
    int lo = (int)ceilf(rx->cfg.search_lo_hz / BIN_HZ), hi = (int)floorf(rx->cfg.search_hi_hz / BIN_HZ);
    if (lo < 2) lo = 2;
    if (hi > NFFT / 2 - 2) hi = NFFT / 2 - 2;
    int nb = hi - lo + 1, nf = len >= NFFT ? (len - NFFT) / DHOP + 1 : 0;
    if (nb < 3 || nf < 4) { rx->bin = 0; rx->snr_db = 0; return; }
    if ((size_t)nb * nf > sbytes) nf = (int)(sbytes / nb);
    uint16_t hist[256];
    memset(hist, 0, sizeof hist);
    for (int f = 0; f < nf; ++f) {
        int s0 = f * DHOP;
        for (int i = 0; i < NFFT; ++i) { s_re[i] = smp(rx, s0 + i) * s_win[i]; s_im[i] = 0; }
        fft();
        for (int b = 0; b < nb; ++b) {
            float p = s_re[lo + b] * s_re[lo + b] + s_im[lo + b] * s_im[lo + b];
            float q = 2.0f * (10.0f * log10f(p + 1e-20f) + 90.0f);
            uint8_t u = (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : lrintf(q));
            pw[b * nf + f] = u;
            hist[u]++;
        }
    }
    /* band median */
    int half = nb * nf / 2, acc = 0, med = 0;
    for (; med < 256; ++med) { acc += hist[med]; if (acc > half) break; }
    float snr[160];
    uint8_t on90[160];
    int k90 = (int)(0.9f * (nf - 1));
    for (int b = 0; b < nb; ++b) {
        memset(hist, 0, sizeof hist);
        for (int f = 0; f < nf; ++f) hist[pw[b * nf + f]]++;
        int a = 0, v = 0;
        for (; v < 256; ++v) { a += hist[v]; if (a > k90) break; }
        snr[b] = 0.5f * (v - med);
        on90[b] = (uint8_t)(v > 255 ? 255 : v);
    }
    /* keying sidebands of a strong signal: drop bins far below a neighbour */
    float best = -1e9f; int bb = -1;
    for (int b = 0; b < nb; ++b) {
        float s = snr[b];
        for (int o = b - MASK_BINS; o <= b + MASK_BINS; ++o)
            if (o >= 0 && o < nb && snr[o] - snr[b] > MASK_DB) { s = 0; break; }
        snr[b] = s;
    }
    for (int b = 0; b < nb; ++b) if (snr[b] > best) { best = snr[b]; bb = b; }
    /* keep the current track while it is nearly as good */
    int cur = rx->bin - lo;
    if (!(rx->bin && cur >= 0 && cur < nb && snr[cur] >= HOLD_DB && snr[cur] >= best - 3.0f)) {
        if (bb >= 0 && best >= (rx->bin ? HOLD_DB : LOCK_DB)) cur = bb;
        else { rx->bin = 0; rx->snr_db = best > 0 ? best : 0; return; }
    }
    rx->bin = lo + cur; rx->snr_db = snr[cur];
    /* quiet: no frame in the last QUIET samples reaches halfway (in dB)
     * between the noise and the keyed level */
    int qf = (QUIET - NFFT) / DHOP + 1;
    rx->quiet = false;
    if (nf > qf) {
        int thr = (med + on90[cur]) / 2;
        rx->quiet = true;
        for (int f = nf - qf; f < nf; ++f)
            if (pw[cur * nf + f] > thr) { rx->quiet = false; break; }
    }
}

/* -------------------------------------------------------- model input */

/* 3-bin spectrogram of the audio (a16 scaled by 1/SCALE, or af) [0..len)
 * around `bin`, centred frames with reflect padding, noise-normalised
 * (normalizeSpectrogramNoiseLog1p). tmp: 3*max_frames floats. */
static int spectrogram(const int16_t *a16, const float *af, int len, int bin, int max_frames, float *spec, float *tmp)
{
    const int P = NFFT / 2;
    int T = frames_of(len);
    if (T > max_frames) T = max_frames;
    for (int t = 0; t < T; ++t) {
        for (int i = 0; i < NFFT; ++i) {
            int j = t * HOP + i - P;                     /* index into the audio */
            if (j < 0) j = -j;
            else if (j >= len) j = 2 * len - 2 - j;
            s_re[i] = (a16 ? a16[j] * (1.0f / SCALE) : af[j]) * s_win[i]; s_im[i] = 0;
        }
        fft();
        for (int d = -1; d <= 1; ++d) {
            int b = bin + d;
            spec[t * 3 + d + 1] = sqrtf(s_re[b] * s_re[b] + s_im[b] * s_im[b]);
        }
    }
    int n = T * 3;
    memcpy(tmp, spec, (size_t)n * 4);
    /* quickselect: element k of the sorted values, and the maximum */
    int k = (int)floorf(0.9f * (n - 1)), l = 0, r = n - 1;
    float mx = 0;
    for (int i = 0; i < n; ++i) if (spec[i] > mx) mx = spec[i];
    while (l < r) {
        float pv = tmp[(l + r) / 2];
        int i = l, j = r;
        while (i <= j) {
            while (tmp[i] < pv) i++;
            while (tmp[j] > pv) j--;
            if (i <= j) { float t = tmp[i]; tmp[i] = tmp[j]; tmp[j] = t; i++; j--; }
        }
        if (k <= j) r = j; else if (k >= i) l = i; else break;
    }
    float noise = tmp[k] / sqrtf(-2.0f * logf(0.1f));
    if (noise < mx * 1e-3f) noise = mx * 1e-3f;
    if (noise < 1e-5f) noise = 1e-5f;
    for (int i = 0; i < n; ++i) spec[i] = log1pf(spec[i] / noise);
    return T;
}

/* ------------------------------------------------------------ commit */

static void emit_char(deepcw_rx_t *rx, char c)
{
    char s[2] = { c, 0 };
    rx->cb(s, rx->user);
}

static void drop(deepcw_rx_t *rx, int n)
{
    if (n > rx->len) n = rx->len;
    memmove(rx->buf, rx->buf + n, (size_t)(rx->len - n) * 2);
    rx->len -= n;
}

/* Text of the characters that start at or before end_frame (CTC: drop blanks
 * and repeats), whitespace collapsed and trimmed (normalizeDetailedResult).
 * end_frame is the last frame of a word space, or the last frame. */
static void emit_text(deepcw_rx_t *rx, const uint8_t *best, int end_frame)
{
    static const char V[] = DEEPCW_VOCAB;
    int prev = -1;
    bool started = false, space = false;
    for (int t = 0; t <= end_frame; ++t) {
        int c = best[t];
        if (c == DEEPCW_BLANK) { prev = -1; continue; }
        if (c == prev) continue;
        prev = c;
        if (c == DEEPCW_SPACE) { space = started; continue; }
        if ((!started && rx->emitted) || space) emit_char(rx, ' ');
        emit_char(rx, V[c]);
        started = true; space = false;
    }
    if (started) rx->emitted = true;
}

static void finish(deepcw_rx_t *rx)
{
    int n;
    const uint8_t *best = deepcw_net_best(rx->net, &n);
    int la = rx->run_len;
    bool flush = rx->flush;
    rx->run_len = 0; rx->flush = false;
    if (flush) rx->bin = 0;
    if (rx->dropped || n == 0) return;
    int split = -1, end_frame = -1;
    if (flush) { split = la; end_frame = n - 1; }
    int maxc = la - TAIL > MIN_PEND ? la - TAIL : MIN_PEND;
    for (int pass = 0; pass < 2 && split < 0; ++pass) {
        if (pass == 1) {
            if (la < rx->maxlen) break;
            maxc = la;              /* full: any word space will do */
        }
        for (int t = n - 1; t >= 0; --t) {               /* last word space in range */
            if (best[t] != DEEPCW_SPACE) continue;
            int e = t, s = t;
            while (s > 0 && best[s - 1] == DEEPCW_SPACE) s--;
            int sample = (int)lrintf((s + e) * 0.5f * OHOP);
            if (sample >= MIN_PEND && sample <= maxc) { split = sample; end_frame = e; break; }
            t = s;
        }
    }
    if (split < 0) {
        if (la < rx->maxlen) return;
        /* full and no word space: commit up to the last character that ends
         * before the tail guard, so no character is cut in half */
        int lim = (la - TAIL) / OHOP;
        if (lim > n - 2) lim = n - 2;
        for (int t = lim; t >= 0 && split < 0; --t)
            if (best[t] != DEEPCW_BLANK && best[t + 1] == DEEPCW_BLANK) { split = (t + 1) * OHOP; end_frame = t; }
        if (split < MIN_PEND) { split = la; end_frame = n - 1; }
    }
    emit_text(rx, best, end_frame);
    rx->commits++;
    drop(rx, split);
}

void deepcw_rx_poll(deepcw_rx_t *rx, int units)
{
    if (deepcw_net_busy(rx->net)) {
        if (!deepcw_net_step(rx->net, units)) return;
        finish(rx);
        return;
    }
    if (rx->len < MIN_PEND || rx->since_run < RUN_EVERY) return;
    rx->since_run = 0;
    int la = rx->len < rx->maxlen ? rx->len : rx->maxlen;
    int prev = rx->bin;
    track(rx, la);
    bool flush = false;
    if (!rx->bin) {
        if (prev) { rx->bin = prev; flush = true; }      /* signal lost: decode the rest */
        else {                                           /* nothing to decode: keep 2 s */
            if (rx->len > MIN_PEND) drop(rx, rx->len - MIN_PEND);
            return;
        }
    }
    if (rx->quiet) flush = true;                         /* the over ended: decode the rest */
    size_t sbytes;
    float *spec = deepcw_net_scratch(rx->net, &sbytes);
    int T = spectrogram(rx->buf, NULL, la, rx->bin, rx->max_frames, spec, spec + rx->max_frames * 3);
    rx->dropped = false;
    rx->run_len = la;
    rx->flush = flush;
    rx->runs++;
    deepcw_net_begin(rx->net, spec, T, NULL);
}

bool deepcw_rx_busy(const deepcw_rx_t *rx) { return deepcw_net_busy(rx->net); }

void deepcw_rx_get_status(const deepcw_rx_t *rx, deepcw_rx_status_t *st)
{
    st->locked = rx->bin != 0;
    st->pitch_hz = rx->bin * BIN_HZ;
    st->snr_db = rx->snr_db;
    st->busy = deepcw_net_busy(rx->net);
    st->runs = rx->runs;
    st->commits = rx->commits;
    st->pending_s = (float)rx->len / FS;
}

int deepcw_spectrogram(const float *audio, int len, float pitch_hz, float *spec, int max_frames, float *tmp)
{
    fft_init();
    int bin = (int)lrintf(pitch_hz / BIN_HZ);
    if (bin < 1 || bin > NFFT / 2 - 2 || len <= NFFT / 2 + 1) return 0;
    return spectrogram(NULL, audio, len, bin, max_frames, spec, tmp);
}
