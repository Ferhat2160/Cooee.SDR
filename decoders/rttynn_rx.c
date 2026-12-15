/* rttynn_rx.c — RTTY-DEEP streaming: windows, runs, commits (see rttynn_rx.h). */
#include "rttynn_rx.h"
#include "rttynn_net.h"

#include <string.h>

#define FPS       (1.0f / RTTYNN_FRAME_S)     /* input frames a second (133.3) */
#define TMP_FR    64                           /* front end frames per piece */
#define SEARCH    16                           /* cut search: +-16 output frames (0.48 s) */
#define B_LTRS    0x1F
#define B_FIGS    0x1B
#define B_SPACE   0x04

struct rttynn_rx {
    rttynn_rx_cfg_t cfg;
    rttynn_rx_cb cb;
    void *user;
    rttynn_fe_t fe;
    rttynn_half_t *ring;           /* [cap][RTTYNN_NBINS] */
    int cap, win, hop, guard;      /* frames */
    uint32_t whead;                /* frames written (absolute) */
    uint32_t next_run;             /* start a run when whead reaches this */
    uint32_t done;                 /* frames committed up to (absolute) */
    rttynn_net_t *net;
    bool running;
    uint32_t run_start;            /* absolute frame of the run's first input frame */
    int run_T;
    bool figs, active;
    uint32_t runs, chars, overruns, dropped;
    float noise;
    float tmp[TMP_FR * RTTYNN_NBINS];
};

static size_t al8(size_t n) { return (n + 7) & ~(size_t)7; }

void rttynn_rx_default_cfg(rttynn_rx_cfg_t *c)
{
    c->sample_rate = RTTYNN_FS;
    c->centre_hz = 2210.0f;
    c->reverse = false;
    c->unshift_on_space = true;
    c->window_s = 8.0f;
    c->hop_s = 4.0f;
    c->min_conf = 0.5f;
}

static void sizes(const rttynn_rx_cfg_t *c, int *win, int *hop, int *cap)
{
    float w = c->window_s < 4 ? 4 : c->window_s > 8 ? 8 : c->window_s;
    float h = c->hop_s < 1 ? 1 : c->hop_s > w / 2 ? w / 2 : c->hop_s;
    *win = (int)(w * FPS + 0.5f);
    *hop = (int)(h * FPS + 0.5f);
    *cap = *win + *hop + (int)(2.0f * FPS);     /* a run has hop + 2 s to finish */
}

size_t rttynn_rx_size(const rttynn_rx_cfg_t *c)
{
    int win, hop, cap;
    sizes(c, &win, &hop, &cap);
    return al8(sizeof(rttynn_rx_t)) + al8((size_t)cap * RTTYNN_NBINS * sizeof(rttynn_half_t)) + rttynn_net_size(win);
}

void rttynn_rx_reset(rttynn_rx_t *rx)
{
    rttynn_fe_init(&rx->fe, rx->cfg.centre_hz);
    rttynn_net_cancel(rx->net);
    rx->running = false;
    rx->whead = 0; rx->done = 0;
    rx->next_run = (uint32_t)rx->hop;
    rx->figs = false; rx->active = false;
}

rttynn_rx_t *rttynn_rx_init(void *mem, const rttynn_rx_cfg_t *cfg, rttynn_rx_cb cb, void *user)
{
    if (cfg->sample_rate != RTTYNN_FS) return NULL;
    uint8_t *p = mem;
    rttynn_rx_t *rx = (rttynn_rx_t *)(void *)p; p += al8(sizeof *rx);
    memset(rx, 0, sizeof *rx);
    rx->cfg = *cfg; rx->cb = cb; rx->user = user;
    sizes(cfg, &rx->win, &rx->hop, &rx->cap);
    rx->guard = (int)(2.0f * FPS + 0.5f);
    if (rx->guard > rx->win / 2) rx->guard = rx->win / 2;
    rx->ring = (rttynn_half_t *)(void *)p; p += al8((size_t)rx->cap * RTTYNN_NBINS * sizeof(rttynn_half_t));
    rx->net = rttynn_net_init(p, rx->win);
    if (!rx->net) return NULL;
    rttynn_rx_reset(rx);
    return rx;
}

void rttynn_rx_push(rttynn_rx_t *rx, const float *x, size_t n)
{
    while (n > 0) {
        int k = n > (size_t)(TMP_FR - 1) * 120 ? (TMP_FR - 1) * 120 : (int)n;
        int nf = rttynn_fe_push(&rx->fe, x, k, rx->tmp, TMP_FR);
        x += k; n -= (size_t)k;
        for (int f = 0; f < nf; ++f) {
            if (rx->running && rx->whead >= rx->run_start + (uint32_t)rx->cap) {   /* would overwrite its input */
                rttynn_net_cancel(rx->net);
                rx->running = false;
                rx->overruns++;
            }
            rttynn_half_t *d = rx->ring + (size_t)(rx->whead % (uint32_t)rx->cap) * RTTYNN_NBINS;
            const float *s = rx->tmp + f * RTTYNN_NBINS;
            if (rx->cfg.reverse)            /* mark upper: mirror the spectrum */
                for (int b = 0; b < RTTYNN_NBINS; ++b) d[b] = (rttynn_half_t)s[RTTYNN_NBINS - 1 - b];
            else
                for (int b = 0; b < RTTYNN_NBINS; ++b) d[b] = (rttynn_half_t)s[b];
            rx->whead++;
        }
    }
}

static void emit_code(rttynn_rx_t *rx, int code)
{
    static const char L[32] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV";
    static const char F[32] = "\0" "3\n- \a87\r$4',!:(5\")2#6019?&\0./;";
    rx->chars++;
    if (code == B_LTRS) { rx->figs = false; return; }
    if (code == B_FIGS) { rx->figs = true; return; }
    char c = (rx->figs ? F : L)[code];
    if (code == B_SPACE && rx->cfg.unshift_on_space) rx->figs = false;
    if (rx->cb && (c == '\n' || (c >= ' ' && c <= '~'))) {
        char s[2] = { c, 0 };
        rx->cb(s, rx->user);
    }
}

/* The run is done: commit the characters between rx->done and the cut. */
static void commit(rttynn_rx_t *rx)
{
    int n;
    const uint8_t *best = rttynn_net_best(rx->net, &n), *conf = rttynn_net_conf(rx->net);
    int cmin = (int)(rx->cfg.min_conf * 255.0f + 0.5f);
    rx->noise = rttynn_net_noise(rx->net);
    /* spike: the first frame of a run of one class (not blank); its time is
     * the centre of that output frame's 4 input frames, in output frames */
    int target = (rx->run_T - rx->guard) / 4;               /* output frame of the nominal cut */
    if (target > n) target = n;
    int cut = target, bestd = -1;
    for (int c = target - SEARCH; c <= target + SEARCH; ++c) {   /* the cut furthest from any spike */
        if (c < 1 || c > n) continue;
        int d = SEARCH + 8;
        for (int j = c - SEARCH - 8 < 0 ? 0 : c - SEARCH - 8; j < n && j < c + SEARCH + 8; ++j)
            if (best[j] != RTTYNN_BLANK && (j == 0 || best[j - 1] != best[j])) {
                int dj = j < c ? c - j : j - c + 1;                  /* spike j is before cut c when j < c */
                if (dj < d) d = dj;
            }
        int pen = c > target ? c - target : target - c;       /* prefer the nominal point on ties */
        if (d * 4 - pen > bestd) { bestd = d * 4 - pen; cut = c; }
    }
    uint32_t cut_abs = rx->run_start + (uint32_t)cut * 4;
    int found = 0;
    for (int j = 0; j < cut; ++j) {
        if (best[j] == RTTYNN_BLANK || (j > 0 && best[j - 1] == best[j])) continue;
        uint32_t t = rx->run_start + (uint32_t)j * 4;
        if (t < rx->done) continue;                           /* the last window had it */
        if (conf[j] < cmin) { rx->dropped++; continue; }
        emit_code(rx, best[j]);
        found++;
    }
    if (cut_abs > rx->done) rx->done = cut_abs;
    rx->active = found > 0;
}

void rttynn_rx_poll(rttynn_rx_t *rx, int units)
{
    if (rx->running) {
        if (rttynn_net_step(rx->net, units)) {
            rx->running = false;
            rx->runs++;
            commit(rx);
        }
        return;
    }
    if (rx->whead < rx->next_run) return;
    int T = rx->whead < (uint32_t)rx->win ? (int)rx->whead : rx->win;
    rx->run_start = rx->whead - (uint32_t)T;
    rx->run_T = T;
    rttynn_net_begin(rx->net, rx->ring, rx->cap, (int)(rx->run_start % (uint32_t)rx->cap), T, NULL);
    rx->running = true;
    rx->next_run = rx->whead + (uint32_t)rx->hop;
}

bool rttynn_rx_busy(const rttynn_rx_t *rx) { return rx->running; }

void rttynn_rx_get_status(const rttynn_rx_t *rx, rttynn_rx_status_t *st)
{
    st->busy = rx->running;
    st->active = rx->active;
    st->runs = rx->runs;
    st->chars = rx->chars;
    st->overruns = rx->overruns;
    st->dropped = rx->dropped;
    st->noise = rx->noise;
}
