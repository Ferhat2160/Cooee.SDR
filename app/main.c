/* main.c — Malahit open firmware.
 *
 * Structure:
 *   - SAI DMA IRQ (app_sai_block): IQ -> rx_chain -> audio out; decoder audio ring;
 *     spectrum snapshot; IQ statistics.
 *   - main loop: UI (ui/ui.c) edits the settings record; apply_settings() compares
 *     it with what the hardware was last set to and reprograms only what changed;
 *     settings are saved to FRAM a few seconds after the last change and on
 *     power-off (stock saves on power-off; the orange/green dot shows the state).
 *   - USB: log + console (ttyACM if00) and TS-480 CAT (if02).
 *   - Clock: RTC (LSE + backup battery) at boot, FT8 DT sync, `make settime`.
 * Hold the volume-encoder button at power-on for USB DFU (as stock).
 */
#include "hal.h"
#include "rtt.h"
#include "msi001.h"
#include "rf_agc.h"
#include "codec_nau88c22.h"
#include "frontend.h"
#include "rx_chain.h"
#include "audio_out.h"
#include "ftx_rx.h"
#include "cw_rx.h"
#if COOEE_NN                                    /* CW-DEEP and RTTY-DEEP: only with make NN=1 */
#include "deepcw_rx.h"
#include "rttynn_rx.h"
#include "deepcw_net.h"
#include "rttynn_net.h"
#endif
#include "rtty_auto.h"
#include "navtex_rx.h"
#include "wefax_rx.h"
#include "wspr_rx.h"
#include "geo.h"
#include "band_plan.h"
#include "battery.h"
#include "sonde_iq.h"
#include "rs41_rx.h"
#include "imet_rx.h"
#include "c50_rx.h"
#include "pocsag_rx.h"
#include "m17_rx.h"
#include "ism_rx.h"
#include "sstv_rx.h"
#include "aprs_rx.h"
#include "ais_rx.h"
#include "wide_iq.h"
#include "mesh_rx.h"
#include "horus_rx.h"
#include "audio_proc.h"
#if COOEE_CNR
#include "ap_cnr.h"
#endif
#include "noise_blanker.h"
#include "rds.h"
#include "ft8_timesync.h"
#include "utc_clock.h"
#include "ili9488.h"
#include "ft6x36.h"
#include "gfx.h"
#include "spectrum.h"
#include "spec_fft.h"
#include "console.h"
#include "settings.h"
#include "ui.h"
#include "mirror.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#include <malloc.h>

#define SPLASH_MS 2000u                   /* "Cooee SDR" splash at boot and on wake */

#ifndef FW_GIT_REV
#define FW_GIT_REV "unknown"
#endif

#define IF_SHIFT_HZ 12000u            /* dial sits 12 kHz above the tuner LO (away from DC) */
#define WFM_SHIFT_HZ 0u               /* WFM needs the whole 160 kHz: station at the centre */
#define SAVE_DELAY_MS 4000u

__attribute__((section(".axisram"))) static rx_t s_rx;
__attribute__((section(".axisram"))) static aout_t s_aout;
static nb_t   s_nb;
__attribute__((section(".axisram"))) static audio_proc_t s_ap;
static ap_config_t s_ap_cfg;                  /* main loop -> ISR */
static volatile bool s_ap_pending;
static volatile float s_level_dbfs = -120.0f; /* passband level for the squelch (main loop, 4 Hz) */
__attribute__((section(".axisram"))) static cw_rx_t   s_cw;
static rtty_auto_t *s_rtty;                      /* classic RTTY, its tones/baud/polarity found (heap, ~36 KB) */
__attribute__((section(".axisram"))) static navtex_rx_t s_navtex;
static volatile bool s_running;

/* decoder audio ring (16 kHz float) with time stamp of the newest sample */
#define DRING 32768u
__attribute__((section(".d2_ram"))) static float s_dring[DRING];   /* 128 KB, D2-SRAM (non-cacheable, sequential use) */
static volatile uint32_t s_dw;
static volatile int64_t  s_dw_utc;
static volatile uint32_t s_dw_seq;

/* panorama snapshot: ISR copies SPEC_FFT_N IQ frames when the main loop asks */
__attribute__((section(".axisram"))) static int16_t s_snap[SPEC_FFT_N * 2];
static volatile bool s_snap_req, s_snap_ready;
__attribute__((section(".axisram"))) static spec_t s_spec;

/* stats */
static volatile uint32_t s_isr_cycles, s_isr_blocks;
/* HARD > HW Status: the lines on show and what they are computed from (AXI SRAM:
 * DTCM is full; NOLOAD, so cleared at boot) */
typedef struct {
    ui_hw_t  hw;
    uint32_t blk, cyc, at;           /* ISR counters and time at the last fill */
    float    load;                   /* DSP (I/Q interrupt) load %, < 0 unknown */
    bool     shown, touch_ok;
    uint8_t  touch_chip;
} hwv_t;
__attribute__((section(".axisram"))) static hwv_t s_hwv;
static volatile float    s_iq_peak;
typedef struct { int32_t mn[2], mx[2]; int64_t sum[2]; uint64_t sq[2]; uint32_t n, full; } iqstat_t;
static iqstat_t s_iqs = { { 32767, 32767 }, { -32768, -32768 }, { 0, 0 }, { 0, 0 }, 0, 0 };
static volatile int32_t s_out_peak;
static volatile bool    s_tone;
static int16_t  s_tone_tab[160];
static uint32_t s_tone_ph;
/* HARD > Haptic, audio: a "tap" added to the output, 2.5 kHz decaying in ~3 ms (160 kHz) */
#define CLICK_N 1600
static int16_t  s_click_tab[CLICK_N];
static volatile uint32_t s_click_i = CLICK_N;    /* main sets 0 to start; the ISR counts up */
static uint32_t s_flash_until;                   /* HARD > Haptic, flash: panel inverted until then */
static volatile bool s_iq_log = true;

/* settings: what the UI edits, what the hardware has, what FRAM has */
static settings_t s_set, s_hw, s_saved;
static bool s_hw_valid, s_save_ok;
static uint32_t s_changed_at;
static ui_status_t s_st;
static uint32_t s_real_lo;
/* overload protection (ours, not stock): IF gain backs off while the codec clips */
static int s_backoff_db;
static volatile uint32_t s_clip_count;
static volatile float s_pk250;
/* RF GAIN one step past 59 is "AGC": dsp/rf_agc.c sets the IF gain from the I/Q peak */
#define RF_GAIN_AGC 60
__attribute__((section(".axisram"))) static rf_agc_t s_rfagc;   /* NOLOAD: rf_agc_init() at boot */
static bool rf_agc_on(void) { return s_set.rf_gain >= RF_GAIN_AGC; }
static int eff_gain(void)
{
    if (rf_agc_on()) return s_rfagc.gain;
    int g = (int)s_set.rf_gain - s_backoff_db; return g < 0 ? 0 : g;
}
static char s_boot_fram[120], s_boot_clock[80];
static char s_boot_touch[112];            /* the touch-controller boot line, for status */
static bool s_clock_set;               /* UTC came from the RTC, HARD > Set Clock or `make settime` */
static uint32_t s_rtc_synced_at;       /* board_millis() of the last FT8 write-back check, 0 = never */

void app_tick_1khz(void) { utc_tick_1khz(); }

/* SONDE decoder: its own 32 kHz complex tap of the 160 kHz I/Q (RS41 is 4800 Bd GFSK,
 * too wide for the 16 kHz audio the other decoders use) */
static sonde_iq_t s_siq;
static pocsag_rx_t *s_pocsag;
static m17_rx_t *s_m17;
static ism_rx_t *s_ism;                      /* ISM 433.92 MHz OOK (heap while selected) */
static sstv_rx_t *s_sstv;
static wefax_rx_t *s_wefax;                  /* WEFAX (heap while selected; draws into s_sstv_img) */
static aprs_rx_t *s_aprs;
static uint16_t *s_sstv_img;                 /* UI_SSTV_W x UI_SSTV_H RGB565, heap */
static int s_sstv_w = UI_SSTV_W, s_sstv_h = UI_SSTV_H;
static sonde_iq_sample_t *s_siq_ring;
static sonde_iq_t s_siq2;                    /* AIS channel B (s_siq = channel A) */
static sonde_iq_sample_t *s_siq2_ring;
static ais_rx_t *s_ais[2];
static wide_iq_t s_wiq;                      /* MESH: full-rate 160 kHz I/Q tap */
static wide_iq_sample_t *s_wiq_ring;
static mesh_rx_t *s_mesh;
#define WIQ_RING WIDE_IQ_RING_DEFAULT
#define AIS_SPLIT_HZ 25000                   /* dial 162.000: A 161.975, B 162.025 */
#define AIS_NAMES 48
typedef struct { uint32_t mmsi; char name[35]; } ais_name_t;   /* as ais_msg_t.name */
static ais_name_t *s_ais_names;               /* heap, with the decoder */
static unsigned s_ais_next;

static rs41_rx_t *s_rs41;
static imet_rx_t *s_imet;                    /* SONDE, type iMet-4 */
static c50_rx_t *s_c50;                      /* SONDE, type SRS-C50 */
#define SIQ_RING 8192u
static horus_rx_t *s_horus;          /* HORUS decoder (USB audio, heap while selected) */

void app_sai_block(const int16_t *iq, int16_t *out, uint32_t frames)
{
    uint32_t c0 = DWT->CYCCNT;
    float audio[SAI_FRAMES / RX_DECIM + 4], right[SAI_FRAMES / RX_DECIM + 4];
    if (s_ap_pending) { audio_proc_config(&s_ap, &s_ap_cfg); s_ap_pending = false; }
    nb_process_iq16(&s_nb, (int16_t *)iq, frames);   /* in place on our own DMA buffer (half not in use by DMA) */
    /* WFM stereo: L in audio[], R in right[] (both = mono until the pilot locks) */
    const bool stereo = s_rx.m.mode == RX_MODE_WFM && s_rx.stereo_on;
    size_t n = rx_process_stereo(&s_rx, iq, frames, audio, stereo ? right : NULL, sizeof audio / sizeof audio[0]);
    float mono[SAI_FRAMES / RX_DECIM + 4];
    if (stereo) for (size_t i = 0; i < n; ++i) mono[i] = 0.5f * (audio[i] + right[i]);
    float *dec_in = stereo ? mono : audio;            /* decoders and USB audio get mono */
    sonde_iq_process(&s_siq, iq, frames);            /* return at once unless a 32 kHz I/Q decoder is on */
    sonde_iq_process(&s_siq2, iq, frames);
    wide_iq_process(&s_wiq, iq, frames);

    int16_t pk = 0;
    for (uint32_t i = 0; i < frames * 2; i += 16) { int16_t v = iq[i] < 0 ? -iq[i] : iq[i]; if (v > pk) pk = v; }
    if (pk / 32768.0f > s_iq_peak) s_iq_peak = pk / 32768.0f;
    if (pk / 32768.0f > s_pk250) s_pk250 = pk / 32768.0f;
    for (uint32_t i = 0; i < frames; ++i) {
        const int32_t v[2] = { iq[2 * i + 1], iq[2 * i] };     /* I (R), Q (L) */
        for (int c = 0; c < 2; ++c) {
            if (v[c] < s_iqs.mn[c]) s_iqs.mn[c] = v[c];
            if (v[c] > s_iqs.mx[c]) s_iqs.mx[c] = v[c];
            s_iqs.sum[c] += v[c];
            s_iqs.sq[c]  += (uint64_t)(v[c] * v[c]);
            if (v[c] >= 32767 || v[c] <= -32767) { s_iqs.full++; s_clip_count++; }
        }
    }
    s_iqs.n += frames;

    uint32_t w = s_dw;
    for (size_t i = 0; i < n; ++i) s_dring[(w + i) % DRING] = dec_in[i];
    s_dw_seq++;
    s_dw = w + (uint32_t)n;
    s_dw_utc = utc_now_ms();
    s_dw_seq++;

    if (s_snap_req && !s_snap_ready) {
        memcpy(s_snap, iq, sizeof s_snap);
        s_snap_req = false; s_snap_ready = true;
    }

    if (stereo) {
        audio_proc_run_stereo(&s_ap, audio, right, n, s_level_dbfs);
        for (size_t i = 0; i < n; ++i) mono[i] = 0.5f * (audio[i] + right[i]);
        usb_audio_push(iq, frames, mono, (uint32_t)n);
        aout_push_stereo(&s_aout, audio, right, n);
    } else {
        audio_proc_run(&s_ap, audio, n, s_level_dbfs);   /* NR, AGC, EQ, squelch */
        usb_audio_push(iq, frames, audio, (uint32_t)n);
        aout_push(&s_aout, audio, n);
    }
    aout_render(&s_aout, out, frames);
    if (s_tone)
        for (uint32_t i = 0; i < frames; ++i) {
            out[2 * i] = out[2 * i + 1] = s_tone_tab[s_tone_ph];
            if (++s_tone_ph == 160) s_tone_ph = 0;
        }
    for (uint32_t i = 0, k = s_click_i; i < frames && k < CLICK_N; ++i, ++k) {
        for (int c = 0; c < 2; ++c) {
            int32_t v = out[2 * i + c] + s_click_tab[k];
            out[2 * i + c] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        s_click_i = k + 1;
    }
    int32_t op = s_out_peak;
    for (uint32_t i = 0; i < frames * 2; i += 4) { int32_t v = out[i] < 0 ? -out[i] : out[i]; if (v > op) op = v; }
    s_out_peak = op;

    s_isr_cycles += DWT->CYCCNT - c0;
    s_isr_blocks++;
}

/* ------------------------------------------------------------------ radio */
static rx_mode_t rx_mode_for(int dm)
{
    switch (dm) {
    case DM_LSB: return RX_MODE_LSB;
    case DM_USB: return RX_MODE_USB;
    case DM_CW:  return RX_MODE_CW;
    case DM_NFM: return RX_MODE_NFM;
    case DM_WFM: return RX_MODE_WFM;
    case DM_SAM: return s_set.sam_sb == 1 ? RX_MODE_SAMU : s_set.sam_sb == 2 ? RX_MODE_SAML : RX_MODE_SAM;
    default:     return RX_MODE_AM;
    }
}

static void set_demod(int dm, int lo, int hi)
{
    static rx_modecfg_t staging;            /* filter design outside the ISR */
    const rx_mode_t rm = rx_mode_for(dm);
    /* SAM-U / SAM-L: the SAM edges (default 0..4500) as one sideband, its low edge at 100 Hz
     * or more so the carrier stays out (a one-sided filter from 0 Hz would pass it, doubled) */
    if ((rm == RX_MODE_SAMU || rm == RX_MODE_SAML) && lo < 100) lo = 100;
    rx_design_mode(&staging, rm, (float)lo, (float)hi);
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);
    rx_apply_mode(&s_rx, &staging);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
}

static void rx_locked(void (*f)(rx_t *, int), int v) { NVIC_DisableIRQ(DMA2_Stream5_IRQn); f(&s_rx, v); NVIC_EnableIRQ(DMA2_Stream5_IRQn); }

/* AUDIO menu -> audio_proc + noise blanker. Value ranges are ours (stock ranges unrecovered). */
/* Stock's S-meter correction for "LNA/MIX1 GR" depends on the band (0x08008668..0x0800871e):
 * -24 dB below 250 MHz, -7 dB 250 MHz-1 GHz, -4.5 dB 1-2 GHz. "MIX/MIX2 GR" is -19 dB at
 * every frequency (0x080086f4). The preamp +15 dB is ours (unverified). */
static float lna_gr_db(uint32_t hz) { return hz < 250000000u ? 24.0f : hz < 1000000000u ? 7.0f : 4.5f; }
/* LNA/MIX1 GR in effect at hz. Auto: on 1.8-4.5 MHz (160 and 80 m), where the optional HF
 * board's 1.5-4.5 MHz band-pass would keep medium wave out; without it, strong MW stations
 * mix in the tuner into false AM "stations" on 80 m, and GR removes them (bench 2026-12-16). */
static bool lna_on(const settings_t *s, uint32_t hz)
{
    return s->lna_gr == 1 || (s->lna_gr == 2 && hz >= 1800000u && hz < 4500000u);
}

#define SPEC_BOTTOM_DBM (-130.0f)          /* panorama scale bottom (spec_to_dbm()) */

/* front-end gain in use, dB, for the S-meter, the squelch threshold and the panorama */
static float front_gain_db(void)
{
    return (float)eff_gain() - (lna_on(&s_set, s_set.freq_hz) ? lna_gr_db(s_set.freq_hz) : 0.0f) - (s_set.mix_gr ? 19.0f : 0.0f)
           + (s_set.preamp ? 15.0f : 0.0f);
}

/* Neural NR memory (ap_hn_t, 47 KB): heap, only while NR N is on. Kept in AXI SRAM it left FT8
 * (328 KB in one block) no room to start. Attached and detached with the audio interrupt masked:
 * that interrupt is the only user. */
static ap_hn_t *s_hn;

static void hn_release(void)
{
    if (!s_hn) return;
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);
    audio_proc_attach_hn(&s_ap, NULL);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    free(s_hn); s_hn = NULL;
}

static bool hn_acquire(void)
{
    if (s_hn) return true;
    ap_hn_t *h = malloc(sizeof *h);
    if (!h || ap_hn_init(h) != 0) { free(h); return false; }
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);
    audio_proc_attach_hn(&s_ap, h);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    s_hn = h;
    return true;
}

/* NR N cannot get its memory (a big decoder holds the heap): NR off, and say so. Off rather than
 * the spectral NR, so the rail box's cycle (off, NR, NR N) still comes back round to off. */
static void hn_give_up(const char *why)
{
    hn_release();
    if (s_set.nr_type != NR_TYPE_NEURAL) return;
    s_set.nr_type = NR_TYPE_SPECTRAL; s_set.nr_on = 0;
    ui_decode_line("NR N: no room next to this decoder (NR off)");
    rtt_printf("NR N: %s; NR off\n", why);
}

static void apply_audio(void)
{
    ap_config_t c;
    ap_config_default(&c);
    if (s_set.nr_on && s_set.nr_type == NR_TYPE_NEURAL) { if (!hn_acquire()) hn_give_up("no heap for its 47 KB"); }
    else hn_release();
    c.nr_on = s_set.nr_on; c.nr_thresh = s_set.nr_thresh; c.nr_neural = s_set.nr_type == NR_TYPE_NEURAL;
    c.anf_mode = (s_set.mode == DM_WFM || s_set.mode == DM_CW) ? 0 : s_set.anf_mode;   /* it would eat the CW note / the music */
    c.bw_hz = (float)(s_set.bw_hi[s_set.mode] - (s_set.mode == DM_USB || s_set.mode == DM_LSB || s_set.mode == DM_CW ? s_set.bw_lo[s_set.mode] : 0));
    c.agc_mode = (ap_agc_mode_t)s_set.agc_mode;
    c.agc_lim_db = 20.0f * log10f(s_set.agc_lim / 100.0f);
    c.agc_gain_db = s_set.agc_gain;
    c.manual_gain_db = s_set.man_gain;
    c.eq = s_set.mode == DM_WFM ? (ap_eq_preset_t)s_set.eq_type : AP_EQ_OFF;
    c.sql_on = s_set.sql_on;
    /* SQL threshold 0..100 on the S-meter scale (-127..-33 dBm) -> passband dBFS */
    float thr_dbm = -127.0f + s_set.sql_thresh * 0.94f;
    float g = front_gain_db();
    c.sql_thresh_db = thr_dbm + g + 45.0f;
    c.sql_hyst_db = 3.0f;
    c.asq_on = s_set.asql_on;
    c.asq_kind = s_set.mode == DM_NFM ? AP_ASQ_FM_NOISE : AP_ASQ_SNR;
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);               /* the SAI block reads s_ap_cfg */
    s_ap_cfg = c;
    s_ap_pending = true;
    nb_set(&s_nb, s_set.nb_on, (float)s_set.nb_thresh, s_set.nb_config + 1);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
}

/* MESH: LO on the channel centre (LoRa is wider than the I/Q; keep it symmetric) */
static uint32_t if_shift(void)
{
    if (s_set.mode == DM_WFM || s_set.decoder == DEC_MESH || s_set.freq_hz <= IF_SHIFT_HZ)
        return WFM_SHIFT_HZ;
    return IF_SHIFT_HZ;
}


/* where the taps' channels sit in the I/Q (dial, or AIS A/B either side of it) */
static void siq_set_shifts(void)
{
    float base = (float)((int64_t)s_set.freq_hz - (int64_t)s_real_lo);
    float split = s_set.decoder == DEC_AIS ? (float)AIS_SPLIT_HZ : 0.0f;
    sonde_iq_set_shift(&s_siq, base - split);
    sonde_iq_set_shift(&s_siq2, base + split);
    sonde_iq_set_iq(&s_siq, s_rx.iq_swap, s_rx.q_invert);
    sonde_iq_set_iq(&s_siq2, s_rx.iq_swap, s_rx.q_invert);
    wide_iq_set_shift(&s_wiq, base);                   /* channel centre to 0 Hz */
    wide_iq_set_iq(&s_wiq, s_rx.iq_swap, s_rx.q_invert);
    /* the blanker fills its gaps with the dial at 0 Hz; it sees the raw slots, so one of the
     * swap and the invert mirrors the dial to the other side (both: back again) */
    nb_set_shift(&s_nb, (s_rx.iq_swap != 0) != (s_rx.q_invert != 0) ? -base : base);
}

static float s_spec_off_hz;                     /* spectrum centre - LO (set by retune) */
/* FT8/FT4/WSPR: the scope and waterfall show the receiver's audio, 0-3 kHz (WSJT-X wide
 * graph); a long press there shows the spot map instead (ui.c) */
static bool audio_scope(void)
{
    bool dflt = s_set.decoder == DEC_FT8 || s_set.decoder == DEC_FT4 || s_set.decoder == DEC_WSPR;
    return dflt != (s_set.scope_flip != 0);                /* the AUDIO / RF button swaps them */
}

/* IF gain only (RF AGC): same LO, so msi001_tune() writes just reg1; decoders and the
 * channel shift are left alone. The squelch threshold follows the gain (apply_audio). */
static void apply_audio(void);
static void apply_if_gain(void)
{
    uint32_t lo = s_set.freq_hz - if_shift();
    int64_t corr = (int64_t)lo * s_set.fcorr_hz / 100000000LL;
    msi001_gain_t g = { .if_gain_db = (uint8_t)eff_gain(), .lna_reduce = lna_on(&s_set, s_set.freq_hz), .mixer_reduce = s_set.mix_gr };
    msi001_tune((uint32_t)((int64_t)lo + corr), &g);
    apply_audio();
}

/* RTTY on the audio scope: dashed guides on the mark and space tones the decoder uses (found or fixed),
 * so the signal can be tuned onto them. None while it searches, in RF view, or with another decoder. */
static void rtty_guides(void)
{
    int g[2] = { -1, -1 };
    if (s_st.audio_scope && s_set.decoder == DEC_RTTY && s_rtty) {
        rtty_auto_status_t st; rtty_auto_get_status(s_rtty, &st);
        if (st.locked && st.shift_hz > 0) {
            const float ahpc = SPEC_AUD_SPAN_HZ / SPEC_COLS, lo = st.centre_hz - 0.5f * st.shift_hz, hi = st.centre_hz + 0.5f * st.shift_hz;
            const float f[2] = { st.reversed ? hi : lo, st.reversed ? lo : hi };   /* mark, space */
            for (int k = 0; k < 2; ++k) { int x = (int)lroundf(f[k] / ahpc); g[k] = x >= 0 && x < SPEC_COLS ? x : -1; }
        }
    }
    s_spec.guide_x[0] = g[0]; s_spec.guide_x[1] = g[1];
}

static void retune(void)
{
    uint32_t dial = s_set.freq_hz;
    uint32_t lo = dial - if_shift();
    {   /* RF AGC: a jump beyond the I/Q span leaves the signals it remembered */
        static uint32_t agc_lo;
        if ((lo > agc_lo ? lo - agc_lo : agc_lo - lo) > 80000u) rf_agc_retune(&s_rfagc);
        agc_lo = lo;
    }
    /* F correct: Hz of error at 100 MHz, scaled with frequency (a reference-oscillator error) */
    int64_t corr = (int64_t)lo * s_set.fcorr_hz / 100000000LL;
    msi001_gain_t g = { .if_gain_db = (uint8_t)eff_gain(), .lna_reduce = lna_on(&s_set, dial), .mixer_reduce = s_set.mix_gr };
    uint32_t real = msi001_tune((uint32_t)((int64_t)lo + corr), &g);
    real = (uint32_t)((int64_t)real - corr);
    fe_set_frequency(dial);
    rx_set_shift(&s_rx, (float)((int64_t)dial - real));
    s_real_lo = real;
    siq_set_shifts();
    if (s_rs41) rs41_rx_reset(s_rs41);
    if (s_imet) imet_rx_reset(s_imet);
    if (s_c50) c50_rx_reset(s_c50);
    if (s_pocsag) pocsag_rx_reset(s_pocsag);
    if (s_m17) m17_rx_reset(s_m17);
    if (s_ism) ism_rx_reset(s_ism);
    for (int i = 0; i < 2; ++i) if (s_ais[i]) ais_rx_reset(s_ais[i]);
    if (s_mesh) lora_rx_reset(mesh_rx_phy(s_mesh));
    if (s_sstv) sstv_rx_reset(s_sstv);
    if (s_aprs) aprs_rx_reset(s_aprs);
    if (s_horus) horus_rx_reset(s_horus);
    float hpc = spec_fft_hz_per_col(s_set.zoom);
    /* Spectrum centre: at 1x the whole +-80 kHz I/Q band around the LO fills the screen and
     * the dial marker sits right of centre by the IF shift; at 2x/4x it is centred on the dial. */
    uint32_t centre = s_set.zoom == 2 || s_set.zoom == 4 ? dial : real;
    s_spec_off_hz = (float)((int64_t)centre - (int64_t)real);
    s_spec.marker_x = SPEC_COLS / 2 + (int)lroundf((float)((int64_t)dial - (int64_t)centre) / hpc);
    /* passband shading */
    int lo_e = s_set.bw_lo[s_set.mode], hi_e = s_set.bw_hi[s_set.mode];
    float a, b;
    switch (s_set.mode) {
    case DM_LSB: a = -hi_e; b = -lo_e; break;
    case DM_USB: case DM_CW: a = lo_e; b = hi_e; break;
    default: a = -hi_e; b = hi_e; break;
    }
    s_spec.band_x0 = s_spec.marker_x < 0 ? -1 : s_spec.marker_x + (int)lroundf(a / hpc);
    s_spec.band_x1 = s_spec.marker_x < 0 ? -1 : s_spec.marker_x + (int)lroundf(b / hpc);
    s_st.centre_hz = centre; s_st.hz_per_col = hpc;
    s_st.audio_scope = audio_scope();
    if (s_st.audio_scope) {                          /* audio: 0 Hz at column 0, the passband shaded, no marker */
        float ahpc = SPEC_AUD_SPAN_HZ / SPEC_COLS, f0 = fabsf(a), f1 = fabsf(b);
        if (f0 > f1) { float t = f0; f0 = f1; f1 = t; }
        if (a < 0 && b > 0) { f0 = (float)lo_e; f1 = (float)hi_e; }   /* AM, FM, SAM: the audio is lo..hi */
        s_spec.marker_x = -1;
        s_spec.band_x0 = (int)lroundf(f0 / ahpc);
        s_spec.band_x1 = (int)lroundf(f1 / ahpc);
        if (s_spec.band_x1 >= SPEC_COLS) s_spec.band_x1 = SPEC_COLS - 1;
        s_st.centre_hz = (uint32_t)(SPEC_AUD_SPAN_HZ / 2); s_st.hz_per_col = ahpc;
    }
    rtty_guides();
}

static void on_text(const char *t, void *u) { (void)u; ui_decode_text(t); rtt_printf("%s", t); }

static void on_wspr(const wspr_decode_t *d, void *u)
{
    (void)u;
    int64_t t = d->slot_start_ms / 1000;
    char line[80];
    snprintf(line, sizeof line, "%02d%02d %+3d %+4.1f %4.0f %+d %s", (int)((t / 3600) % 24), (int)((t / 60) % 60),
             (int)lroundf(d->snr_db), d->dt_s, d->freq_hz, (int)lroundf(d->drift_hz), d->text);
    rtt_printf("wspr: %s\n", line);
    ui_decode_line(line);
    ui_wspr_spot(d->text, d->snr_db, d->slot_start_ms);
}

/* "from home" part of a balloon line: distance, bearing, elevation (needs `qth`) */
static void look_text(char *o, size_t n, double lat, double lon, double alt_m)
{
    double hl, ho;
    if (!s_set.qth[0] || !geo_locator_to_latlon(s_set.qth, &hl, &ho)) { snprintf(o, n, "set qth for range/bearing"); return; }
    geo_look_t g = geo_look(hl, ho, 0.0, lat, lon, alt_m);
    snprintf(o, n, "%.1f km  brg %03.0f  el %.1f", g.dist_km, g.bearing_deg, g.elev_deg);
}

static void on_rs41(const rs41_frame_t *f, void *u)
{
    (void)u;
    char l1[64], l2[64], l3[64], lk[40];
    snprintf(l1, sizeof l1, "RS41 %s #%lu%s", f->serial[0] ? f->serial : "?", (unsigned long)f->frame,
             f->burstkill == 1 ? " BK" : "");
    if (f->have_pos) {
        snprintf(l2, sizeof l2, "%.5f %.5f %.0fm %+.1fm/s", f->lat, f->lon, f->alt_m, f->climb);
        look_text(lk, sizeof lk, f->lat, f->lon, f->alt_m);
        snprintf(l3, sizeof l3, "%s  %+.1fk", lk, f->freq_offset_hz / 1000.0f);
    } else {
        snprintf(l2, sizeof l2, "no GPS position yet");
        snprintf(l3, sizeof l3, "SNR %.0f dB  off %+.1f kHz", f->snr_db, f->freq_offset_hz / 1000.0f);
    }
    ui_clear_decodes();
    ui_decode_line(l1); ui_decode_line(l2); ui_decode_line(l3);
    if (f->have_pos) ui_geo_set(f->lat, f->lon);
    rtt_printf("RS41 %s #%lu %.5f %.5f %.0fm %.1fm/s %.0fdeg %+.1fm/s sv%d rs%d/%d snr%.1fdB off%+.0fHz fq%lu batt%.1fV%s\n",
               f->serial, (unsigned long)f->frame, f->have_pos ? f->lat : 0.0, f->have_pos ? f->lon : 0.0,
               f->have_pos ? f->alt_m : 0.0, f->vel_h, f->heading, f->climb, f->sats, f->rs_errors[0], f->rs_errors[1],
               f->snr_db, f->freq_offset_hz, (unsigned long)f->tx_freq_khz, f->batt_v, f->burstkill == 1 ? " burstkill" : "");
}

static void on_imet(const imet_frame_t *f, void *u)
{
    (void)u;
    char l1[64], l2[64], l3[64], lk[40];
    if (f->have_ptu) snprintf(l1, sizeof l1, "iMet #%u %.1fC %.0f%% %.0fhPa", f->frame, (double)f->temp_c, (double)f->rh, (double)f->press_hpa);
    else snprintf(l1, sizeof l1, "iMet %02d:%02d:%02d", f->hour, f->min, f->sec);
    if (f->fix) {
        snprintf(l2, sizeof l2, "%.5f %.5f %.0fm %+.1fm/s", f->lat, f->lon, (double)f->alt_m, (double)f->climb);
        look_text(lk, sizeof lk, f->lat, f->lon, f->alt_m);
        snprintf(l3, sizeof l3, "%s  sv%d", lk, f->sats);
    } else {
        snprintf(l2, sizeof l2, "no GPS fix yet (0 satellites)");
        l3[0] = 0;
    }
    ui_clear_decodes();
    ui_decode_line(l1); ui_decode_line(l2); if (l3[0]) ui_decode_line(l3);
    if (f->fix) ui_geo_set(f->lat, f->lon);
    if (f->fix) rtt_printf("IMET #%u %02d:%02d:%02d %.5f %.5f %.0fm %+.1fm/s sv%d", f->have_ptu ? f->frame : 0u, f->hour, f->min, f->sec,
                           f->lat, f->lon, (double)f->alt_m, (double)f->climb, f->sats);
    else rtt_printf("IMET #%u %02d:%02d:%02d no fix", f->have_ptu ? f->frame : 0u, f->hour, f->min, f->sec);
    if (f->have_ptu) rtt_printf(" T%.2fC U%.1f%% P%.2fhPa batt%.1fV", (double)f->temp_c, (double)f->rh, (double)f->press_hpa, (double)f->batt_v);
    rtt_printf(" dc%+.0fHz\n", (double)f->freq_offset_hz);
}

static void on_c50(const c50_frame_t *f, void *u)
{
    (void)u;
    char l1[64], l2[64], l3[64], lk[40], sn[16] = "?", tp[32] = "";
    if (f->have_serial) snprintf(sn, sizeof sn, "%lu", (unsigned long)f->serial);
    if (f->have_temp) snprintf(tp, sizeof tp, " %.1fC", (double)f->temp_c);
    if (f->have_rh) snprintf(tp + strlen(tp), sizeof tp - strlen(tp), " %.0f%%", (double)f->rh);
    snprintf(l1, sizeof l1, "C50 %s%s", sn, tp);
    if (f->have_pos) {
        snprintf(l2, sizeof l2, "%.5f %.5f %.0fm %+.1fm/s", f->lat, f->lon, (double)f->alt_m, (double)f->climb);
        look_text(lk, sizeof lk, f->lat, f->lon, f->alt_m);
        snprintf(l3, sizeof l3, "%s", lk);
    } else {
        snprintf(l2, sizeof l2, "%.0fm %+.1fm/s, no position yet", (double)f->alt_m, (double)f->climb);
        l3[0] = 0;
    }
    ui_clear_decodes();
    ui_decode_line(l1); ui_decode_line(l2); if (l3[0]) ui_decode_line(l3);
    if (f->have_pos) ui_geo_set(f->lat, f->lon);
    rtt_printf("C50 %s", sn);
    if (f->have_date) rtt_printf(" %04d-%02d-%02d", f->year, f->month, f->day);
    if (f->have_time) rtt_printf(" %02d:%02d:%02d", f->hour, f->min, f->sec);
    if (f->have_pos) rtt_printf(" %.5f %.5f", f->lat, f->lon);
    rtt_printf(" %.1fm %+.1fm/s", (double)f->alt_m, (double)f->climb);
    if (f->have_temp) rtt_printf(" T%.2fC", (double)f->temp_c);
    if (f->have_rh) rtt_printf(" U%.1f%%", (double)f->rh);
    rtt_printf(" dc%+.0fHz\n", (double)f->freq_offset_hz);
}

static void on_horus(const horus_rx_packet_t *p, void *u)
{
    (void)u;
    char l1[64], l2[64], l3[64], lk[40], id[28];
    if (p->callsign[0]) snprintf(id, sizeof id, "%s", p->callsign);
    else snprintf(id, sizeof id, "ID %u", (unsigned)p->payload_id);
    const char *fmt = p->fmt == HORUS_FMT_V1 ? "v1" : p->fmt == HORUS_FMT_V2 ? "v2" : "RTTY";
    if (p->hour >= 0) snprintf(l1, sizeof l1, "%s %s #%lu %02d:%02d:%02d", fmt, id, (unsigned long)p->seq, p->hour, p->min, p->sec);
    else snprintf(l1, sizeof l1, "%s %s #%lu", fmt, id, (unsigned long)p->seq);
    bool pos = !isnan(p->lat) && !isnan(p->lon);
    if (pos) snprintf(l2, sizeof l2, "%.5f %.5f %.0fm", p->lat, p->lon, isnan(p->alt_m) ? 0.0 : (double)p->alt_m);
    else snprintf(l2, sizeof l2, "no position");
    if (pos) look_text(lk, sizeof lk, p->lat, p->lon, isnan(p->alt_m) ? 0.0 : (double)p->alt_m);
    else lk[0] = 0;
    snprintf(l3, sizeof l3, "%s%sSNR %.0f %+.0fHz", lk, lk[0] ? "  " : "", (double)p->snr_db, (double)p->foff_hz);
    ui_clear_decodes();
    ui_decode_line(l1); ui_decode_line(l2); ui_decode_line(l3);
    if (pos) ui_geo_set(p->lat, p->lon);
    rtt_printf("HORUS %s %s seq %lu %02d:%02d:%02d %.5f %.5f %.0fm %.0fkm/h sv%d %.1fC %.2fV snr%.1fdB tones %.0f..%.0fHz off%+.0fHz fec%d%s\n",
               fmt, id, (unsigned long)p->seq, p->hour, p->min, p->sec, pos ? p->lat : 0.0, pos ? p->lon : 0.0,
               isnan(p->alt_m) ? 0.0 : (double)p->alt_m, isnan(p->speed_kmh) ? 0.0 : (double)p->speed_kmh, p->sats,
               isnan(p->temp_c) ? 0.0 : (double)p->temp_c, isnan(p->batt_v) ? 0.0 : (double)p->batt_v, (double)p->snr_db,
               (double)p->tone_hz[0], (double)p->tone_hz[p->n_tones > 0 ? p->n_tones - 1 : 0], (double)p->foff_hz,
               p->fec_corrected, p->crc_ok ? "" : " CRC BAD");
    if (p->fmt == HORUS_FMT_RTTY) rtt_printf("  $$%s\n", p->text);
}

static void horus_stop(void) { horus_rx_destroy(s_horus); s_horus = NULL; }

static bool horus_start(void)
{
    horus_stop();
    horus_rx_cfg_t c; horus_rx_default_cfg(&c);
    c.sample_rate = RX_FS_OUT;
    s_horus = horus_rx_create(&c, on_horus, NULL);
    if (s_horus) rtt_printf("horus: %lu bytes of heap; USB, dial ~1.5 kHz below the payload frequency\n",
                            (unsigned long)horus_rx_mem_bytes(&c));
    return s_horus != NULL;
}

/* 32 kHz I/Q taps (dsp/sonde_iq.c) for the decoders that demodulate themselves:
 * SONDE (RS41), POCSAG, AIS (two channels), M17. */
static void siq_stop(void)
{
    if (!s_siq_ring && !s_siq2_ring) return;
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);              /* not inside sonde_iq_process */
    sonde_iq_enable(&s_siq, 0);
    sonde_iq_attach(&s_siq, NULL, 0);
    sonde_iq_enable(&s_siq2, 0);
    sonde_iq_attach(&s_siq2, NULL, 0);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    free(s_siq_ring); s_siq_ring = NULL;
    free(s_siq2_ring); s_siq2_ring = NULL;
}

static bool siq_start(bool two)
{
    siq_stop();
    s_siq_ring = malloc(SIQ_RING * sizeof *s_siq_ring);
    if (two) s_siq2_ring = malloc(SIQ_RING * sizeof *s_siq2_ring);
    if (!s_siq_ring || (two && !s_siq2_ring)) { siq_stop(); return false; }
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);
    sonde_iq_attach(&s_siq, s_siq_ring, SIQ_RING);
    sonde_iq_flush(&s_siq);
    sonde_iq_enable(&s_siq, 1);
    if (two) {
        sonde_iq_attach(&s_siq2, s_siq2_ring, SIQ_RING);
        sonde_iq_flush(&s_siq2);
        sonde_iq_enable(&s_siq2, 1);
    }
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    siq_set_shifts();
    return true;
}

#if COOEE_NN
/* ---- CW-DEEP: the DeepCW neural CW decoder (decoders/deepcw_rx.c), ~250 KB of heap */
static deepcw_rx_t *s_deepcw;
static void *s_deepcw_mem;
static uint32_t s_deepcw_cyc;                    /* CPU cycles in deepcw_rx_poll since the last report */

static void deepcw_stop(void)
{
    free(s_deepcw_mem); s_deepcw_mem = NULL; s_deepcw = NULL;
}

static bool deepcw_start(void)
{
    deepcw_stop();
    deepcw_rx_cfg_t c; deepcw_rx_default_cfg(&c);
    c.sample_rate = RX_FS_OUT;
    c.max_seconds = 8.0f;
    int m = s_set.mode;
    if (m == DM_CW || m == DM_USB || m == DM_LSB) {     /* search the passband, within 200..1500 Hz */
        float lo = s_set.bw_lo[m], hi = s_set.bw_hi[m];
        c.search_lo_hz = lo < 200 ? 200 : lo > 1400 ? 1400 : lo;
        c.search_hi_hz = hi > 1500 ? 1500 : hi < c.search_lo_hz + 50 ? c.search_lo_hz + 50 : hi;
    }
    size_t sz = deepcw_rx_size(&c);
    s_deepcw_mem = malloc(sz);
    if (!s_deepcw_mem) { rtt_printf("CW-DEEP: no heap for %lu bytes\n", (unsigned long)sz); return false; }
    s_deepcw = deepcw_rx_init(s_deepcw_mem, &c, on_text, NULL);
    if (!s_deepcw) { rtt_printf("CW-DEEP: model blob bad\n"); deepcw_stop(); return false; }
    s_deepcw_cyc = 0;
    rtt_printf("CW-DEEP: %lu bytes of heap, %.0f s window, pitch search %.0f-%.0f Hz\n", (unsigned long)sz,
               (double)c.max_seconds, (double)c.search_lo_hz, (double)c.search_hi_hz);
    return true;
}

/* model work: steps until ~8 ms are used (one step is at most ~15 ms) */
static void deepcw_work(void)
{
    if (!s_deepcw) return;
    uint32_t c0 = DWT->CYCCNT, lim = clock_cpu_hz() / 125u;
    do deepcw_rx_poll(s_deepcw, 1);
    while (deepcw_rx_busy(s_deepcw) && DWT->CYCCNT - c0 < lim);
    s_deepcw_cyc += DWT->CYCCNT - c0;
    deepcw_rx_status_t st; deepcw_rx_get_status(s_deepcw, &st);
    if (s_st.decoder_busy != st.locked) s_st.decoder_busy = st.locked;   /* "CW-DEEP *" while a signal is tracked */
}

/* ---- RTTY-DEEP: our neural RTTY model (decoders/rttynn_rx.c), ~270 KB of heap */
static rttynn_rx_t *s_rttynn;
static void *s_rttynn_mem;
static uint32_t s_rttynn_cyc;                    /* CPU cycles in rttynn_rx_poll since the last report */

static void rttynn_stop(void)
{
    free(s_rttynn_mem); s_rttynn_mem = NULL; s_rttynn = NULL;
}

static float s_rttynn_centre;                    /* the tones RTTY-DEEP runs on */
static bool  s_rttynn_rev;
static bool rttynn_start(float centre_hz, bool reverse)
{
    rttynn_stop();
    rttynn_rx_cfg_t c; rttynn_rx_default_cfg(&c);
    c.sample_rate = RX_FS_OUT;
    c.centre_hz = centre_hz;
    c.reverse = reverse;
    s_rttynn_centre = centre_hz; s_rttynn_rev = reverse;
    size_t sz = rttynn_rx_size(&c);
    s_rttynn_mem = malloc(sz);
    if (!s_rttynn_mem) { rtt_printf("RTTY-DEEP: no heap for %lu bytes\n", (unsigned long)sz); return false; }
    s_rttynn = rttynn_rx_init(s_rttynn_mem, &c, on_text, NULL);
    if (!s_rttynn) { rtt_printf("RTTY-DEEP: model blob bad\n"); rttynn_stop(); return false; }
    s_rttynn_cyc = 0;
    rtt_printf("RTTY-DEEP: %lu bytes of heap, %.0f s window every %.0f s, centre %.0f Hz, mark %s\n", (unsigned long)sz,
               (double)c.window_s, (double)c.hop_s, (double)centre_hz, reverse ? "upper" : "lower");
    return true;
}

/* model work: steps until ~8 ms are used (one step is at most ~3M instructions) */
static void rttynn_work(void)
{
    if (!s_rttynn) return;
    uint32_t c0 = DWT->CYCCNT, lim = clock_cpu_hz() / 125u;
    do rttynn_rx_poll(s_rttynn, 1);
    while (rttynn_rx_busy(s_rttynn) && DWT->CYCCNT - c0 < lim);
    s_rttynn_cyc += DWT->CYCCNT - c0;
    rttynn_rx_status_t st; rttynn_rx_get_status(s_rttynn, &st);
    if (s_st.decoder_busy != st.active) s_st.decoder_busy = st.active;   /* "RTTY-DEEP *" while text comes */
}
#define NN_ON(p) (p)
#else                                           /* a build without the neural decoders */
#define NN_ON(p) false
static void deepcw_stop(void) {}
static void rttynn_stop(void) {}
#endif

/* RTTY: what the detector found, on the main screen ("45/170 rev"); with RTTY-DEEP
 * chosen, the model runs while the signal is 45.45 Bd / 170 Hz (restarted on the
 * found centre and polarity), classic RTTY copies anything else. */
static uint32_t s_rtty_gen;
static bool s_rtty_rev;
#if COOEE_NN
static bool s_rttynn_failed;
#endif
static void rtty_work(void)
{
    if (s_set.decoder != DEC_RTTY || !s_rtty) return;
    rtty_guides();
    rtty_auto_status_t st; rtty_auto_get_status(s_rtty, &st);
    if (!st.locked) {
        if (strcmp(s_st.dec_info, "search")) snprintf(s_st.dec_info, sizeof s_st.dec_info, "search");
        return;
    }
    if (st.gen != s_rtty_gen || st.reversed != s_rtty_rev) {
        s_rtty_gen = st.gen; s_rtty_rev = st.reversed;
        snprintf(s_st.dec_info, sizeof s_st.dec_info, "%.0f/%.0f%s", (double)st.baud, (double)st.shift_hz, st.reversed ? " rev" : "");
        rtt_printf("RTTY: %.2f Bd, shift %.0f Hz, tones %.0f / %.0f Hz, mark %s\n", (double)st.baud, (double)st.shift_hz,
                   (double)(st.centre_hz - 0.5f * st.shift_hz), (double)(st.centre_hz + 0.5f * st.shift_hz),
                   st.reversed ? "upper" : "lower");
    }
#if COOEE_NN
    if (!s_set.rtty_deep) return;
    bool fits = fabsf(st.baud - 45.45f) < 0.5f && st.shift_hz == 170.0f;
    if (fits && !s_rttynn_failed && (!s_rttynn || fabsf(st.centre_hz - s_rttynn_centre) > 10.0f || st.reversed != s_rttynn_rev)) {
        bool ok = rttynn_start(st.centre_hz, st.reversed);
        rtty_auto_mute(s_rtty, ok);
        if (!ok) { s_rttynn_failed = true; rtt_printf("decoder: RTTY-DEEP start failed: classic RTTY instead\n"); }
    } else if (!fits && s_rttynn) {
        rttynn_stop(); s_st.decoder_busy = false;
        rtty_auto_mute(s_rtty, false);
        rtt_printf("RTTY-DEEP: the signal is not 45.45 Bd / 170 Hz: classic RTTY copies it\n");
    }
#endif
}

#if COOEE_CNR
/* console "nrbench": the voice NR network (dsp/ap_cnr.c) on 200 hops (2 s) of noise and a
 * tone, timed per slice with the cycle counter. The audio interrupt keeps running, so the
 * smallest time of each slice is the clean figure; the mean includes preemption. */
static uint32_t nr_cyc(void) { return DWT->CYCCNT; }
static void nr_bench(void)
{
    ap_cnr_t *c = malloc(sizeof *c);
    if (!c || ap_cnr_init(c)) { rtt_printf("nrbench: no heap (%lu bytes)\n", (unsigned long)sizeof *c); free(c); return; }
    uint32_t mn[CNR_STEPS]; uint64_t tot = 0; uint32_t st = 1;
    for (int s = 0; s < CNR_STEPS; ++s) mn[s] = 0xFFFFFFFFu;
    float in[CNR_HOP], ph = 0.0f;
    const int H = 200;
    for (int h = 0; h < H; ++h) {
        for (int i = 0; i < CNR_HOP; ++i) {
            st = st * 1664525u + 1013904223u;
            ph += 0.3076f; if (ph > 6.2832f) ph -= 6.2832f;
            in[i] = 0.1f * sinf(ph) + 0.05f * ((float)(st >> 8) / 16777216.0f - 0.5f);
        }
        ap_cnr_begin(c, in);
        for (int s = 0; s < CNR_STEPS; ++s) {
            uint32_t c0 = DWT->CYCCNT;
            ap_cnr_work(c, 1);
            uint32_t dc = DWT->CYCCNT - c0;
            tot += dc; if (dc < mn[s]) mn[s] = dc;
        }
        wdg_kick();
    }
    float mhz = (float)clock_cpu_hz() / 1e6f;
    uint32_t sum = 0, big = 0;
    for (int s = 0; s < CNR_STEPS; ++s) { sum += mn[s]; if (mn[s] > big) big = mn[s]; }
    rtt_printf("nrbench: %s (%d int8 weights), per 10 ms hop: %.2f M cycles clean (%.1f %% of the CPU), mean %.2f M; largest slice %.2f ms\n  slices (k cycles):",
               CNR_MODEL_NAME, CNR_PARAMS_Q8, (double)(sum / 1e6f), (double)(sum * 100.0f / (mhz * 1e4f)),
               (double)((float)tot / H / 1e6f), (double)(big / mhz / 1000.0f));
    for (int s = 0; s < CNR_STEPS; ++s) rtt_printf(" %lu", (unsigned long)(mn[s] / 1000));
    rtt_printf("\n");
    uint32_t pt[6];
    ap_cnr_bench_parts(c, nr_cyc, pt);
    rtt_printf("  time slice parts (k cycles): t_ih %lu, t_hh %lu, t_fc %lu, GRU update %lu, layer norm %lu; t_ih matrix loop only %lu\n",
               (unsigned long)(pt[0] / 1000), (unsigned long)(pt[1] / 1000), (unsigned long)(pt[2] / 1000),
               (unsigned long)(pt[3] / 1000), (unsigned long)(pt[4] / 1000), (unsigned long)(pt[5] / 1000));
    free(c);
}
#endif

#if COOEE_NN
/* console "nnbench": one run of each neural network on a fixed 8 s input, timed with the
 * cycle counter (a repeatable measure of the M7 code, whatever is on the air). The
 * decoders are stopped for it (it needs their heap) and started again after. */
static void nn_bench_one(const char *name, void *net, bool cw, int T)
{
    uint64_t tot = 0; uint32_t mx = 0; int steps = 0;
    const char *mxs = "";
    struct { const char *n; uint32_t c; } sg[16]; int ns = 0;          /* cycles per stage */
    for (bool done = false; !done; ++steps) {
        const char *stn = cw ? deepcw_net_stage(net) : rttynn_net_stage(net);
        uint32_t c0 = DWT->CYCCNT;
        done = cw ? deepcw_net_step(net, 1) : rttynn_net_step(net, 1);
        uint32_t dc = DWT->CYCCNT - c0;
        tot += dc; if (dc > mx) { mx = dc; mxs = stn; }
        int k = 0;
        while (k < ns && sg[k].n != stn) ++k;
        if (k == ns && ns < 16) { sg[ns].n = stn; sg[ns].c = 0; ns++; }
        if (k < ns) sg[k].c += dc;
        wdg_kick();
    }
    float mhz = (float)clock_cpu_hz() / 1e6f;
    rtt_printf("nnbench: %s, %d frames (8 s): %.1f M cycles = %.0f ms in %d steps, largest step %.2f ms (%s)\n  ", name, T,
               (double)((float)tot / 1e6f), (double)((float)tot / mhz / 1000.0f), steps, (double)((float)mx / mhz / 1000.0f), mxs);
    for (int i = 0; i < ns; ++i) rtt_printf("%s %.0f ms%s", sg[i].n, (double)((float)sg[i].c / mhz / 1000.0f), i + 1 < ns ? ", " : "\n");
}

static void nn_bench(void)
{
    deepcw_stop(); rttynn_stop(); free(s_rtty); s_rtty = NULL;
    uint32_t st = 12345;
    {   /* CW-DEEP: 3 bins, a keyed tone in the middle one */
        const int T = 8 * 3200 / 48 + 1;
        size_t sz = deepcw_net_size(T);
        void *mem = malloc(sz + (size_t)T * 3 * 4);
        if (!mem) rtt_printf("nnbench: no heap for CW-DEEP (%lu bytes)\n", (unsigned long)sz);
        else {
            float *spec = (float *)(void *)((uint8_t *)mem + sz);
            for (int t = 0; t < T; ++t)
                for (int b = 0; b < 3; ++b) {
                    st = st * 1664525u + 1013904223u;
                    spec[t * 3 + b] = (b == 1 && (t / 9) % 3 != 2 ? 3.0f : 0.0f) + (float)(st >> 8) * (1.0f / 16777216.0f);
                }
            deepcw_net_t *net = deepcw_net_init(mem, T);
            if (net) { deepcw_net_begin(net, spec, T, NULL); nn_bench_one("CW-DEEP", net, true, T); }
            free(mem);
        }
    }
    {   /* RTTY-DEEP: 25 bins, noise with two tones */
        const int T = 1061;
        size_t sz = rttynn_net_size(T);
        void *mem = malloc(sz + (size_t)T * RTTYNN_NBINS * sizeof(rttynn_half_t));
        if (!mem) rtt_printf("nnbench: no heap for RTTY-DEEP (%lu bytes)\n", (unsigned long)sz);
        else {
            rttynn_half_t *ring = (rttynn_half_t *)(void *)((uint8_t *)mem + sz);
            for (int t = 0; t < T; ++t)
                for (int b = 0; b < RTTYNN_NBINS; ++b) {
                    st = st * 1664525u + 1013904223u;
                    float v = (float)(st >> 8) * (1.0f / 16777216.0f);
                    if (b == ((t / 3) % 2 ? 5 : 19)) v += 4.0f;
                    ring[t * RTTYNN_NBINS + b] = (rttynn_half_t)v;
                }
            rttynn_net_t *net = rttynn_net_init(mem, T);
            if (net) { rttynn_net_begin(net, ring, T, 0, T, NULL); nn_bench_one("RTTY-DEEP", net, false, T); }
            free(mem);
        }
    }
}
#endif

static void sonde_stop(void)
{
    rs41_rx_destroy(s_rs41); s_rs41 = NULL;
    imet_rx_destroy(s_imet); s_imet = NULL;
    c50_rx_destroy(s_c50); s_c50 = NULL;
    pocsag_rx_destroy(s_pocsag); s_pocsag = NULL;
    m17_rx_destroy(s_m17); s_m17 = NULL; s_st.decoder_busy = false;
    ism_rx_destroy(s_ism); s_ism = NULL;
    for (int i = 0; i < 2; ++i) { ais_rx_destroy(s_ais[i]); s_ais[i] = NULL; }
    free(s_ais_names); s_ais_names = NULL;
    siq_stop();
}

static bool sonde_start(void)
{
    sonde_stop();
    bool ok;
    if (s_set.sonde_type == SONDE_IMET4) ok = (s_imet = imet_rx_create((float)SONDE_IQ_FS_OUT, on_imet, NULL)) != NULL;
    else if (s_set.sonde_type == SONDE_C50) ok = (s_c50 = c50_rx_create((float)SONDE_IQ_FS_OUT, on_c50, NULL)) != NULL;
    else ok = (s_rs41 = rs41_rx_create((float)SONDE_IQ_FS_OUT, on_rs41, NULL)) != NULL;
    if (!ok || !siq_start(false)) { sonde_stop(); return false; }
    return true;
}

static void on_pocsag(const pocsag_msg_t *m, void *u)
{
    (void)u;
    static const char *const T[] = { "TONE", "NUM", "ALPHA" };
    const char *ty = m->type <= POCSAG_ALPHA ? T[m->type] : "?";
    char b[300];
    snprintf(b, sizeof b, "\n%lu/%u %s", (unsigned long)m->address, (unsigned)m->function, m->text);
    ui_decode_text(b);
    rtt_printf("POCSAG%u %lu/%u %s%s err%u%s: %s\n", (unsigned)m->baud, (unsigned long)m->address, (unsigned)m->function,
               ty, m->inverted ? " inv" : "", (unsigned)m->errors, m->truncated ? " truncated" : "", m->text);
}

/* ---- SSTV: the decoder sends finished lines; we keep the picture (RGB565) for the UI */
static void sstv_on_start(const sstv_image_info_t *in, void *u)
{
    (void)u;
    s_sstv_w = in->width > 0 ? in->width : UI_SSTV_W;
    s_sstv_h = in->height > 0 ? in->height : UI_SSTV_H;
    memset(s_sstv_img, 0, UI_SSTV_W * UI_SSTV_H * sizeof *s_sstv_img);
    ui_sstv_rows(0, UI_SSTV_H);
    char t[32]; snprintf(t, sizeof t, "SSTV %s", in->name);
    ui_sstv_text(0, t);
    ui_sstv_text(5, "");
    rtt_printf("SSTV start: %s %dx%d (sent %d wide), VIS %d, offset %+.0f Hz\n", in->name, in->width, in->height,
               in->native_width, in->vis, (double)in->foff_hz);
}

static void sstv_on_line(int line, int width, const uint8_t *rgb, void *u)
{
    (void)u;
    int row = s_sstv_h > UI_SSTV_H ? line * UI_SSTV_H / s_sstv_h : line;   /* PD 120 etc.: 496 -> 256 rows */
    if (row < 0 || row >= UI_SSTV_H || width <= 0) return;
    uint16_t *d = s_sstv_img + (size_t)row * UI_SSTV_W;
    for (int x = 0; x < UI_SSTV_W; ++x) {
        const uint8_t *p = rgb + 3 * (x * width / UI_SSTV_W);
        d[x] = (uint16_t)(((p[0] & 0xf8) << 8) | ((p[1] & 0xfc) << 3) | (p[2] >> 3));
    }
    ui_sstv_rows(row, row + 1);
}

static void sstv_on_end(bool complete, int lines, void *u)
{
    (void)u;
    char t[32]; snprintf(t, sizeof t, "%s, %d lines", complete ? "complete" : "stopped", lines);
    ui_sstv_text(5, t);
    rtt_printf("SSTV %s after %d lines\n", complete ? "complete" : "aborted", lines);
}

static void sstv_stop(void)
{
    ui_sstv_attach(NULL);
    sstv_rx_destroy(s_sstv); s_sstv = NULL;
    free(s_sstv_img); s_sstv_img = NULL;
}

static bool sstv_start(void)
{
    sstv_stop();
    sstv_rx_cfg_t c; sstv_rx_default_cfg(&c);
    c.sample_rate = RX_FS_OUT;
    static const sstv_rx_cbs_t cbs = { sstv_on_start, sstv_on_line, sstv_on_end };
    s_sstv_img = calloc(UI_SSTV_W * UI_SSTV_H, sizeof *s_sstv_img);
    s_sstv = s_sstv_img ? sstv_rx_create(&c, &cbs, NULL) : NULL;
    if (!s_sstv) { sstv_stop(); return false; }
    ui_sstv_attach(s_sstv_img);
    ui_sstv_text(0, "SSTV waiting");
    ui_sstv_text(1, "USB 14.230 / NFM 145.800");
    rtt_printf("sstv: %lu + %lu bytes of heap (decoder + picture)\n", (unsigned long)sstv_rx_mem_bytes(&c),
               (unsigned long)(UI_SSTV_W * UI_SSTV_H * sizeof *s_sstv_img));
    return true;
}

/* ---- WEFAX: fax lines (320 px) are averaged into picture rows with the chart's own
 * aspect (IOC 576: pi * 576 = 1810 pixels per line, so 5.65 lines per 320-pixel row);
 * past the bottom the picture scrolls up. */
#define WF_LINES_PER_ROW (3.14159265f * 576.0f / (float)UI_SSTV_W)
static float s_wf_acc[UI_SSTV_W];
static int s_wf_n, s_wf_row, s_wf_rows_done;
static uint32_t s_wf_lines;

static void wefax_row_out(void)
{
    if (!s_wf_n) return;
    int row = s_wf_rows_done;
    if (row >= UI_SSTV_H) {                           /* scroll up one row */
        memmove(s_sstv_img, s_sstv_img + UI_SSTV_W, (size_t)(UI_SSTV_H - 1) * UI_SSTV_W * sizeof *s_sstv_img);
        row = UI_SSTV_H - 1;
    }
    uint16_t *d = s_sstv_img + (size_t)row * UI_SSTV_W;
    for (int x = 0; x < UI_SSTV_W; ++x) {
        unsigned g = (unsigned)(s_wf_acc[x] / (float)s_wf_n + 0.5f);
        if (g > 255) g = 255;
        d[x] = (uint16_t)(((g & 0xf8) << 8) | ((g & 0xfc) << 3) | (g >> 3));
        s_wf_acc[x] = 0;
    }
    s_wf_n = 0;
    if (s_wf_rows_done++ >= UI_SSTV_H) ui_sstv_rows(0, UI_SSTV_H);
    else ui_sstv_rows(row, row + 1);
}

static void wefax_clear(void)
{
    memset(s_sstv_img, 0xff, UI_SSTV_W * UI_SSTV_H * sizeof *s_sstv_img);   /* white */
    memset(s_wf_acc, 0, sizeof s_wf_acc);
    s_wf_n = 0; s_wf_row = 0; s_wf_rows_done = 0; s_wf_lines = 0;
    ui_sstv_rows(0, UI_SSTV_H);
}

static void wefax_on_start(int ioc, void *u)
{
    (void)u;
    wefax_clear();
    ui_sstv_text(0, ioc ? "WEFAX chart (start tone)" : "WEFAX chart (phasing)");
    ui_sstv_text(1, ioc ? "start tone, then phasing" : "phasing");
    ui_sstv_text(2, ioc == 288 ? "IOC 288: drawn as 576" : "");
    ui_sstv_text(5, "");
    rtt_printf("WEFAX: new chart (%s)\n", ioc ? (ioc == 576 ? "start tone, IOC 576" : "start tone, IOC 288") : "phasing");
}

static void wefax_on_line(const uint8_t *px, int width, void *u)
{
    (void)u;
    if (width != UI_SSTV_W) return;
    int row = (int)((float)s_wf_lines / WF_LINES_PER_ROW);
    if (row != s_wf_row) { wefax_row_out(); s_wf_row = row; }
    for (int x = 0; x < UI_SSTV_W; ++x) s_wf_acc[x] += px[x];
    s_wf_n++;
    s_wf_lines++;
    if (s_wf_lines % 20u == 0) {
        wefax_rx_status_t st; wefax_rx_get_status(s_wefax, &st);
        char t[32]; snprintf(t, sizeof t, "%s, line %lu", wefax_state_name(st.state), (unsigned long)s_wf_lines);
        ui_sstv_text(1, t);
    }
}

static void wefax_on_end(void *u)
{
    (void)u;
    wefax_row_out();
    char t[32]; snprintf(t, sizeof t, "complete, %lu lines", (unsigned long)s_wf_lines);
    ui_sstv_text(1, "done: waiting for the next");
    ui_sstv_text(5, t);
    rtt_printf("WEFAX: stop tone after %lu lines\n", (unsigned long)s_wf_lines);
}

static void wefax_stop(void)
{
    if (!s_wefax) return;
    ui_sstv_attach(NULL);
    free(s_wefax); s_wefax = NULL;
    free(s_sstv_img); s_sstv_img = NULL;
}

static bool wefax_start(void)
{
    wefax_stop();
    s_wefax = malloc(sizeof *s_wefax);
    s_sstv_img = s_wefax ? malloc(UI_SSTV_W * UI_SSTV_H * sizeof *s_sstv_img) : NULL;
    if (!s_sstv_img) { free(s_wefax); s_wefax = NULL; return false; }
    wefax_rx_cfg_t c; wefax_rx_default_cfg(&c);
    c.sample_rate = RX_FS_OUT; c.width = UI_SSTV_W;
    static const wefax_rx_cbs_t cbs = { wefax_on_start, wefax_on_line, wefax_on_end };
    wefax_rx_init(s_wefax, &c, &cbs, NULL);
    wefax_clear();
    ui_sstv_attach(s_sstv_img);
    ui_sstv_text(0, "WEFAX 120 lpm, IOC 576");
    ui_sstv_text(1, "free-running");
    ui_sstv_text(3, "USB, dial 1.9 kHz below");
    ui_sstv_text(4, "BAND page 5: VMC, VMW");
    rtt_printf("wefax: %lu + %lu bytes of heap (decoder + picture)\n", (unsigned long)sizeof *s_wefax,
               (unsigned long)(UI_SSTV_W * UI_SSTV_H * sizeof *s_sstv_img));
    return true;
}

/* ---- APRS: one line per packet: call, range/bearing from `qth`, text */
static void on_aprs(const aprs_packet_t *p, void *u)
{
    (void)u;
    char where[24] = "", line[96];
    double hl, ho;
    if (p->have_pos && s_set.qth[0] && geo_locator_to_latlon(s_set.qth, &hl, &ho)) {
        geo_look_t g = geo_look(hl, ho, 0.0, p->lat, p->lon, 0.0);
        snprintf(where, sizeof where, " %.0fkm %03.0f", g.dist_km, g.bearing_deg);
    } else if (p->have_pos) snprintf(where, sizeof where, " %.3f %.3f", p->lat, p->lon);
    const char *text = p->type == APRS_T_MESSAGE ? p->comment : p->mice_msg && !p->comment[0] ? p->mice_msg : p->comment;
    if (p->type == APRS_T_OBJECT || p->type == APRS_T_ITEM)
        snprintf(line, sizeof line, "%s:%s%s %s", p->src, p->name, where, text);
    else if (p->type == APRS_T_MESSAGE)
        snprintf(line, sizeof line, "%s>%s %s", p->src, p->name, text);
    else snprintf(line, sizeof line, "%s%s %s", p->src, where, text);
    ui_decode_line(line);
    rtt_printf("APRS %s%s\n", p->monitor, p->fixed_bits ? " (repaired)" : "");
    if (p->have_pos)
        rtt_printf("  pos %.5f %.5f%s alt %.0f m, %.0f km/h %.0f deg\n", p->lat, p->lon, where,
                   isnan(p->alt_m) ? 0.0 : (double)p->alt_m, isnan(p->speed_kmh) ? 0.0 : (double)p->speed_kmh,
                   isnan(p->course_deg) ? 0.0 : (double)p->course_deg);
}

static void aprs_stop(void) { aprs_rx_destroy(s_aprs); s_aprs = NULL; }

static bool aprs_start(void)
{
    aprs_stop();
    aprs_rx_cfg_t c; aprs_rx_default_cfg(&c);
    c.sample_rate = RX_FS_OUT;
    s_aprs = aprs_rx_create(&c, on_aprs, NULL);
    if (s_aprs) rtt_printf("aprs: %lu bytes of heap; NFM 145.175 MHz (AU)\n", (unsigned long)aprs_rx_mem_bytes(&c));
    return s_aprs != NULL;
}

/* ---- AIS: ship names arrive in static reports (5, 19, 24), positions in others;
 * a small table puts names on position lines */

static const char *ais_name(uint32_t mmsi, const char *nm)
{
    if (!s_ais_names) return "";
    for (int i = 0; i < AIS_NAMES; ++i)
        if (s_ais_names[i].mmsi == mmsi) {
            if (nm && nm[0]) snprintf(s_ais_names[i].name, sizeof s_ais_names[i].name, "%s", nm);
            return s_ais_names[i].name;
        }
    if (!nm || !nm[0]) return "";
    ais_name_t *e = &s_ais_names[s_ais_next++ % AIS_NAMES];
    e->mmsi = mmsi; snprintf(e->name, sizeof e->name, "%s", nm);
    return e->name;
}

static void on_ais(const ais_msg_t *m, void *u)
{
    (void)u;
    for (int i = 0; i < m->n_nmea; ++i) rtt_printf("%s\n", m->nmea[i]);
    const char *nm = ais_name(m->mmsi, m->name);
    char line[96], where[24] = "";
    if (m->have_pos) {
        double hl, ho;
        if (s_set.qth[0] && geo_locator_to_latlon(s_set.qth, &hl, &ho)) {
            geo_look_t g = geo_look(hl, ho, 0.0, m->lat, m->lon, 0.0);
            snprintf(where, sizeof where, " %.1fkm %03.0f", g.dist_km, g.bearing_deg);
        } else snprintf(where, sizeof where, " %.4f %.4f", m->lat, m->lon);
        char mv[24] = "";
        if (m->sog_kn >= 0.0f) snprintf(mv, sizeof mv, " %.1fkn", (double)m->sog_kn);
        if (m->sog_kn >= 0.1f && m->cog >= 0.0f) snprintf(mv + strlen(mv), sizeof mv - strlen(mv), " %03.0f", (double)m->cog);
        snprintf(line, sizeof line, "%c %09lu %s%s%s", m->channel, (unsigned long)m->mmsi, nm[0] ? nm : (m->type == 4 ? "BASE" : "?"), where, mv);
    } else if (m->name[0] || m->callsign[0] || m->destination[0])
        snprintf(line, sizeof line, "%c %09lu %s %s%s%s", m->channel, (unsigned long)m->mmsi, nm, m->callsign,
                 m->destination[0] ? " > " : "", m->destination);
    else snprintf(line, sizeof line, "%c %09lu type %u", m->channel, (unsigned long)m->mmsi, (unsigned)m->type);
    ui_decode_line(line);
}

static bool ais_start(void)
{
    sonde_stop();
    s_ais_names = calloc(AIS_NAMES, sizeof *s_ais_names);
    s_ais[0] = ais_rx_create((float)SONDE_IQ_FS_OUT, 'A', on_ais, NULL);
    s_ais[1] = ais_rx_create((float)SONDE_IQ_FS_OUT, 'B', on_ais, NULL);
    if (!s_ais_names || !s_ais[0] || !s_ais[1] || !siq_start(true)) { sonde_stop(); return false; }
    rtt_printf("ais: 2 x %lu bytes of heap; dial 162.000 MHz, channels A 161.975 / B 162.025\n",
               (unsigned long)ais_rx_state_size());
    return true;
}

/* ---- Meshtastic (LoRa LongFast, default channel key) */
static void on_mesh(const mesh_pkt_t *p, void *u)
{
    (void)u;
    rtt_printf("MESH %s (SF%d BW%d snr %.1f dB cfo %+.0f Hz)\n", p->summary, p->sf, p->bw_hz / 1000,
               (double)p->snr_db, (double)p->cfo_hz);
    if (p->undecodable) return;                       /* likely a CRC collision near the noise floor */
    char line[96], where[24] = "";
    double hl, ho;
    if (p->has_pos && s_set.qth[0] && geo_locator_to_latlon(s_set.qth, &hl, &ho)) {
        geo_look_t g = geo_look(hl, ho, 0.0, p->lat, p->lon, 0.0);
        snprintf(where, sizeof where, " %.1fkm %03.0f", g.dist_km, g.bearing_deg);
    }
    if (p->decrypted && p->text[0]) {                 /* text: wrapped over the decode lines */
        char t[MESH_TEXT_MAX + 16];
        snprintf(t, sizeof t, "\n!%08lx: %s", (unsigned long)p->from, p->text);
        ui_decode_text(t);
        return;
    }
    if (p->decrypted && p->has_user) snprintf(line, sizeof line, "!%08lx %s (%s)", (unsigned long)p->from, p->long_name, p->short_name);
    else if (p->decrypted && p->has_pos)  snprintf(line, sizeof line, "!%08lx pos %.4f %.4f%s", (unsigned long)p->from, p->lat, p->lon, where);
    else snprintf(line, sizeof line, "%.60s", p->summary);
    ui_decode_line(line);
}

static void mesh_stop(void)
{
    if (s_wiq_ring) {
        NVIC_DisableIRQ(DMA2_Stream5_IRQn);
        wide_iq_enable(&s_wiq, 0);
        wide_iq_attach(&s_wiq, NULL, 0);
        NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    }
    mesh_rx_destroy(s_mesh); s_mesh = NULL;
    free(s_wiq_ring); s_wiq_ring = NULL;
}

static bool mesh_start(void)
{
    mesh_stop();
    mesh_rx_cfg_t c; mesh_rx_default_cfg(&c);
    c.phy.chan_hz = 0.0f;                             /* the tap shifts the channel centre to 0 Hz */
    s_wiq_ring = malloc(WIQ_RING * sizeof *s_wiq_ring);
    s_mesh = s_wiq_ring ? mesh_rx_create(&c, on_mesh, NULL) : NULL;
    if (!s_mesh) { mesh_stop(); return false; }
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);
    wide_iq_attach(&s_wiq, s_wiq_ring, WIQ_RING);
    wide_iq_flush(&s_wiq);
    wide_iq_enable(&s_wiq, 1);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    siq_set_shifts();
    rtt_printf("mesh: %lu + %lu bytes of heap; LongFast 919.875 MHz (AU_915), default key\n",
               (unsigned long)mesh_rx_mem_bytes(s_mesh), (unsigned long)(WIQ_RING * sizeof *s_wiq_ring));
    return true;
}

/* M17 (phase 1): callsigns, META text and packets on the decode lines */
static void on_m17(const m17_event_t *e, void *u)
{
    (void)u;
    static const char *const DT[4] = { "", "data", "voice", "voice+data" };
    char b[M17_PACKET_MAX + 80], via[40] = "";
    if (e->ext1[0]) snprintf(via, sizeof via, " (%s%s%s)", e->ext1, e->ext2[0] ? " via " : "", e->ext2);
    switch (e->kind) {
    case M17_EV_STREAM:
        snprintf(b, sizeof b, "\nM17 %s > %s %s%s%s%s", e->src, e->dst, DT[e->data_type & 3],
                 e->encryption ? " encrypted" : "", e->late ? " (joined)" : "", via);
        if (e->can) snprintf(b + strlen(b), sizeof b - strlen(b), " CAN %u", (unsigned)e->can);
        break;
    case M17_EV_TEXT:
        snprintf(b, sizeof b, "\nM17 %s: %s", e->src, e->text);
        break;
    case M17_EV_STREAM_END:
        snprintf(b, sizeof b, "\nM17 %s end, %.1f s", e->src, e->frames * 0.04);
        break;
    default:
        if (e->proto == 5) snprintf(b, sizeof b, "\nM17 %s > %s%s: %s", e->src, e->dst, via, e->text);
        else snprintf(b, sizeof b, "\nM17 %s > %s%s: packet type %lu, %u bytes", e->src, e->dst, via,
                      (unsigned long)e->proto, (unsigned)e->len);
        break;
    }
    ui_decode_text(b);
    rtt_printf("M17%s, offset %+.0f Hz, FEC-corrected bits %.1f %%\n", b, (double)e->freq_offset_hz, (double)(e->ber * 100));
}

static bool m17_start(void)
{
    sonde_stop();
    s_m17 = m17_rx_create((float)SONDE_IQ_FS_OUT, on_m17, NULL);
    if (!s_m17 || !siq_start(false)) { sonde_stop(); return false; }
    rtt_printf("m17: %lu bytes of heap; NFM channel, link setup + packets (no voice yet)\n", (unsigned long)m17_rx_state_size());
    return true;
}

/* ISM 433.92 MHz (OOK, from DL8LDN): decoded sensors and remotes, and a one-line analysis of
 * other pulse trains. +-10 kHz from the 32 kHz I/Q; wider from the 160 kHz I/Q (the ring and
 * the tap are MESH's: start_decoder's mesh_stop() frees them). */
static void on_ism(const char *line, void *u)
{
    (void)u;
    int64_t t = utc_now_ms() % 86400000;
    if (t < 0) t += 86400000;
    char b[80], key[48];
    snprintf(b, sizeof b, "%02d%02d %s", (int)(t / 3600000), (int)(t / 60000 % 60), line);
    if (ism_line_key(line, key, sizeof key)) ui_decode_line_replace(key, b);   /* one line per sensor or remote key */
    else ui_decode_line(b);
    rtt_printf("ISM %s\n", line);
}

static bool ism_start(void)
{
    sonde_stop();
    mesh_stop();
    s_ism = ism_rx_create((float)SONDE_IQ_FS_OUT, on_ism, NULL);
    if (!s_ism) return false;
    if (s_set.ism_bw == 0) {
        if (!siq_start(false)) { sonde_stop(); return false; }
    } else {
        s_wiq_ring = malloc(WIQ_RING * sizeof *s_wiq_ring);
        if (!s_wiq_ring) { sonde_stop(); return false; }
        ism_rx_set_bandwidth(s_ism, s_set.ism_bw == 1 ? 20000.0f : 40000.0f);
        NVIC_DisableIRQ(DMA2_Stream5_IRQn);
        wide_iq_attach(&s_wiq, s_wiq_ring, WIQ_RING);
        wide_iq_flush(&s_wiq);
        wide_iq_enable(&s_wiq, 1);
        NVIC_EnableIRQ(DMA2_Stream5_IRQn);
        siq_set_shifts();
    }
    rtt_printf("ism: OOK on the dial, channel +-%d kHz\n", 10 << s_set.ism_bw);
    return true;
}

static bool pocsag_start(void)
{
    sonde_stop();
    s_pocsag = pocsag_rx_create((float)SONDE_IQ_FS_OUT, on_pocsag, NULL);
    if (!s_pocsag || !siq_start(false)) { sonde_stop(); return false; }
    return true;
}

/* RDS clock time (group 4A): an FM station sends UTC at the start of each minute (bench 2026-12-23,
 * Melbourne: Triple M does, triple j, Nova and ABC Classic do not).
 * - Clock not set (no RTC time, no make settime, no Set clock): set it, date and time, to about
 *   0.1 s without a PC, close enough for FT8 to take over.
 * - Clock set but dated before 2024: Set clock sets only the time of day (make settime did too
 *   until it sent the day), so the RTC's date may never have been set (bench: 2001-01-11). Take the date from RDS and keep our
 *   time of day, which FT8 or the PC made more accurate than a broadcaster's.
 * - Otherwise leave it (some stations' clocks are off by seconds or minutes); a difference over
 *   2 s is logged once per station.
 * Polled every main-loop pass, so the age of a new 4A group is the group itself (88 ms) plus the
 * audio path. (From GALENA SDR by Selenium2106.) */
#define RDS_CT_LATENCY_MS 100
static void rds_clock_poll(void)
{
    static uint32_t seen; static uint16_t warned_pi;
    if (s_set.mode != DM_WFM) return;
    const rds_t *r = rx_rds(&s_rx);
    if (!r->ct_valid) { seen = r->ct_seq; return; }
    if (r->ct_seq == seen) return;
    seen = r->ct_seq;
    if (r->ct_mjd < 60310 || r->ct_mjd > 80000) return;           /* before 2024 or far ahead: a bad clock */
    const int64_t t = rds_ct_utc_ms(r->ct_mjd, r->ct_h, r->ct_m) + RDS_CT_LATENCY_MS;
    const int64_t now = utc_now_ms(), d = now - t, DAY = 86400000;
    if (!s_clock_set) {
        utc_set_ms(t); s_clock_set = true;
        const bool rtc = rtc_write_ms(t);
        rtt_printf("clock set from RDS clock time (PI %04X)%s\n", (unsigned)r->pi, rtc ? ", RTC updated" : "");
        ui_decode_line("Clock set from the FM station's RDS time");
    } else if (now < 1704067200000LL) {                             /* before 2024-01-01: no date was ever set */
        int64_t t2 = t - t % DAY + now % DAY;                       /* RDS date, our time of day */
        if (t2 - t > DAY / 2) t2 -= DAY;
        if (t - t2 > DAY / 2) t2 += DAY;                            /* across midnight: the nearer day */
        utc_set_ms(t2);
        const bool rtc = rtc_write_ms(t2);
        rtt_printf("date set from RDS clock time (PI %04X), time of day kept%s\n", (unsigned)r->pi, rtc ? ", RTC updated" : "");
        ui_decode_line("Date set from the FM station's RDS time");
    } else if ((d > 2000 || d < -2000) && r->pi != warned_pi) {
        warned_pi = (uint16_t)r->pi;
        rtt_printf("RDS clock time (PI %04X): our clock is %+ld s from it; left as it is\n", (unsigned)r->pi,
                   (long)(d / 1000));                               /* newlib-nano printf: no %lld */
    }
}

/* FT8/FT4/WSPR decode only within about 2 s (FT4: 1 s) of the right time */
static void clock_warning(int dec)
{
    if (s_clock_set || !(dec == DEC_FT8 || dec == DEC_FT4 || dec == DEC_WSPR)) return;
    ui_decode_line("Clock not set: no decodes until it is right");
    ui_decode_line("Set it: make settime (USB) or HARD > Set Clock");
    rtt_printf("decoder: the clock is not set; FT8/FT4/WSPR need UTC to within ~1-2 s (make settime)\n");
}

static void start_decoder(int dec)
{
    ui_geo_clear();                                  /* a balloon's QR code belongs to its decoder */
    ftx_rx_stop();
    wspr_rx_stop();
    sonde_stop();
    horus_stop();
    sstv_stop();
    wefax_stop();
    aprs_stop();
    mesh_stop();
    deepcw_stop();
    rttynn_stop();
    free(s_rtty); s_rtty = NULL;
    ui_spot_store(dec == DEC_FT8 || dec == DEC_FT4 || dec == DEC_WSPR);   /* the map's spots: heap, only while they decode */
    s_st.decoder_busy = false;
    s_st.dec_info[0] = 0;
    {   /* FT8/FT4 time budget: the decoder ring holds 2.05 s of audio (agent measurement:
         * crowded FT8 slot ~1.1-2.0 s on the M7 without a budget) */
        ftx_rx_opts_t o; ftx_rx_default_opts(&o);
        o.clock_ms = board_millis;
        o.budget_ms = dec == DEC_FT4 ? 900u : 1500u;
        ftx_rx_set_opts(&o);
        ftx_rx_set_mycall(s_set.mycall);
    }
    ui_clear_decodes();
    clock_warning(dec);
#if COOEE_NN
    if (dec == DEC_CW && s_set.cw_deep) {
        if (!deepcw_start()) rtt_printf("decoder: CW-DEEP start failed\n");
    } else
#endif
    if (dec == DEC_CW) {
        cw_rx_cfg_t c; cw_rx_default_cfg(&c);
        c.sample_rate = RX_FS_OUT;
        int m = s_set.mode;
        c.pitch_hz = (m == DM_CW || m == DM_USB || m == DM_LSB) ? 0.5f * (s_set.bw_lo[m] + s_set.bw_hi[m]) : 700.0f;
        if (m != DM_CW) c.auto_pitch = true;            /* SSB passband: find the tone */
        cw_rx_init(&s_cw, &c, on_text, NULL);
    } else if (dec == DEC_WSPR) {
        /* WSPR: dial 1.5 kHz below the band's WSPR window (e.g. 14.0956 USB), audio 1400-1600 Hz */
        if (!wspr_rx_start(RX_FS_OUT, 1500.0f)) rtt_printf("decoder: WSPR start failed\n");
    } else if (dec == DEC_RTTY) {
        /* the last entry of each is Auto (0: found from the signal) */
        static const float BAUD[] = { 45.45f, 50.0f, 75.0f, 0 }, SHIFT[] = { 85, 170, 425, 450, 850, 0 };
        rtty_auto_cfg_t c; rtty_auto_default_cfg(&c);
        c.sample_rate = RX_FS_OUT;
        c.baud = BAUD[s_set.rtty_baud_i]; c.shift_hz = SHIFT[s_set.rtty_shift_i];
        /* the tone search covers the passband (SSB modes) */
        int m = s_set.mode;
        if (m == DM_USB || m == DM_LSB) {
            float lo = (float)s_set.bw_lo[m], hi = (float)s_set.bw_hi[m];
            c.fmin_hz = lo < 100 ? 100 : lo; c.fmax_hz = hi > 3900 ? 3900 : hi;
        }
        /* fixed tones (2210 centre) are for LSB reception; USB inverts mark/space */
        bool usb = m == DM_USB;
        c.reverse = s_set.rtty_rev == 2 ? -1 : (int)(usb ^ (s_set.rtty_rev != 0));
        c.reverse_guess = usb;
        s_rtty = malloc(sizeof *s_rtty);            /* before RTTY-DEEP's block */
        if (s_rtty) rtty_auto_init(s_rtty, &c, on_text, NULL);
        else rtt_printf("decoder: RTTY start failed (heap)\n");
        s_rtty_gen = ~0u;
#if COOEE_NN
        s_rttynn_failed = false;
        if (s_set.rtty_deep && c.baud > 0 && c.shift_hz > 0 && (s_set.rtty_baud_i != 0 || s_set.rtty_shift_i != 1))
            rtt_printf("RTTY-DEEP: 45.45 Bd / 170 Hz only: classic RTTY instead\n");
#endif
    } else if (dec == DEC_NAVTEX) {
        navtex_rx_cfg_t c; navtex_rx_default_cfg(&c);       /* USB, dial 1 kHz below: tones 915 / 1085 Hz */
        c.sample_rate = RX_FS_OUT;
        navtex_rx_init(&s_navtex, &c, on_text, NULL);
    }
    if (dec == DEC_FT8 || dec == DEC_FT4) {
        const ftx_rx_proto_t p = dec == DEC_FT8 ? FTX_RX_FT8 : FTX_RX_FT4;
        bool ok = ftx_rx_start(p, RX_FS_OUT, 200.0f, 3000.0f);
        if (!ok && s_hn) { hn_give_up("FT8/FT4 needs the heap"); ok = ftx_rx_start(p, RX_FS_OUT, 200.0f, 3000.0f); }
        if (!ok) rtt_printf("decoder: start failed (heap)\n");
    }
    if (dec == DEC_HORUS && !horus_start()) rtt_printf("decoder: HORUS start failed (heap)\n");
    if (dec == DEC_SONDE && !sonde_start()) rtt_printf("decoder: SONDE start failed (heap)\n");
    if (dec == DEC_MESH && !mesh_start()) rtt_printf("decoder: MESH start failed (heap)\n");
    if (dec == DEC_AIS && !ais_start()) rtt_printf("decoder: AIS start failed (heap)\n");
    if (dec == DEC_APRS && !aprs_start()) rtt_printf("decoder: APRS start failed (heap)\n");
    if (dec == DEC_SSTV && !sstv_start()) rtt_printf("decoder: SSTV start failed (heap)\n");
    if (dec == DEC_POCSAG && !pocsag_start()) rtt_printf("decoder: POCSAG start failed (heap)\n");
    if (dec == DEC_WEFAX && !wefax_start()) rtt_printf("decoder: WEFAX start failed (heap)\n");
    if (dec == DEC_M17 && !m17_start()) rtt_printf("decoder: M17 start failed (heap)\n");
    if (dec == DEC_ISM && !ism_start()) rtt_printf("decoder: ISM start failed (heap)\n");
    rtt_printf("decoder: %s\n", dec == DEC_OFF ? "off" : dec == DEC_FT8 ? "FT8" : dec == DEC_FT4 ? "FT4" :
               dec == DEC_CW ? (s_set.cw_deep ? "CW-DEEP (DeepCW neural model; text a word at a time, ~2 s behind)" : "CW") : dec == DEC_RTTY ? (NN_ON(s_rttynn) ? "RTTY-DEEP (neural model; text a few characters at a time, 2-6 s behind)" : "RTTY") : dec == DEC_SONDE ? (s_set.sonde_type == SONDE_IMET4 ? "SONDE iMet-4 (AFSK 1200, 400-406 MHz, NFM to listen)" :
                                                    s_set.sonde_type == SONDE_C50 ? "SONDE SRS-C50 (AFSK 2400, NFM to listen)" :
                                                    "SONDE RS41 (400-406 MHz, NFM to listen)") :
               dec == DEC_HORUS ? "HORUS" : dec == DEC_POCSAG ? "POCSAG (512/1200/2400 Bd, NFM to listen)" :
               dec == DEC_APRS ? "APRS (AFSK 1200, NFM)" : dec == DEC_AIS ? "AIS (both channels)" :
               dec == DEC_MESH ? "MESH (Meshtastic LongFast, receive only)" : dec == DEC_SSTV ? "SSTV (USB on HF, NFM for the ISS; tap the picture for full size)" :
               dec == DEC_WSPR ? "WSPR (2-minute slots, even minutes)" :
               dec == DEC_NAVTEX ? "NAVTEX (SITOR-B, USB with the dial 1 kHz below; BAND page 4)" :
               dec == DEC_WEFAX ? "WEFAX (120 lpm, IOC 576, USB with the dial 1.9 kHz below; BAND page 5)" :
               dec == DEC_M17 ? "M17 (4FSK 4800 Bd on the dial; callsigns, text, packets; no voice yet)" :
               dec == DEC_ISM ? "ISM (OOK 433.92 MHz: Nexus, Prologue, Acurite 609, Oregon v2.1, WH2, EV1527, other pulse trains analysed; AM to listen)" : "(not available yet)");
}

#define CH(f) (!s_hw_valid || memcmp(&s_set.f, &s_hw.f, sizeof s_set.f) != 0)
/* Picking a decoder (not at boot) moves to where it listens: app/band_plan.c */
static void decoder_preset(int dec)
{
    uint32_t hz; uint8_t mode = s_set.mode;
    bool moved = band_plan_preset(dec, s_set.freq_hz, &hz, &mode);
    const band_t *b = band_of(hz);
    if (moved || mode != s_set.mode)
        rtt_printf("decoder preset: %lu Hz %s%s%s\n", (unsigned long)hz, ui_mode_name(mode),
                   b ? ", " : "", b ? b->name : "");
    s_set.freq_hz = hz; s_set.mode = mode;
}

static void apply_settings(void)
{
    settings_sanitize(&s_set);
    if (CH(rf_gain)) {                    /* AGC starts from the manual gain it replaces */
        s_backoff_db = 0;
        if (rf_agc_on()) rf_agc_init(&s_rfagc, s_hw_valid && s_hw.rf_gain < RF_GAIN_AGC ? s_hw.rf_gain : 40);
    }
    if (s_hw_valid && CH(decoder)) decoder_preset(s_set.decoder);
    if (s_hw_valid && CH(decoder)) s_set.scope_flip = 0;   /* a new decoder starts on its own scope */
    bool tune_needed = CH(decoder) || CH(scope_flip) || CH(freq_hz) || CH(rf_gain) || CH(lna_gr) || CH(mix_gr) || CH(fcorr_hz) || CH(zoom) || CH(mode) || CH(bw_lo) || CH(bw_hi);
    if (CH(mode) || CH(bw_lo) || CH(bw_hi) || CH(sam_sb)) {
        set_demod(s_set.mode, s_set.bw_lo[s_set.mode], s_set.bw_hi[s_set.mode]);
        if (s_hw_valid && (CH(mode) || CH(sam_sb)))
            rtt_printf("mode %s\n", s_set.mode == DM_SAM ? ui_sam_name(s_set.sam_sb) : ui_mode_name(s_set.mode));
    }
    if (tune_needed) retune();
    if (CH(att_db)) fe_set_attenuator_db(s_set.att_db);
    if (CH(preamp)) fe_preamp(s_set.preamp);
    fe_set_antenna(s_set.ant_hiz, s_set.freq_hz);      /* HF board relay: pulses on change only (stock 0x0800e746) */
    if (CH(volume)) codec_set_volume(s_set.volume);
    if (CH(out)) codec_set_output((codec_out_t)s_set.out);
    if (CH(fft_ave)) s_spec.avg_k = 1.0f / (1.0f + s_set.fft_ave);
    if (CH(fft_scale)) { s_spec.range_db = s_set.fft_scale; s_spec.ref_db = SPEC_BOTTOM_DBM + s_set.fft_scale; }
    if (CH(fft_color)) s_spec.pal_id = s_set.fft_color;
    if (CH(invert) && !s_flash_until) ili9488_invert(s_set.invert);   /* a long press on VISUAL; a flash ends in it */
    if (CH(wtf_gain)) s_spec.wf_gain_db = (s_set.wtf_gain - 50) * 0.4f;
    if (CH(mycall)) ftx_rx_set_mycall(s_set.mycall);
    if (CH(decoder) || (s_set.decoder == DEC_SONDE && CH(sonde_type)) || (s_set.decoder == DEC_ISM && CH(ism_bw)) || (s_set.decoder == DEC_CW && CH(cw_deep)) || (s_set.decoder == DEC_RTTY && CH(rtty_deep)) || ((s_set.decoder == DEC_CW || s_set.decoder == DEC_RTTY) &&
                        (CH(mode) || CH(bw_lo) || CH(bw_hi) || CH(rtty_baud_i) || CH(rtty_shift_i) || CH(rtty_rev))))
        start_decoder(s_set.decoder);
    if (CH(wfm_stereo)) rx_locked(rx_set_stereo, s_set.wfm_stereo);
    if (CH(notch_on) || CH(notch_hz)) {
        NVIC_DisableIRQ(DMA2_Stream5_IRQn);
        rx_set_notch(&s_rx, s_set.notch_on, (float)s_set.notch_hz, 80.0f);
        NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    }
    if (CH(nr_on) || CH(nr_thresh) || CH(nr_type) || CH(anf_mode) || CH(man_gain) || CH(agc_mode) || CH(agc_lim) || CH(agc_gain) || CH(eq_type) || CH(sql_on) ||
        CH(sql_thresh) || CH(asql_on) || CH(nb_on) || CH(nb_thresh) || CH(nb_config) || CH(mode) || CH(bw_lo) || CH(bw_hi) ||
        CH(rf_gain) || CH(lna_gr) || CH(mix_gr) || CH(preamp))
        apply_audio();
    else if (CH(freq_hz) && (lna_on(&s_set, s_set.freq_hz) != lna_on(&s_hw, s_hw.freq_hz) ||
             (lna_on(&s_set, s_set.freq_hz) && lna_gr_db(s_set.freq_hz) != lna_gr_db(s_hw.freq_hz))))
        apply_audio();                                /* squelch threshold follows the S-meter band */
    if (s_hw_valid && CH(usb_audio)) rtt_printf("USB audio %s: takes effect at the next power-on\n", s_set.usb_audio ? "on" : "off");
    if (CH(enc1_rev) || CH(enc2_rev)) { g_enc_tune.reverse = s_set.enc1_rev; g_enc_vol.reverse = s_set.enc2_rev; }
    if (s_hw_valid && memcmp(&s_set, &s_hw, sizeof s_set) != 0) s_changed_at = board_millis() | 1u;
    s_hw = s_set;
    s_hw_valid = true;
    static const int TSM[DM_COUNT] = { 5, 1, 2, 4, 4, 3, 5 };   /* TS-480 mode digits */
    usb_cat_publish(s_set.freq_hz, TSM[s_set.mode], 0, s_set.volume * 4);
}

static bool fram_rd(uint16_t a, void *d, uint32_t n) { return fram_read(a, d, n); }
static bool fram_wr(uint16_t a, const void *s, uint32_t n) { return fram_write(a, s, n); }

static void save_settings(const char *why)
{
    if (!s_save_ok) { rtt_printf("settings: not saved (FRAM area not ours or no FRAM)\n"); return; }
    bool ok = settings_save(&s_set, fram_wr, fram_rd);
    if (ok) { s_saved = s_set; s_st.saved_flash_ms = board_millis() + 1500u; }
    rtt_printf("settings: %s (%s)\n", ok ? "saved" : "SAVE FAILED", why);
}

/* FT8/FT4 time sync is locked and has nothing left to slew: the UTC clock is right
 * to a few tens of ms. Put it in the RTC (at most every 10 min, and only when the
 * RTC is more than 50 ms off), so that the next boot starts on time and the RTC's
 * drift does not build up between `make settime`s. */
static void rtc_from_timesync(void)
{
    const uint32_t now = board_millis();
    if (!rtc_ok() || utc_slew_pending() != 0) return;
    if (s_rtc_synced_at && now - s_rtc_synced_at < 10u * 60u * 1000u) return;
    s_rtc_synced_at = now ? now : 1u;
    const int64_t DAY = 86400000;
    int64_t r, u = utc_now_ms();
    long off = 0;
    const bool have = rtc_read_ms(&r);
    if (have) {                                /* time of day only: the date may be a stand-in */
        int64_t dd = ((u - r) % DAY + DAY) % DAY;
        off = (long)(dd > DAY / 2 ? dd - DAY : dd);
        if (off >= -50 && off <= 50) return;
    }
    if (rtc_write_ms(utc_now_ms())) {
        s_clock_set = true;
        if (have) rtt_printf("RTC corrected by %+ld ms from the FT8 time sync\n", off);
        else rtt_printf("RTC set from the FT8 time sync\n");
    }
}

static void on_decode(const ftx_decode_t *d, void *u)
{
    (void)u;
    int64_t t = d->slot_start_ms / 1000;
    int hh = (int)((t / 3600) % 24), mm = (int)((t / 60) % 60), ss = (int)(t % 60);
    char line[80];
    snprintf(line, sizeof line, "%02d%02d%02d %+3d %+4.1f %4.0f ~ %s", hh, mm, ss, (int)lroundf(d->snr_db), d->dt_s, d->freq_hz, d->text);
    rtt_printf("%s\n", line);
    ui_decode_line(line);
    ui_ft8_spot(d->text, d->snr_db, d->slot_start_ms);
    ts_add_dt(d->dt_s);
}

static void do_action(ui_action_t a)
{
    switch (a.kind) {
    case UIA_SAVE_MEM: {
        mem_cell_t *c = settings_mem(&s_set, (unsigned)a.arg);
        c->used = 1; c->freq_hz = s_set.freq_hz; c->mode = s_set.mode;
        c->bw_lo = s_set.bw_lo[s_set.mode]; c->bw_hi = s_set.bw_hi[s_set.mode];
        rtt_printf("memory M%ld = %lu Hz %s\n", (long)a.arg + 1, (unsigned long)c->freq_hz, ui_mode_name(c->mode));
        break; }
    case UIA_RECALL_MEM: {
        const mem_cell_t *c = settings_mem(&s_set, (unsigned)a.arg);
        s_set.freq_hz = c->freq_hz; s_set.mode = c->mode;
        if (c->mode == DM_AM) settings_am_recall(&s_set, c->bw_lo, c->bw_hi);   /* AM BC or AM by width */
        else { s_set.bw_lo[c->mode] = c->bw_lo; s_set.bw_hi[c->mode] = c->bw_hi; }
        uint32_t hz; uint8_t mode = s_set.mode;
        if (s_set.decoder != DEC_OFF && band_plan_snap(s_set.decoder, c->freq_hz, &hz, &mode)) {
            s_set.freq_hz = hz; s_set.mode = mode;            /* the decoder's frequency in that band */
            rtt_printf("memory M%ld: %lu Hz -> %lu Hz %s for the decoder\n", (long)a.arg + 1,
                       (unsigned long)c->freq_hz, (unsigned long)hz, ui_mode_name(mode));
        }
        break; }
    case UIA_RESET_SETTINGS:
        settings_defaults(&s_set);
        rtt_printf("settings: reset to defaults (both knobs held)\n");
        ui_full_redraw();
        break;
    case UIA_SET_CLOCK: {
        const int64_t DAY = 86400000;
        int64_t now = utc_now_ms(), t = now - now % DAY + (int64_t)a.arg * 1000;
        utc_set_ms(t); rtc_write_ms(t); s_clock_set = true;
        rtt_printf("clock set from HARD > Set Clock\n");
        break; }
    case UIA_SET_GRID: {
        double la, lo;
        if (geo_locator_to_latlon(s_set.qth, &la, &lo))
            rtt_printf("qth %s = %.4f %.4f from HARD > Set Grid\n", s_set.qth, la, lo);
        break; }
    case UIA_CLEAR_DECODES: break;
    case UIA_SAVE_NOW: save_settings("volume knob held"); break;
    case UIA_TOUCH_CAL:
        rtt_printf("touch calibration: x %d/4096 %+d, y %d/4096 %+d\n", s_set.tc_kx, s_set.tc_ox, s_set.tc_ky, s_set.tc_oy);
        save_settings("touch calibration"); break;
    default: break;
    }
}

/* SNR: strongest column in the receive passband over the median of the whole panorama */
static float snr_from_columns(const float *cols)
{
    __attribute__((section(".d3_ram"))) static float tmp[SPEC_COLS];   /* scratch (DTCM full; AXI is the decoders' heap) */
    memcpy(tmp, cols, sizeof tmp);
    for (int i = 1; i < SPEC_COLS; ++i) {           /* insertion sort is fine for SPEC_COLS once per frame */
        float v = tmp[i]; int j = i - 1;
        while (j >= 0 && tmp[j] > v) { tmp[j + 1] = tmp[j]; --j; }
        tmp[j + 1] = v;
    }
    float noise = tmp[SPEC_COLS / 2], sig = -200.0f;
    int x0 = s_spec.band_x0, x1 = s_spec.band_x1;
    if (x0 < 0 || x1 < 0) return 0.0f;
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < SPEC_COLS; ++x) if (cols[x] > sig) sig = cols[x];
    float snr = sig - noise;
    return snr < 0 ? 0 : snr;
}

/* S-meter in dBm. NOT calibrated against a generator: passband dBFS minus the tuner
 * gain in use, plus a constant chosen so the bench noise floor (IF gain 30, 20 m,
 * owner's antenna) reads about S3. Stock subtracts the GR flags as here (front_gain_db). */
static float smeter_dbm(float dbfs)
{
    return dbfs - front_gain_db() - 45.0f;
}

/* Panorama: the FFT columns use the same 0 dBFS (a full-scale complex tone) as the
 * passband level, so they go to dBm the same way as the S-meter; a carrier then reads
 * the same on both, and the picture no longer moves with RF gain, LNA/MIX GR, preamp or
 * the overload back-off. The scale's bottom is fixed in dBm and "FFT scale" is the span
 * above it (60 dB: -130 .. -70 dBm, S9+3 at the top). Bench 2026-12-15, 20 m, IF gain 30:
 * the noise was -45 dBFS per column (mid-scale, yellow in the waterfall) while the S-meter
 * read S3; it is now about -120 dBm, dark blue. */
static void spec_to_dbm(float *cols)
{
    const float g = front_gain_db() + 45.0f;
    for (int i = 0; i < SPEC_COLS; ++i) if (cols[i] > SPEC_NO_DATA_DB) cols[i] -= g;
}

/* Audio scope: the audio follows the AGC, so dBFS says nothing about the signal. As in
 * WSJT-X the picture is relative: the noise floor (30th percentile of the passband columns,
 * smoothed over ~1 s) sits SPEC_AUD_FLOOR_DB above the scale's bottom, and "FFT scale"
 * is the span above that, as on the panorama. */
#define SPEC_AUD_FLOOR_DB 10.0f
static void audio_to_scale(float *cols)
{
    __attribute__((section(".d3_ram"))) static float tmp[SPEC_COLS];   /* scratch (DTCM full; AXI is the decoders' heap) */
    static float floor_db;                                              /* 0 = not yet measured */
    /* the floor comes from inside the filter's passband when that is a part of the span: a narrow
     * filter leaves most columns empty, and their low floor pushed the signals off the top (DL8LDN) */
    int c0 = 0, c1 = SPEC_COLS - 1;
    if (s_spec.band_x0 >= 0 && s_spec.band_x1 - s_spec.band_x0 >= 12 && s_spec.band_x1 - s_spec.band_x0 < SPEC_COLS * 3 / 4) {
        c0 = s_spec.band_x0; c1 = s_spec.band_x1 < SPEC_COLS ? s_spec.band_x1 : SPEC_COLS - 1;
    }
    const int cn = c1 - c0 + 1;
    memcpy(tmp, cols + c0, (size_t)cn * sizeof tmp[0]);
    const int q = cn * 3 / 10;
    for (int lo = 0, hi = cn - 1; lo < hi;) {       /* quickselect for the q-th smallest */
        float piv = tmp[(lo + hi) / 2]; int i = lo, j = hi;
        while (i <= j) {
            while (tmp[i] < piv) ++i;
            while (tmp[j] > piv) --j;
            if (i <= j) { float t = tmp[i]; tmp[i] = tmp[j]; tmp[j] = t; ++i; --j; }
        }
        if (q <= j) hi = j; else if (q >= i) lo = i; else break;
    }
    float nf = tmp[q];
    if (floor_db == 0.0f || fabsf(nf - floor_db) > 30.0f) floor_db = nf;   /* first frame, or a jump */
    else floor_db += 0.1f * (nf - floor_db);
    const float g = SPEC_BOTTOM_DBM + SPEC_AUD_FLOOR_DB - floor_db;
    for (int i = 0; i < SPEC_COLS; ++i) cols[i] += g;
}

static void console_request(int rc, int32_t ra, int32_t ra2)
{
    switch (rc) {
    case CMD_GAIN:  s_set.rf_gain = (uint8_t)ra; s_backoff_db = 0; break;
    case CMD_LNA:   s_set.lna_gr = (uint8_t)ra; break;
    case CMD_MIXER: s_set.mix_gr = ra != 0; break;
    case CMD_ATT:   s_set.att_db = (uint8_t)ra; break;
    case CMD_TUNE:  s_set.freq_hz = (uint32_t)ra * 1000u; break;
    case CMD_CAT_FREQ: s_set.freq_hz = (uint32_t)ra; break;
    case CMD_CAT_MODE: {
        static const int8_t M[10] = { -1, DM_LSB, DM_USB, DM_CW, DM_NFM, DM_AM, DM_USB, DM_CW, -1, DM_USB };
        if (ra >= 0 && ra < 10 && M[ra] >= 0) s_set.mode = (uint8_t)M[ra];
        break; }
    case CMD_CAT_AF: s_set.volume = (uint8_t)(ra / 4 > 63 ? 63 : ra / 4); break;
    case CMD_TONE:  s_tone = ra != 0; rtt_printf("tone %s (1 kHz, -6 dBFS)\n", ra ? "on" : "off"); break;
    case CMD_SPK:   board_speaker(ra != 0); rtt_printf("PE1 speaker enable %s\n", ra ? "high" : "low"); break;
    case CMD_CODEC: codec_write((uint8_t)ra, (uint16_t)ra2); rtt_printf("codec R%ld = 0x%03lx\n", (long)ra, (long)ra2); break;
    case CMD_UTC: {                            /* ra: ms since midnight; ra2: days since 1970, or -1 (keep the date) */
        const int64_t DAY = 86400000;
        int64_t now = utc_now_ms(), t = now - now % DAY + ra;
        if (ra2 >= 0) t = (int64_t)ra2 * DAY + ra;
        else {
            if (t - now >  DAY / 2) t -= DAY;
            if (now - t >  DAY / 2) t += DAY;
            if (t < 0) t += DAY;
        }
        utc_set_ms(t); s_clock_set = true;     /* applied at the next 1 kHz tick: write t, not utc_now_ms() */
        bool r = rtc_write_ms(t);
        const int64_t off = now - t;           /* newlib-nano printf: no %lld; a date change is days off */
        if (off > DAY || off < -DAY) rtt_printf("clock and date set from host (was %+ld days off)%s\n", (long)(off / DAY), r ? ", RTC updated" : ", no RTC");
        else rtt_printf("clock set from host (was %+ld ms off)%s\n", (long)off, r ? ", RTC updated" : ", no RTC");
        break; }
    case CMD_PRESEL: fe_force_lf((uint8_t)ra); rtt_printf("preselector forced to 0x%02lx\n", (long)ra); break;
    case CMD_STATUS:
        rtt_printf("stack: %lu of %lu bytes used at most\n", (unsigned long)fault_stack_used(), (unsigned long)fault_stack_size());
        { struct mallinfo mi = mallinfo();
          rtt_printf("heap: %lu bytes in use, %lu free (%lu in the arena + %lu never claimed)\n", (unsigned long)mi.uordblks,
                     (unsigned long)(mi.fordblks + heap_unclaimed()), (unsigned long)mi.fordblks, (unsigned long)heap_unclaimed()); }
        rtt_printf("autosave: changed_at %lu now %lu, set!=hw %d, set!=saved %d\n", (unsigned long)s_changed_at,
                   (unsigned long)board_millis(), memcmp(&s_set, &s_hw, sizeof s_set) != 0, memcmp(&s_set, &s_saved, sizeof s_set) != 0);
        rtt_printf("%s\n%s\n%s\n%s\nsettings record %u bytes, %s\nbattery raw %u (%lu mV), RTC %s\n> ", clock_report(), s_boot_fram, s_boot_clock, s_boot_touch,
                   (unsigned)sizeof(settings_t), memcmp(&s_set, &s_saved, sizeof s_set) ? "unsaved changes" : "saved",
                   battery_adc_read(), (unsigned long)battery_mv(battery_adc_read()), rtc_ok() ? "running" : "off");
        return;
    case CMD_SAVE: save_settings("console"); rtt_printf("> "); return;
#if COOEE_NN
    case CMD_NNBENCH: nn_bench(); start_decoder(s_set.decoder); rtt_printf("> "); return;
#endif
#if COOEE_CNR
    case CMD_NRBENCH: nr_bench(); rtt_printf("> "); return;
#endif
    case CMD_FLASHINFO: {                            /* registers only: nothing is erased or written */
        uint32_t id = DBGMCU->IDCODE, os = FLASH->OPTSR_CUR;
        rtt_printf("chip: DEV_ID 0x%03lx REV_ID 0x%04lx, flash size register %u KB\n", (unsigned long)(id & 0xFFF),
                   (unsigned long)(id >> 16), (unsigned)*(const volatile uint16_t *)FLASHSIZE_BASE);
        rtt_printf("OPTSR_CUR 0x%08lx: RDP 0x%02lx, SWAP_BANK %lu, SECURITY %lu, BOR %lu; OPTCR 0x%08lx; BOOT_CUR 0x%08lx\n",
                   (unsigned long)os, (unsigned long)((os >> 8) & 0xFF), (unsigned long)(os >> 31), (unsigned long)((os >> 21) & 1),
                   (unsigned long)((os >> 2) & 3), (unsigned long)FLASH->OPTCR, (unsigned long)FLASH->BOOT_CUR);
        rtt_printf("bank 1: WPSN 0x%08lx (nWRP bits 0x%02lx: 0 = sector protected), PRAR 0x%08lx, SCAR 0x%08lx, SR 0x%08lx, CR 0x%08lx\n",
                   (unsigned long)FLASH->WPSN_CUR1, (unsigned long)(FLASH->WPSN_CUR1 & 0xFF), (unsigned long)FLASH->PRAR_CUR1,
                   (unsigned long)FLASH->SCAR_CUR1, (unsigned long)FLASH->SR1, (unsigned long)FLASH->CR1);
        rtt_printf("bank 2: WPSN 0x%08lx (nWRP bits 0x%02lx: 0 = sector protected), PRAR 0x%08lx, SCAR 0x%08lx, SR 0x%08lx, CR 0x%08lx\n",
                   (unsigned long)FLASH->WPSN_CUR2, (unsigned long)(FLASH->WPSN_CUR2 & 0xFF), (unsigned long)FLASH->PRAR_CUR2,
                   (unsigned long)FLASH->SCAR_CUR2, (unsigned long)FLASH->SR2, (unsigned long)FLASH->CR2);
        rtt_printf("> ");
        return; }
    case CMD_FRAMSCAN:
        for (uint32_t blk = 0; blk < 32; ++blk) {
            uint8_t b[64]; int last = -1, nz = 0, nf = 0;
            for (uint32_t o = 0; o < 1024; o += 64) {
                fram_read((uint16_t)(blk * 1024 + o), b, 64);
                for (int i = 0; i < 64; ++i) { if (b[i] != 0) nz++; if (b[i] != 0xff) { nf++; } if (b[i] != 0 && b[i] != 0xff) last = (int)(o + i); }
            }
            rtt_printf("fram %04lx: %s nonzero %d non-ff %d last-mixed +%d\n", (unsigned long)blk * 1024,
                       nz == 0 ? "all 00" : nf == 0 ? "all ff" : "used  ", nz, nf, last);
        }
        rtt_printf("> ");
        return;
    case CMD_FRAM: {
        uint8_t b[32]; bool ok = fram_read((uint16_t)ra, b, sizeof b);
        rtt_printf("fram %04lx:", (long)ra);
        for (int i = 0; i < 32; ++i) rtt_printf(" %02x", b[i]);
        rtt_printf("%s\n> ", ok ? "" : " (bus error)");
        return; }
    case CMD_MODE: { static const uint8_t M[7] = { DM_AM, DM_USB, DM_LSB, DM_NFM, DM_WFM, DM_CW, DM_SAM }; s_set.mode = M[ra]; break; }
    case CMD_DEC:                                    /* "dec rs41|imet|c50": SONDE with its type (console.c) */
        _Static_assert(DEC_SONDE == 6, "console.c names SONDE by number");
        _Static_assert(DEC_CW == 1, "console.c names CW by number");
        s_set.decoder = (uint8_t)(ra & 0xFF);
        if ((ra >> 8) & 0xFF) s_set.sonde_type = (uint8_t)(((ra >> 8) & 0xFF) - 1);
        _Static_assert(DEC_RTTY == 2, "console.c names RTTY by number");
        if ((ra >> 16) && s_set.decoder == DEC_CW) s_set.cw_deep = (uint8_t)((ra >> 16) - 1);
        if ((ra >> 16) && s_set.decoder == DEC_RTTY) s_set.rtty_deep = (uint8_t)((ra >> 16) - 1);
        break;
    case CMD_MYCALL: {
        uint32_t a[2] = { (uint32_t)ra, (uint32_t)ra2 };
        memset(s_set.mycall, 0, sizeof s_set.mycall);
        for (int i = 0; i < 8; ++i) s_set.mycall[i] = (char)(a[i / 4] >> (8 * (i % 4)));
        rtt_printf("mycall %s (FT8/FT4 a-priori)\n", s_set.mycall);
        break; }
    case CMD_QTH: {
        const uint32_t a[2] = { (uint32_t)ra, (uint32_t)ra2 };
        char q[9] = {0};
        for (int i = 0; i < 8; ++i) q[i] = (char)(a[i / 4] >> (8 * (i % 4)));
        double la, lo;
        if (geo_locator_to_latlon(q, &la, &lo)) {
            memset(s_set.qth, 0, sizeof s_set.qth);
            memcpy(s_set.qth, q, 8);
            rtt_printf("qth %s = %.4f %.4f (balloon distance/bearing from here)\n", s_set.qth, la, lo);
        } else rtt_printf("qth: '%s' is not a 4, 6 or 8 character locator\n", q);
        break; }
    case CMD_MEM: {
        static const uint8_t M[7] = { DM_AM, DM_USB, DM_LSB, DM_NFM, DM_WFM, DM_CW, DM_SAM };
        int n = (int)(ra & 0xff) - 1, m = (int)((ra >> 8) & 0xff) - 1;
        if (n < 0 || n >= (int)SET_NMEM || m >= 7) break;
        mem_cell_t *c = settings_mem(&s_set, (unsigned)n);
        if (m < 0) { memset(c, 0, sizeof *c); rtt_printf("memory M%d cleared\n", n + 1); }
        else {
            c->used = 1; c->freq_hz = (uint32_t)ra2; c->mode = M[m];
            c->bw_lo = s_set.bw_lo[c->mode]; c->bw_hi = s_set.bw_hi[c->mode];
            rtt_printf("memory M%d (page %d) = %lu Hz %s\n", n + 1, n / 16 + 1, (unsigned long)c->freq_hz, ui_mode_name(c->mode));
        }
        ui_full_redraw();
        apply_settings();                     /* marks the settings changed: autosave */
        rtt_printf("> ");
        return; }
    case CMD_PREAMP: s_set.preamp = ra != 0; break;
    case CMD_OUT:    s_set.out = (uint8_t)ra; break;
    default: break;
    }
    apply_settings();
    if (rc == CMD_CAT_FREQ || rc == CMD_CAT_MODE || rc == CMD_CAT_AF) return;     /* CAT: no console echo */
    if (rc == CMD_TONE || rc == CMD_SPK || rc == CMD_CODEC || rc == CMD_UTC || rc == CMD_PRESEL) rtt_printf("> ");
    else rtt_printf("set: dial %lu Hz %s, IF gain %d dB%s, LNA/MIX1 GR %s, MIX/MIX2 GR %s, preamp %s, att %u dB\n> ",
                    (unsigned long)s_set.freq_hz, ui_mode_name(s_set.mode), eff_gain(), rf_agc_on() ? " (AGC)" : "", s_set.lna_gr == 2 ? (lna_on(&s_set, s_set.freq_hz) ? "auto (on)" : "auto (off)") : s_set.lna_gr ? "on" : "off",
                    s_set.mix_gr ? "on" : "off", s_set.preamp ? "on" : "off", s_set.att_db);
}

/* HARD > HW Status: fill the lines (once a second while on show) */
extern uint32_t _sidata, _sdata, _edata;
/* one HW Status line, cut to the width on show */
static void hwl(char *d, const char *fmt, ...)
{
    char t[64];
    va_list ap; va_start(ap, fmt); vsnprintf(t, sizeof t, fmt, ap); va_end(ap);
    size_t n = strnlen(t, UI_HW_CHARS);
    memcpy(d, t, n); d[n] = 0;
}
static void hw_fill(uint32_t now)
{
    ui_hw_t *h = &s_hwv.hw;
    char (*L)[UI_HW_CHARS + 1] = h->line[0], (*R)[UI_HW_CHARS + 1] = h->line[1];
    /* DSP load and I/Q block rate since the last fill (the 5 s log report zeroes the
     * counters: then keep the last value) */
    uint32_t blk = s_isr_blocks, cyc = s_isr_cycles, dt = now - s_hwv.at;
    uint32_t rate = 0;
    if (s_hwv.shown && blk > s_hwv.blk && cyc >= s_hwv.cyc && dt) {
        s_hwv.load = (float)(cyc - s_hwv.cyc) / (float)(blk - s_hwv.blk)
                   / ((float)clock_cpu_hz() * SAI_FRAMES / HAL_SAI_FS_HZ) * 100.0f;
        rate = (blk - s_hwv.blk) * 1000u / dt;
    }
    s_hwv.blk = blk; s_hwv.cyc = cyc; s_hwv.at = now;

    uint32_t rev = DBGMCU->IDCODE >> 16;
    unsigned flash_kb = *(const volatile uint16_t *)FLASHSIZE_BASE;
    uint32_t img = (uint32_t)((uintptr_t)&_sidata - 0x08000000u) + (uint32_t)((uintptr_t)&_edata - (uintptr_t)&_sdata);
    hwl(L[0], "Firmware %.16s", FW_GIT_REV);
    hwl(L[1], "MCU      STM32H743 rev %s", rev == 0x2003 ? "V" : rev == 0x1003 ? "Y" : "?");
    hwl(L[2], "CPU      %lu MHz", (unsigned long)(clock_cpu_hz() / 1000000u));
    hwl(L[3], "Flash    %u KB", flash_kb);
    hwl(L[4], "SRAM     1 MB");
    hwl(L[5], "Tuner    MSI001, IF %d%s", eff_gain(), rf_agc_on() ? " AGC" : "");
    hwl(L[6], "Codec    NAU88C22");
    uint8_t tc = s_hwv.touch_chip;
    if (!s_hwv.touch_ok) hwl(L[7], "Display  ILI9488, no touch");
    else if (tc == 0x64 || tc == 0x36 || tc == 0x06) hwl(L[7], "Display  ILI9488, %s", tc == 0x64 ? "FT6336U" : tc == 0x36 ? "FT6236" : "FT6206");
    else hwl(L[7], "Display  ILI9488, id %02x", tc);
    hwl(L[8], "Ref osc  %s", clock_failures() ? "HSI (TCXO fail)" : "TCXO 22 MHz");

    struct mallinfo mi = mallinfo();
    unsigned long hu = (unsigned long)mi.uordblks, hf = (unsigned long)(mi.fordblks + heap_unclaimed());
    if (s_hwv.load >= 0) hwl(R[0], "DSP load %.1f %%", (double)s_hwv.load);
    else hwl(R[0], "DSP load ...");
    hwl(R[1], "Heap     %lu of %lu KB", (hu + 1023) / 1024, (hu + hf) / 1024);
    hwl(R[2], "Stack    %.1f of %.1f KB", (double)fault_stack_used() / 1024.0, (double)fault_stack_size() / 1024.0);
    hwl(R[3], "FW size  %lu of 1024 KB", (unsigned long)((img + 1023) / 1024));
    if (rate) hwl(R[4], "I/Q      %lu kHz, %lu/s", (unsigned long)(HAL_SAI_FS_HZ / 1000u), (unsigned long)rate);
    else hwl(R[4], "I/Q      %lu kHz", (unsigned long)(HAL_SAI_FS_HZ / 1000u));
    hwl(R[5], "Audio    %lu underruns", (unsigned long)s_aout.underruns);
    if (s_st.batt_mv) hwl(R[6], "Battery  %lu.%02lu V, %d %%", (unsigned long)(s_st.batt_mv / 1000u),
                               (unsigned long)(s_st.batt_mv % 1000u / 10u), s_st.batt_pct < 0 ? 0 : s_st.batt_pct);
    else hwl(R[6], "Battery  ?");
    uint32_t iu, io, au, ao; bool ion, aon; usb_audio_stats(&iu, &io, &au, &ao, &ion, &aon);
    hwl(R[7], "USB      audio %s", !s_set.usb_audio ? "off" : (ion || aon) ? "on" : "idle");
    uint32_t up = now / 1000u;
    hwl(R[8], "Uptime   %luh %02lum %02lus", (unsigned long)(up / 3600u), (unsigned long)(up / 60u % 60u), (unsigned long)(up % 60u));
}

int main(void)
{
    {   /* ITCM working buffers (linker .itcm_bss, NOLOAD): zero them like .bss */
        extern uint32_t _sitcm[], _eitcm[];
        for (volatile uint32_t *p = _sitcm; p < _eitcm; ++p) *p = 0;
    }
    dfu_boot_check();                 /* stock: volume-encoder button held at power-on -> USB DFU */
    clock_init();
    mpu_cache_init();
    board_init();
    utc_init(0);
    {   /* newlib's float formatting (dtoa) mallocs small buffers on first use and keeps them.
         * Make them now, at the bottom of the heap: made later, one lands after a big decoder
         * block (RTTY-DEEP's "%.0f s window"), and when that block is freed the heap is split
         * (bench 2026-12-15: CW-DEEP could not get 278 KB of 351 KB free). */
        char b[64];
        snprintf(b, sizeof b, "%.3f %.1f %g %g", 123456789.123, 1e-7, 1e30, -2.5e-30);
    }
    rtt_printf("\nCooee SDR %s - CPU %lu MHz, SAI Fs %lu Hz\n", FW_GIT_REV,
               (unsigned long)(clock_cpu_hz() / 1000000u), (unsigned long)HAL_SAI_FS_HZ);
    rtt_printf("%s\n", clock_report());
    rtt_printf("%s\n", fault_report());
    if (board_off_report()) rtt_printf("%s\n", board_off_report());
    rtt_printf("boot: DFU check read PA1 %s (0 = knob held)\n", dfu_boot_pa1_reads());

    /* clock from the RTC (stock keeps it on LSE + backup battery) */
    bool rtc = rtc_start();
    int64_t t_rtc;
    if (rtc && rtc_read_ms(&t_rtc)) { utc_set_ms(t_rtc); s_clock_set = true; snprintf(s_boot_clock, sizeof s_boot_clock, "clock: from RTC"); }
    else snprintf(s_boot_clock, sizeof s_boot_clock, "clock: %s (set it with make settime or the CLOCK menu)", rtc ? "RTC not set yet" : "no LSE crystal / RTC");
    rtt_printf("%s\n", s_boot_clock);

    /* settings from FRAM */
    bool fram = fram_init();
    set_load_t ld = fram ? settings_load(&s_set, fram_rd) : SET_IO_ERROR;
    s_save_ok = fram && (ld == SET_LOADED || ld == SET_BLANK || ld == SET_BAD_CRC);
    snprintf(s_boot_fram, sizeof s_boot_fram, "settings: FRAM id %08lx, %s%s", fram ? (unsigned long)fram_id() : 0ul,
               ld == SET_LOADED ? "loaded" : ld == SET_BLANK ? "area blank, defaults" : ld == SET_FOREIGN ? "area holds other data, defaults, saving OFF" :
               ld == SET_BAD_CRC ? "record damaged, defaults" : "FRAM not answering, defaults", s_save_ok ? "" : " (not saving)");
    rtt_printf("%s\n", s_boot_fram);
    if (ld != SET_LOADED) settings_defaults(&s_set);
    /* safe boot: after a crash or hang, start with the decoder off so a state that
     * hangs at start-up cannot lock the radio in a reset loop (not saved) */
    if (fault_last_crashed() && (s_set.decoder != DEC_OFF || s_set.usb_audio)) {
        rtt_printf("safe boot after a crash/hang: decoder %u and USB audio off for this boot\n", s_set.decoder);
        s_set.decoder = DEC_OFF;
        s_set.usb_audio = 0;
    }
    s_saved = s_set;

    {   /* screen mirror for the browser page (third USB port); ring in D3 SRAM */
        static const mirror_port_t port = { board_millis, NULL, FW_GIT_REV };
        MIRROR_RAM_SECTION static uint8_t ring[32768];
        mirror_init(ring, sizeof ring, &port);
    }
    usb_audio_boot_check();
    bool usba_test = g_usb_audio;
    if (s_set.usb_audio) usb_audio_enable();
    usb_init();
    if (usba_test) rtt_printf("USB audio TEST BOOT: 16 kHz audio + 160 kHz I/Q, watchdog on; any reset reverts\n");
    else if (g_usb_audio) rtt_printf("USB audio: on (HARD menu); 16 kHz audio + 160 kHz I/Q\n");

    lcd_bus_init();
    ili9488_init();
    gfx_init();
    gfx_font_set(s_set.font);         /* VISUAL > Font, the splash too */
    ui_splash_show();                 /* drawn before the backlight comes on */
    uint32_t splash_at = board_millis();
    bool splash = true;
    lcd_backlight(s_set.bright_max);
    spec_init(&s_spec);
    spec_fft_init();
    touch_bus_init();
    ft6x36_info_t ti;
    bool tid = ft6x36_init(&ti);
    if (tid) snprintf(s_boot_touch, sizeof s_boot_touch, "touch controller: chip 0x%02x, vendor 0x%02x, firmware 0x%02x%s (try %u)",
                      ti.chip, ti.vendor, ti.fw, ti.configured ? "" : ", unknown chip: polled with its own settings", ti.tries);
    else snprintf(s_boot_touch, sizeof s_boot_touch, "touch controller: NOT FOUND (no answer on I2C3 0x38 after %u tries)", ti.tries);
    rtt_printf("%s\n", s_boot_touch);

    fe_init();
    msi001_init();
    for (int i = 0; i < 160; ++i) s_tone_tab[i] = (int16_t)(16384.0f * sinf(6.2831853f * (float)i / 160.0f));
    for (int i = 0; i < CLICK_N; ++i)
        s_click_tab[i] = (int16_t)(11300.0f * sinf(6.2831853f * 2500.0f * (float)i / 160000.0f) * expf(-(float)i / 480.0f));
    rx_init(&s_rx);
    aout_init(&s_aout);
    s_aout.agc_bypass = 1;
    nb_init(&s_nb);
    if (audio_proc_init(&s_ap) != 0) rtt_printf("audio_proc: init FAILED (NR off)\n");
    input_init(s_set.enc1_rev, s_set.enc2_rev);

    sonde_iq_init(&s_siq, NULL, 0);   /* the 32 kHz I/Q taps: filter + NCO (no ring until a decoder needs one) */
    sonde_iq_init(&s_siq2, NULL, 0);
    wide_iq_init(&s_wiq, NULL, 0);
    sai_dma_start();                  /* stock order: DMA + SAI first (MCLK running) ... */
    board_delay_ms(10);
    codec_init();                     /* ... then the codec */
    board_delay_ms(300);
    ts_init();
    rf_agc_init(&s_rfagc, 40);
    s_hw_valid = false;
    apply_settings();
    board_speaker(true);
    s_running = true;
    stack_paint();
    wdg_start();
    rtt_printf("tune dial %lu Hz %s\n", (unsigned long)s_set.freq_hz, ui_mode_name(s_set.mode));

    s_st.batt_pct = -1;
    s_st.now_ms = board_millis();
    s_st.utc_ms = utc_now_ms();
    ui_init(&s_set, &s_st, &s_spec);
    memset(&s_hwv, 0, sizeof s_hwv);
    s_hwv.touch_ok = tid; s_hwv.touch_chip = ti.chip; s_hwv.load = -1.0f;
    ui_hw_attach(&s_hwv.hw);
    clock_warning(s_set.decoder);                    /* ui_init() cleared what start_decoder() put up */

    uint32_t rd = 0, last_report = 0, last_spec = 0, last_status = 0, last_touch = 0, last_input = 0, last_batt = 0;
    uint32_t last_activity = board_millis(), wf_skip = 0, pwr_down_at = 0;
    bool lcd_off = false, pwr_prev = input_power_button(), pwr_down = false;
    touch_t tp = {0};
    button_t btn = {0}, btn_vol = {0}, btn_both = {0};
    static float buf[1024];
    for (;;) {
        uint32_t now_ms = board_millis();
        s_st.now_ms = now_ms;

        rds_clock_poll();

        /* decoder ring -> active decoder */
        uint32_t seq, w; int64_t w_utc;
        do { seq = s_dw_seq; w = s_dw; w_utc = s_dw_utc; } while (seq != s_dw_seq || (seq & 1u));
        if (w - rd > DRING) rd = w - DRING;
        uint32_t avail = w - rd;
        if (avail) {
            uint32_t n = avail > 1024 ? 1024 : avail;
            for (uint32_t i = 0; i < n; ++i) buf[i] = s_dring[(rd + i) % DRING];
            int64_t t0 = w_utc - (int64_t)(w - rd) * 1000 / RX_FS_OUT;
            if (s_set.decoder == DEC_FT8 || s_set.decoder == DEC_FT4) ftx_rx_push(buf, n, t0);
#if COOEE_NN
            else if (s_set.decoder == DEC_CW && s_deepcw) deepcw_rx_push(s_deepcw, buf, n);
#endif
            else if (s_set.decoder == DEC_CW) cw_rx_push(&s_cw, buf, n);
            else if (s_set.decoder == DEC_RTTY) {
                if (s_rtty) rtty_auto_push(s_rtty, buf, n);   /* also when muted: it finds the tones and polarity */
#if COOEE_NN
                if (s_rttynn) rttynn_rx_push(s_rttynn, buf, n);
#endif
            }
            else if (s_set.decoder == DEC_NAVTEX) navtex_rx_push(&s_navtex, buf, n);
            else if (s_set.decoder == DEC_WEFAX && s_wefax) wefax_rx_push(s_wefax, buf, n);
            else if (s_set.decoder == DEC_WSPR) wspr_rx_push(buf, n, t0);
            else if (s_set.decoder == DEC_HORUS && s_horus) horus_rx_push(s_horus, buf, n);
            else if (s_set.decoder == DEC_SSTV && s_sstv) sstv_rx_push(s_sstv, buf, n);
            else if (s_set.decoder == DEC_APRS && s_aprs) aprs_rx_push(s_aprs, buf, n);
            rd += n;
        }
#if COOEE_NN
        deepcw_work();
#endif
        rtty_work();
#if COOEE_NN
        rttynn_work();
#endif
        if (s_siq_ring) {                                /* 32 kHz I/Q decoders */
            static sonde_iq_sample_t sb[512];
            size_t k;
            for (int lim = 0; lim < 16 && (k = sonde_iq_read(&s_siq, sb, 512)) > 0; ++lim) {
                if (s_rs41) rs41_rx_process(s_rs41, (const int16_t *)sb, k);
                if (s_imet) imet_rx_process(s_imet, (const int16_t *)sb, k);
                if (s_c50) c50_rx_process(s_c50, (const int16_t *)sb, k);
                if (s_pocsag) pocsag_rx_process(s_pocsag, (const int16_t *)sb, k);
                if (s_m17) m17_rx_process(s_m17, (const int16_t *)sb, k);
                if (s_ism) ism_rx_process(s_ism, (const int16_t *)sb, k);
                if (s_ais[0]) ais_rx_process(s_ais[0], (const int16_t *)sb, k);
            }
            if (s_m17 && s_st.decoder_busy != (m17_rx_busy(s_m17) != 0))
                s_st.decoder_busy = m17_rx_busy(s_m17) != 0;   /* "M17 *" while a transmission is in */
            if (s_siq2_ring && s_ais[1])                 /* AIS channel B */
                for (int lim = 0; lim < 16 && (k = sonde_iq_read(&s_siq2, sb, 512)) > 0; ++lim)
                    ais_rx_process(s_ais[1], (const int16_t *)sb, k);
        }
        if ((s_mesh || s_ism) && s_wiq_ring) {           /* 160 kHz I/Q: drain the ring (102 ms deep) */
            __attribute__((section(".axisram"))) static int16_t wb[2 * 1024];
            size_t k;
            for (int lim = 0; lim < 24 && (k = wide_iq_read(&s_wiq, wb, 1024)) > 0; ++lim) {
                if (s_mesh) mesh_rx_process(s_mesh, wb, k);
                else ism_rx_process_wide(s_ism, wb, k);
            }
        }
        if (s_ism && s_st.decoder_busy != ism_rx_busy(s_ism))
            s_st.decoder_busy = ism_rx_busy(s_ism);      /* "ISM *" while a pulse train is in */
        if ((s_set.decoder == DEC_FT8 || s_set.decoder == DEC_FT4) && ftx_rx_decode_pending()) {
            s_st.decoder_busy = true; ui_draw();
            uint32_t c0 = board_millis();
            int k = ftx_rx_decode(on_decode, NULL, (float)s_set.min_snr);
            int32_t corr = ts_end_slot();
            if (k >= TS_MIN_DECODES && ts_state() == TS_LOCKED && corr == 0) rtc_from_timesync();   /* locked on this slot */
            s_st.decoder_busy = false;
            rtt_printf("-- %d decodes in %lu ms, time sync %s, correction %+ld ms\n", k,
                       (unsigned long)(board_millis() - c0),
                       ts_state() == TS_LOCKED ? "LOCKED" : ts_state() == TS_ACQUIRING ? "acquiring" : "unsynced",
                       (long)corr);
        }

        if (s_set.decoder == DEC_WSPR && wspr_rx_decode_pending()) {
            s_st.decoder_busy = true; ui_draw();
            uint32_t c0 = board_millis();
            wdg_kick();
            int k = wspr_rx_decode(on_wspr, NULL, (float)s_set.min_snr);
            s_st.decoder_busy = false;
            rtt_printf("-- WSPR: %d decodes in %lu ms\n", k, (unsigned long)(board_millis() - c0));
        }

        /* panorama (~10 fps; "WTF delay" skips waterfall rows) */
        if (s_snap_ready) {
            static float cols[SPEC_COLS];
            if (audio_scope()) {
                /* the newest SPEC_AUD_N samples of the decoder ring (it holds 2 s) */
                uint32_t seq, w;
                do { seq = s_dw_seq; w = s_dw; } while (seq != s_dw_seq || (seq & 1u));
                spec_fft_audio_columns(s_dring, DRING, w - SPEC_AUD_N, RX_FS_OUT, cols);
                audio_to_scale(cols);
            } else {
                spec_fft_dc_reject(!s_set.dc_show);
                spec_fft_columns(s_snap, s_rx.iq_swap, s_rx.q_invert, s_set.zoom, s_spec_off_hz, cols);
                spec_to_dbm(cols);
            }
            s_snap_ready = false;
            if (wf_skip++ >= s_set.wtf_delay) { spec_push(&s_spec, cols); wf_skip = 0; ui_spectrum_updated(); }
            s_st.snr_db = snr_from_columns(cols);
        }
        if (now_ms - last_spec >= 100) { last_spec = now_ms; s_snap_req = true; }

        /* status values */
        if (now_ms - last_status >= 250) {
            last_status = now_ms;
            if (s_sstv) {
                sstv_rx_status_t q; sstv_rx_get_status(s_sstv, &q);
                char t[32];
                if (q.state == SSTV_RECEIVING) snprintf(t, sizeof t, "line %d of %d", q.line, q.height);
                else snprintf(t, sizeof t, "waiting for VIS/sync");
                ui_sstv_text(2, t);
                snprintf(t, sizeof t, "offset %+.0f Hz  sync %.0f%%", (double)q.foff_hz, (double)(q.sync_q * 100.0f));
                ui_sstv_text(3, t);
                snprintf(t, sizeof t, "slant %+.0f ppm", (double)q.clock_ppm);
                ui_sstv_text(4, t);
                snprintf(t, sizeof t, "pictures %lu", (unsigned long)q.images_complete);
                ui_sstv_text(7, t);
            }
            s_st.utc_ms = utc_now_ms();
            s_st.sync_state = (int)ts_state();
            __disable_irq(); float lvl = rx_take_level_db(&s_rx); __enable_irq();
            s_st.smeter_dbm = smeter_dbm(lvl);
            s_level_dbfs = lvl;
            /* overload protection: >0.05 % clipped samples in 250 ms, or 5 or more in the
             * last 2 s, -> -3 dB; recover +3 dB after 3 s with no clipping and the peak below
             * -12 dBFS (IQ peak tracked by the 5 s report). The 2 s count catches sparse
             * clipping: a field report (issue #7, 17.650 MHz, preamp on) clipped 13-135
             * samples per 5 s, never 40 in one 250 ms, and sat at full scale at IF gain 21. */
            {
                static uint32_t calm_since, clip_prev;
                static uint8_t clip_win[8], clip_wi;          /* clips per 250 ms, last 2 s */
                uint32_t clips = s_clip_count - clip_prev; clip_prev = s_clip_count;
                float pk = s_pk250; s_pk250 = 0.0f;
                if (rf_agc_on()) {
                    int was = s_rfagc.gain;
                    rf_agc_step(&s_rfagc, pk, clips > 40u ? clips : 0u, RF_AGC_TICK_MS);
                    if (s_rfagc.gain != was) apply_if_gain();
                    goto overload_done;
                }
                int old = s_backoff_db;
                clip_win[clip_wi] = (uint8_t)(clips > 255u ? 255u : clips); clip_wi = (clip_wi + 1u) & 7u;
                uint32_t win = 0;
                for (int k = 0; k < 8; k++) win += clip_win[k];
                if ((clips > 40u || win >= 5u) && eff_gain() > 0) {
                    s_backoff_db += 3; calm_since = now_ms;
                    memset(clip_win, 0, sizeof clip_win);     /* the next step needs new clipping */
                }
                else if (clips == 0 && pk <= 0.25f && s_backoff_db > 0) {
                    if (now_ms - calm_since > 3000u) { s_backoff_db -= 3; if (s_backoff_db < 0) s_backoff_db = 0; calm_since = now_ms; }
                } else if (clips || pk > 0.25f) calm_since = now_ms;   /* recover only with 12 dB headroom */
                if (s_backoff_db != old) {
                    retune(); apply_audio();
                    rtt_printf("overload: IF gain %d dB (set %u, back-off %d)\n", eff_gain(), s_set.rf_gain, s_backoff_db);
                }
                overload_done: ;
            }
            s_st.agc_gain_db = audio_proc_agc_db(&s_ap);
            s_st.squelch_open = audio_proc_open(&s_ap);
            s_st.stereo = s_set.mode == DM_WFM && rx_stereo_pilot(&s_rx);
            if (s_set.mode == DM_WFM && rds_synced(rx_rds(&s_rx))) {
                snprintf(s_st.rds_ps, sizeof s_st.rds_ps, "%s", rds_ps(rx_rds(&s_rx)));
                snprintf(s_st.rds_rt, sizeof s_st.rds_rt, "%s", rds_rt(rx_rds(&s_rx)));
            } else s_st.rds_ps[0] = s_st.rds_rt[0] = 0;
            s_st.dirty_settings = memcmp(&s_set, &s_saved, sizeof s_set) != 0;
            static const int TSM[DM_COUNT] = { 5, 1, 2, 4, 4, 3, 5 };
            int sm = (int)((s_st.smeter_dbm + 127.0f) / 94.0f * 30.0f);
            usb_cat_publish(s_set.freq_hz, TSM[s_set.mode], sm < 0 ? 0 : sm > 30 ? 30 : sm, s_set.volume * 4);
        }
        if ((int32_t)(now_ms - last_batt) >= 5000 || !last_batt) {    /* signed: last_batt may be 1 ms ahead (| 1u) */
            last_batt = now_ms | 1u;
            static batt_avg_t avg;
            uint16_t raw = battery_adc_read();
            s_st.batt_mv = raw == 0xffff ? 0 : batt_avg_push(&avg, battery_mv(raw));
            s_st.batt_pct = raw == 0xffff ? -1 : batt_pct_from_mv(s_st.batt_mv);
        }

        /* console + CAT requests */
        int rc; int32_t ra, ra2;
        while (usb_take_request(&rc, &ra, &ra2)) console_request(rc, ra, ra2);

        /* knobs (20 ms) */
        if (now_ms - last_input >= 20) {
            last_input = now_ms;
            int32_t d = input_take(&g_enc_tune), v = input_take(&g_enc_vol);
            int md, mv; mirror_knobs(&md, &mv); d += md; v += mv;          /* browser knobs */
            if (d || v) { do_action(ui_encoders((int)d, (int)v)); last_activity = now_ms; }
            int mk; bool ml;
            while (mirror_button(&mk, &ml)) { do_action(ui_knob_button(mk, ml ? UIB_LONG : UIB_SHORT)); last_activity = now_ms; }
            int wx, wy, wd;
            while (mirror_wheel(&wx, &wy, &wd)) { do_action(ui_wheel_at(wx, wy, wd)); last_activity = now_ms; }
            {   /* screen page: radio speaker off while the PC listens (ends when the page closes) */
                static bool spk_muted;
                bool m = mirror_speaker_muted();
                if (m != spk_muted) {
                    spk_muted = m; board_speaker(!m);
                    rtt_printf("speaker %s by the screen page\n", m ? "muted" : "on again");
                }
            }
            /* knob buttons: ADC ladder on PA1, 1 = tuning, 2 = volume, 3 = both (bench) */
            uint16_t kadc = knob_adc_read();
            int kc = knob_code(kadc);
            static int kc_prev; static bool both_seen;
            if (kc != kc_prev) { rtt_printf("knob: adc %u -> code %d\n", kadc, kc); kc_prev = kc; last_activity = now_ms; }
            if (kc == 3) both_seen = true;
            btn_event_t ev  = btn_update(&btn, kc == 1, now_ms);
            btn_event_t evv = btn_update(&btn_vol, kc == 2, now_ms);
            btn_event_t evb = btn_update(&btn_both, kc == 3, now_ms);
            if (both_seen) { ev = evv = BTN_NONE; if (kc == 0 && !btn.stable && !btn_vol.stable && !btn_both.stable) both_seen = false; }
            if (ev)  do_action(ui_knob_button(1, ev == BTN_SHORT ? UIB_SHORT : UIB_LONG));
            if (evv) do_action(ui_knob_button(2, evv == BTN_SHORT ? UIB_SHORT : UIB_LONG));
            if (evb == BTN_LONG) do_action(ui_knob_button(3, UIB_LONG));

            /* power button PC13 (high = pressed): hold 1.5 s = save + power off (stock:
             * long press until the display goes out); short press = display on/off.
             * The press time is kept as is, with a separate flag: it used to be stored
             * as now_ms | 1 (non-zero), which on an even millisecond is 1 ms in the
             * future, so now_ms - pwr_down_at wrapped to ~4e9 and a short press
             * powered the radio off at once, about half the time. */
            bool pwr = input_power_button();
            if (pwr && !pwr_prev) { pwr_down = true; pwr_down_at = now_ms; }
            if (pwr && pwr_down && now_ms - pwr_down_at >= 1500u) {
                rtt_printf("power: off (settings saved first)\n");
                save_settings("power off");
                lcd_backlight(0); ili9488_sleep(true);
                board_delay_ms(50);
                board_power_off();
            }
            if (!pwr && pwr_prev && pwr_down) {
                lcd_off = !lcd_off; pwr_down = false;
                if (!lcd_off) { ui_splash_show(); splash = true; splash_at = now_ms; last_activity = now_ms; }
                lcd_backlight(lcd_off ? 0 : s_set.bright_max);
            }
            pwr_prev = pwr;
        }

        /* touch (20 ms) */
        if ((tid || mirror_active()) && now_ms - last_touch >= 20) {
            last_touch = now_ms;
            int vx, vy; bool vdown;
            if (mirror_touch(&vx, &vy, &vdown)) {     /* browser: exact press/release, no debounce */
                if (vdown) last_activity = now_ms;
                if (lcd_off && vdown) {
                    lcd_off = false;
                    ui_splash_show(); splash = true; splash_at = now_ms;
                    lcd_backlight(s_set.bright_max);
                }
                else do_action(ui_touch(vx, vy, vdown));
            }
            else if (tid) {
                static int up_polls, held; static bool was_down;
                bool raw = ft6x36_poll(&tp);
                int tx = tp.x, ty = tp.y;                 /* MENU > Touch > Touch calibration */
                if (!ui_touch_raw()) ui_touch_map(&tx, &ty);
                /* MENU > Touch > Touch filter (from GALENA SDR by Selenium2106): a contact reaches the UI only
                 * once it has lasted 2 / 3 / 4 polls (40 / 60 / 80 ms); a shorter one is a ghost touch */
                const int need = s_set.touch_filter ? 1 + s_set.touch_filter : 0;
                if (raw) held++;
                else {
                    if (held > 0 && held < need && !was_down) rtt_printf("touch ignored: %d ms\n", held * 20);
                    held = 0;
                }
                const bool armed = raw && held >= need;
                up_polls = raw ? 0 : up_polls + 1;
                bool down = armed || (was_down && up_polls < 3);
                if (down) last_activity = now_ms;
                if (lcd_off && armed) {
                    lcd_off = false;
                    ui_splash_show(); splash = true; splash_at = now_ms;
                    lcd_backlight(s_set.bright_max);
                }
                else do_action(ui_touch(tx, ty, down));
                if (armed && !was_down) rtt_printf("touch %d,%d (raw %d,%d)\n", tx, ty, tp.x, tp.y);
                was_down = down;
            }
        }

        /* HARD > Haptic: a tap on a button clicks and/or flashes (inverts) the screen */
        if (ui_take_haptic() && !lcd_off) {
            if (s_set.haptic & 1) s_click_i = 0;
            if (s_set.haptic & 2) { if (!s_flash_until) ili9488_invert(!s_set.invert); s_flash_until = (now_ms + 60u) | 1u; }
        }
        if (s_flash_until && (int32_t)(now_ms - s_flash_until) >= 0) { ili9488_invert(s_set.invert); s_flash_until = 0; }

        /* backlight: dim after REDUCE TIME, off after SLEEP TIME if LCD SLEEP (stock VISUAL) */
        if (!lcd_off) {
            uint32_t idle_s = (now_ms - last_activity) / 1000u;
            uint8_t b = s_set.bright_max;
            if (s_set.reduce_time && idle_s >= s_set.reduce_time) b = s_set.bright_min;
            if (s_set.lcd_sleep && s_set.sleep_time && idle_s >= s_set.sleep_time) b = 0;
            static uint8_t b_prev = 255;
            if (b != b_prev) { lcd_backlight(b); b_prev = b; }
        }

        wdg_kick();
        apply_settings();
        if (s_changed_at && (int32_t)(board_millis() - s_changed_at) >= (int32_t)SAVE_DELAY_MS) { s_changed_at = 0; if (memcmp(&s_set, &s_saved, sizeof s_set)) save_settings("auto"); }
        if (splash && board_millis() - splash_at >= SPLASH_MS) { splash = false; ui_splash_end(); }
        if (mirror_poll()) {              /* the PC needs the whole screen: bring the panel up to date, */
            ui_draw();                    /* then redraw for the PC only (the panel does not flash) */
            gfx_mirror_only(true); ui_full_redraw(); gfx_mirror_only(false);
        }
        {   /* HW Status: fill at once when opened, then every second */
            bool sh = ui_hw_shown();
            if (sh && (!s_hwv.shown || now_ms - s_hwv.at >= 1000u)) { hw_fill(now_ms); ui_hw_updated(); }
            s_hwv.shown = sh;
        }
        ui_draw();

        if (board_millis() - last_report >= 5000) {
            last_report = board_millis();
            uint32_t blocks = s_isr_blocks; uint32_t cyc = s_isr_cycles;
            s_isr_blocks = 0; s_isr_cycles = 0;
            float load = blocks ? (float)cyc / blocks / ((float)clock_cpu_hz() * SAI_FRAMES / HAL_SAI_FS_HZ) * 100.0f : 0.0f;
            int32_t opk = s_out_peak; s_out_peak = 0;
            rtt_printf("stat: SAI blocks %lu (expect %lu), DSP load %.1f%%, IQ peak %.1f dBFS, S %.0f dBm, SNR %.0f dB, AGC %.1f dB%s, out peak %.1f dBFS, underruns %lu, IF gain %d%s\n",
                       (unsigned long)blocks, (unsigned long)(5u * HAL_SAI_FS_HZ / SAI_FRAMES), (double)load,
                       (double)(20.0f * log10f(s_iq_peak + 1e-6f)), (double)s_st.smeter_dbm, (double)s_st.snr_db,
                       (double)audio_proc_agc_db(&s_ap), audio_proc_open(&s_ap) ? "" : " (squelched)",
                       (double)(20.0f * log10f((float)opk / 32768.0f + 1e-6f)), (unsigned long)s_aout.underruns,
                       eff_gain(), rf_agc_on() ? " (AGC)" : "");
            if (s_set.mode == DM_SAM)                   /* the carrier PLL: lock and offset (the bench's check) */
                rtt_printf("sam: %s, %s, carrier %+.1f Hz\n", ui_sam_name(s_set.sam_sb),
                           rx_sam_locked(&s_rx) ? "locked" : "not locked", (double)rx_sam_offset_hz(&s_rx));
            s_iq_peak = 0;
            if (mirror_active()) {
                static uint32_t mb0;
                uint32_t mb, mr, mw; mirror_stats(&mb, &mr, &mw);
                rtt_printf("screen mirror: %lu kB/s, %lu resyncs, %lu ms waiting for USB\n",
                           (unsigned long)((mb - mb0) / 5120u), (unsigned long)mr, (unsigned long)mw);
                mb0 = mb;
            }
            __disable_irq();
            iqstat_t q = s_iqs;
            s_iqs = (iqstat_t){ { 32767, 32767 }, { -32768, -32768 }, { 0, 0 }, { 0, 0 }, 0, 0 };
            __enable_irq();
            if (q.n && s_iq_log) {
                float dc[2], rms[2];
                for (int c = 0; c < 2; ++c) {
                    dc[c]  = (float)q.sum[c] / (float)q.n;
                    rms[c] = sqrtf((float)q.sq[c] / (float)q.n - dc[c] * dc[c]);
                }
                rtt_printf("iq: I min %ld max %ld dc %.0f rms %.0f | Q min %ld max %ld dc %.0f rms %.0f | full-scale %lu of %lu\n",
                           (long)q.mn[0], (long)q.mx[0], (double)dc[0], (double)rms[0],
                           (long)q.mn[1], (long)q.mx[1], (double)dc[1], (double)rms[1],
                           (unsigned long)q.full, (unsigned long)(2u * q.n));
            }
            if (s_horus) {
                horus_rx_status_t hs; horus_rx_get_status(s_horus, &hs);
                rtt_printf("horus: 4FSK tones %.0f %.0f %.0f %.0f Hz SNR %.1f dB | RTTY tones %.0f %.0f SNR %.1f dB | packets %lu, CRC fail %lu, sync %lu\n",
                           (double)hs.bin_tone_hz[0], (double)hs.bin_tone_hz[1], (double)hs.bin_tone_hz[2], (double)hs.bin_tone_hz[3],
                           (double)hs.bin_snr_db, (double)hs.rtty_tone_hz[0], (double)hs.rtty_tone_hz[1], (double)hs.rtty_snr_db,
                           (unsigned long)hs.packets, (unsigned long)hs.crc_fail, (unsigned long)hs.uw_hits);
            }
#if COOEE_NN
            if (s_deepcw) {
                deepcw_rx_status_t st; deepcw_rx_get_status(s_deepcw, &st);
                rtt_printf("CW-DEEP: %s %.1f Hz, SNR %.1f dB, pending %.1f s, runs %lu, commits %lu, CPU %.1f%%\n",
                           st.locked ? "locked" : "searching", (double)st.pitch_hz, (double)st.snr_db, (double)st.pending_s,
                           (unsigned long)st.runs, (unsigned long)st.commits,
                           (double)((float)s_deepcw_cyc / ((float)clock_cpu_hz() * 5.0f) * 100.0f));
                s_deepcw_cyc = 0;
            }
            if (s_rttynn) {
                rttynn_rx_status_t st; rttynn_rx_get_status(s_rttynn, &st);
                rtt_printf("RTTY-DEEP: %s, runs %lu, codes %lu, unsure %lu, overruns %lu, noise %.3g, CPU %.1f%%\n",
                           st.active ? "text" : "quiet", (unsigned long)st.runs, (unsigned long)st.chars, (unsigned long)st.dropped,
                           (unsigned long)st.overruns, (double)st.noise,
                           (double)((float)s_rttynn_cyc / ((float)clock_cpu_hz() * 5.0f) * 100.0f));
                s_rttynn_cyc = 0;
            }
#endif
            if (s_rs41) {
                rs41_stats_t st; rs41_rx_get_stats(s_rs41, &st);
                rtt_printf("sonde: %s, offset %+.0f Hz, headers %lu, frames ok %lu bad %lu, ring overruns %lu, clipped %lu\n",
                           rs41_rx_locked(s_rs41) ? "LOCKED" : "searching", (double)rs41_rx_freq_offset_hz(s_rs41),
                           (unsigned long)st.syncs, (unsigned long)st.frames_ok, (unsigned long)st.frames_bad,
                           (unsigned long)sonde_iq_take_overruns(&s_siq), (unsigned long)sonde_iq_take_clipped(&s_siq));
            }
            if (s_imet) {
                imet_stats_t st; imet_rx_get_stats(s_imet, &st);
                rtt_printf("sonde iMet: bytes %lu, framing errors %lu, PTU %lu, GPS %lu, CRC fail %lu, ring overruns %lu\n",
                           (unsigned long)st.bytes, (unsigned long)st.framing_errors, (unsigned long)st.ptu, (unsigned long)st.gps,
                           (unsigned long)st.crc_fail, (unsigned long)sonde_iq_take_overruns(&s_siq));
            }
            if (s_c50) {
                c50_stats_t st; c50_rx_get_stats(s_c50, &st);
                rtt_printf("sonde C50: bytes %lu, framing errors %lu, packets %lu, check fail %lu, ring overruns %lu\n",
                           (unsigned long)st.bytes, (unsigned long)st.framing_errors, (unsigned long)st.packets,
                           (unsigned long)st.check_fail, (unsigned long)sonde_iq_take_overruns(&s_siq));
            }
            if (s_mesh) {
                lora_rx_stats_t q; lora_rx_get_stats(mesh_rx_phy(s_mesh), &q);
                rtt_printf("mesh: detects %lu, syncs %lu, headers ok %lu bad %lu, crc ok %lu bad %lu, ring overruns %lu\n",
                           (unsigned long)q.detects, (unsigned long)q.syncs, (unsigned long)q.hdr_ok, (unsigned long)q.hdr_bad,
                           (unsigned long)q.crc_ok, (unsigned long)q.crc_bad, (unsigned long)wide_iq_take_overruns(&s_wiq));
            }
            if (s_ais[0] && s_ais[1]) {
                ais_stats_t a, b; ais_rx_get_stats(s_ais[0], &a); ais_rx_get_stats(s_ais[1], &b);
                rtt_printf("ais: A %lu msgs (crc fail %lu), B %lu msgs (crc fail %lu), ring overruns %lu/%lu\n",
                           (unsigned long)a.frames_ok, (unsigned long)a.crc_fail, (unsigned long)b.frames_ok,
                           (unsigned long)b.crc_fail, (unsigned long)sonde_iq_take_overruns(&s_siq),
                           (unsigned long)sonde_iq_take_overruns(&s_siq2));
            }
            if (s_pocsag) {
                pocsag_stats_t st; pocsag_rx_get_stats(s_pocsag, &st);
                int r = pocsag_rx_locked(s_pocsag);
                rtt_printf("pocsag: %s%s, offset %+.0f Hz, syncs %lu, batches %lu, codewords ok %lu fixed %lu bad %lu, messages %lu, ring overruns %lu\n",
                           r ? "SYNC " : "searching", r ? (r == 512 ? "512" : r == 1200 ? "1200" : "2400") : "",
                           (double)pocsag_rx_freq_offset_hz(s_pocsag), (unsigned long)st.syncs, (unsigned long)st.batches,
                           (unsigned long)st.cw_ok, (unsigned long)st.cw_corrected, (unsigned long)st.cw_bad,
                           (unsigned long)st.messages, (unsigned long)sonde_iq_take_overruns(&s_siq));
            }
            if (s_m17) {
                m17_stats_t st; m17_rx_get_stats(s_m17, &st);
                rtt_printf("m17: %s, offset %+.0f Hz, syncs %lu, LSF ok %lu bad %lu, stream frames %lu (LICH ok %lu bad %lu), "
                           "packet frames %lu, packets ok %lu bad %lu, ring overruns %lu\n",
                           m17_rx_busy(s_m17) ? "RECEIVING" : "searching", (double)m17_rx_freq_offset_hz(s_m17),
                           (unsigned long)st.syncs, (unsigned long)st.lsf_ok, (unsigned long)st.lsf_bad,
                           (unsigned long)st.stream_frames, (unsigned long)st.lich_ok, (unsigned long)st.lich_bad,
                           (unsigned long)st.packet_frames, (unsigned long)st.packets_ok, (unsigned long)st.packets_bad,
                           (unsigned long)sonde_iq_take_overruns(&s_siq));
            }
            if (g_usb_audio) {
                uint32_t iu, io, au, ao; bool ion, aon;
                usb_audio_stats(&iu, &io, &au, &ao, &ion, &aon);
                rtt_printf("usb audio: I/Q %s (under %lu over %lu), audio %s (under %lu over %lu)\n", ion ? "streaming" : "idle",
                           (unsigned long)iu, (unsigned long)io, aon ? "streaming" : "idle", (unsigned long)au, (unsigned long)ao);
            }
            static uint32_t nb;
            if ((nb++ % 12) == 0) rtt_printf("battery: raw %u (%lu mV)\n", battery_adc_read(), (unsigned long)battery_mv(battery_adc_read()));
        }
        /* nothing left this pass: sleep the core until the next interrupt (SysTick at 1 kHz at the latest; the SAI DMA,
         * USB, touch and encoder lines earlier). DMA and peripherals keep running in Sleep, so audio and the decoders are
         * not affected; the loop used to spin flat out. (From GALENA SDR by Selenium2106.) */
        __WFI();
    }
}
