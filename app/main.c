/* main.c — Malahit open firmware, milestone 1: SSB receiver + FT8/FT4 decoder.
 *
 * Bench build: tunes 14.074 MHz USB, plays audio on the speaker, decodes FT8
 * and logs to SEGGER RTT (ST-Link + OpenOCD) and to the USB serial port.
 * Hold the volume-encoder button at power-on for USB DFU (as stock).
 * Clock bootstrap: press the encoder button exactly at the top of a UTC minute
 * (watch a synced phone clock); FT8 DT time-sync then fine-tunes it.
 */
#include "hal.h"
#include "rtt.h"
#include "msi001.h"
#include "codec_nau88c22.h"
#include "frontend.h"
#include "rx_chain.h"
#include "audio_out.h"
#include "ftx_rx.h"
#include "ft8_timesync.h"
#include "utc_clock.h"
#include "ili9488.h"
#include "ft6x36.h"
#include "gfx.h"
#include "spectrum.h"
#include "screen_bench.h"
#include "spec_fft.h"
#include "console.h"
#include <stdio.h>

#ifndef FW_GIT_REV
#define FW_GIT_REV "unknown"
#endif

#include <math.h>
#include <string.h>

#define IF_SHIFT_HZ 12000u            /* dial sits 12 kHz above the tuner LO (away from DC) */

static rx_t   s_rx;
static aout_t s_aout;
static volatile bool s_running;

/* decoder audio ring (16 kHz float) with time stamp of the newest sample */
#define DRING 32768u
__attribute__((section(".axisram"))) static float s_dring[DRING];
static volatile uint32_t s_dw;                       /* total samples written (wraps) */
static volatile int64_t  s_dw_utc;                   /* UTC ms at the end of the last block */
static volatile uint32_t s_dw_seq;

/* panorama snapshot: ISR copies SPEC_FFT_N IQ frames when the main loop asks */
static int16_t s_snap[SPEC_FFT_N * 2];
static volatile bool s_snap_req, s_snap_ready;
__attribute__((section(".axisram"))) static spec_t s_spec;
static uint32_t s_dial_hz;

/* stats */
static volatile uint32_t s_isr_cycles, s_isr_blocks;
static volatile float    s_iq_peak;

/* raw IQ statistics per channel ([0] = I = right slot, [1] = Q = left slot), reset every report */
typedef struct { int32_t mn[2], mx[2]; int64_t sum[2]; uint64_t sq[2]; uint32_t n, full; } iqstat_t;
static iqstat_t s_iqs = { { 32767, 32767 }, { -32768, -32768 }, { 0, 0 }, { 0, 0 }, 0, 0 };

/* audio diagnostics: peak of what goes to the codec; 1 kHz test tone (160 samples at 160 kHz) */
static volatile int32_t s_out_peak;
static volatile bool    s_tone;
static int16_t s_tone_tab[160];
static uint32_t s_tone_ph;

void app_tick_1khz(void) { utc_tick_1khz(); }

void app_sai_block(const int16_t *iq, int16_t *out, uint32_t frames)
{
    uint32_t c0 = DWT->CYCCNT;
    float audio[SAI_FRAMES / RX_DECIM + 4];
    size_t n = rx_process(&s_rx, iq, frames, audio, sizeof audio / sizeof audio[0]);

    int16_t pk = 0;
    for (uint32_t i = 0; i < frames * 2; i += 16) { int16_t v = iq[i] < 0 ? -iq[i] : iq[i]; if (v > pk) pk = v; }
    if (pk / 32768.0f > s_iq_peak) s_iq_peak = pk / 32768.0f;

    for (uint32_t i = 0; i < frames; ++i) {
        const int32_t v[2] = { iq[2 * i + 1], iq[2 * i] };     /* I (R), Q (L) */
        for (int c = 0; c < 2; ++c) {
            if (v[c] < s_iqs.mn[c]) s_iqs.mn[c] = v[c];
            if (v[c] > s_iqs.mx[c]) s_iqs.mx[c] = v[c];
            s_iqs.sum[c] += v[c];
            s_iqs.sq[c]  += (uint64_t)(v[c] * v[c]);
            if (v[c] >= 32767 || v[c] <= -32767) s_iqs.full++;
        }
    }
    s_iqs.n += frames;

    uint32_t w = s_dw;
    for (size_t i = 0; i < n; ++i) s_dring[(w + i) % DRING] = audio[i];
    s_dw_seq++;
    s_dw = w + (uint32_t)n;
    s_dw_utc = utc_now_ms();
    s_dw_seq++;

    if (s_snap_req && !s_snap_ready) {
        memcpy(s_snap, iq, sizeof s_snap);              /* frames >= SPEC_FFT_N */
        s_snap_req = false; s_snap_ready = true;
    }

    aout_push(&s_aout, audio, n);
    aout_render(&s_aout, out, frames);
    if (s_tone)
        for (uint32_t i = 0; i < frames; ++i) {
            out[2 * i] = out[2 * i + 1] = s_tone_tab[s_tone_ph];
            if (++s_tone_ph == 160) s_tone_ph = 0;
        }
    int32_t op = s_out_peak;
    for (uint32_t i = 0; i < frames * 2; i += 4) { int32_t v = out[i] < 0 ? -out[i] : out[i]; if (v > op) op = v; }
    s_out_peak = op;

    s_isr_cycles += DWT->CYCCNT - c0;
    s_isr_blocks++;
}

static rx_mode_t s_mode = RX_MODE_AM;
static const char *mode_name(rx_mode_t m) { return m == RX_MODE_LSB ? "LSB" : m == RX_MODE_AM ? "AM" : m == RX_MODE_CW ? "CW" : "USB"; }

static void set_mode(rx_mode_t mode)
{
    static rx_t staging;                         /* filter design outside the ISR */
    rx_set_mode(&staging, mode, 100.0f, 3200.0f);
    NVIC_DisableIRQ(DMA2_Stream5_IRQn);
    rx_copy_mode(&s_rx, &staging);
    NVIC_EnableIRQ(DMA2_Stream5_IRQn);
    s_mode = mode;
}

static int s_zoom = 1;
static codec_out_t s_out = CODEC_OUT_SPK;
/* IF gain 30 dB: stock's default 40 clipped the codec ADC at 774 kHz on a small antenna
 * (bench 2026-12-12: 40 -> -6 dBFS rms, 1 % clipped; 30 -> -15 dBFS rms, no clipping).
 * Stock probably adjusts it automatically; not recovered yet. */
static msi001_gain_t s_gain = { .if_gain_db = 30 };
static uint8_t s_att_db;

static void tune(uint32_t dial_hz)
{
    if (dial_hz < 100000u) dial_hz = 100000u;
    if (dial_hz > 2000000000u) dial_hz = 2000000000u;
    uint32_t lo = dial_hz - IF_SHIFT_HZ;
    uint32_t real = msi001_tune(lo, &s_gain);
    fe_set_frequency(dial_hz);
    /* signal at dial appears at (dial - real_LO) in the IQ: shift exactly that */
    rx_set_shift(&s_rx, (float)(dial_hz - real));
    s_dial_hz = dial_hz;
    s_spec.marker_x = 240 + (int)lroundf((float)(dial_hz - real) / spec_fft_hz_per_col(s_zoom));
    if (s_spec.marker_x < 0 || s_spec.marker_x >= 480) s_spec.marker_x = -1;
}

/* Log level changes of every GPIO input pin (ports A-E), to find buttons on the
 * bench. Encoders (PC0-PC3) and the touch interrupt (PC8) change too often and
 * are left out. A change must be stable for two polls (40 ms) to be logged. */
static void input_watch(void)
{
    static GPIO_TypeDef *const P[5] = { GPIOA, GPIOB, GPIOC, GPIOD, GPIOE };
    static uint16_t last[5], cand[5];
    static bool init;
    for (int k = 0; k < 5; ++k) {
        uint32_t moder = P[k]->MODER, inmask = 0;
        for (int pin = 0; pin < 16; ++pin) if (((moder >> (2 * pin)) & 3u) == 0) inmask |= 1u << pin;
        if (k == 2) inmask &= ~0x010fu;
        uint16_t v = (uint16_t)(P[k]->IDR & inmask);
        if (!init) { last[k] = cand[k] = v; continue; }
        uint16_t ch = (uint16_t)((v ^ last[k]) & ~(v ^ cand[k]));       /* changed and same as last poll */
        cand[k] = v;
        for (int pin = 0; pin < 16; ++pin)
            if (ch & (1u << pin))
                rtt_printf("input: P%c%d -> %d\n", 'A' + k, pin, (v >> pin) & 1);
        last[k] = (uint16_t)((last[k] & ~ch) | (v & ch));
    }
    init = true;
}

static void on_decode(const ftx_decode_t *d, void *u)
{
    (void)u;
    int64_t t = d->slot_start_ms / 1000;
    int hh = (int)((t / 3600) % 24), mm = (int)((t / 60) % 60), ss = (int)(t % 60);
    char line[80];
    snprintf(line, sizeof line, "%02d%02d%02d %+3d %+4.1f %4.0f ~ %s", hh, mm, ss, (int)lroundf(d->snr_db), d->dt_s, d->freq_hz, d->text);
    rtt_printf("%s\n", line);
    screen_decode(line);
    ts_add_dt(d->dt_s);
}

int main(void)
{
    dfu_boot_check();                 /* stock: volume-encoder button held at power-on -> USB DFU */
    clock_init();
    mpu_cache_init();
    board_init();
    utc_init(0);
    rtt_printf("\nMalahit open firmware (milestone 1) %s - CPU %lu MHz, SAI Fs %lu Hz\n", FW_GIT_REV,
               (unsigned long)(clock_cpu_hz() / 1000000u), (unsigned long)HAL_SAI_FS_HZ);
    usb_init();
    rtt_printf("boot: DFU check read PA1 %s (0 = knob held)\n", dfu_boot_pa1_reads());

    lcd_bus_init();
    ili9488_init();
    lcd_backlight(50);                       /* stock power-on value (CCR3 639/1279) */
    gfx_init();
    screen_init();
    spec_init(&s_spec);
    spec_fft_init();
    touch_bus_init();
    uint8_t tid = ft6x36_init();
    rtt_printf("touch controller: %s (id 0x%02x)\n", tid ? "FT6x36 found" : "NOT FOUND", tid);

    fe_init();
    fe_set_attenuator_db(0);
    fe_preamp(false);
    msi001_init();

    for (int i = 0; i < 160; ++i) s_tone_tab[i] = (int16_t)(16384.0f * sinf(6.2831853f * (float)i / 160.0f));
    rx_init(&s_rx);
    aout_init(&s_aout);
    set_mode(RX_MODE_AM);
    tune(774000u);                    /* owner's choice: 774 kHz AM broadcast */
    rtt_printf("tune dial %lu Hz (LO %lu Hz below)\n", (unsigned long)s_dial_hz, (unsigned long)IF_SHIFT_HZ);
    screen_freq(s_dial_hz);
    static const uint32_t STEPS[] = { 10, 100, 1000, 10000, 100000 };
    unsigned step_i = 1;
    screen_mode_step(mode_name(s_mode), STEPS[step_i]);
    /* Both knobs turned the wrong way on the owner's radio (bench 2026-12-12) with the
     * stock table un-reversed; stock has per-knob HARD-menu "EN reverse" flags
     * (0x2001f034) whose default is not recovered yet. */
    input_init(true, true);

    sai_dma_start();                  /* stock order: DMA + SAI first (MCLK running) ... */
    board_delay_ms(10);
    codec_init();                     /* ... then the codec */
    board_delay_ms(300);
    int vol = 0x30;
    codec_set_volume((uint8_t)vol);
    codec_set_output(s_out);          /* stock selector 0x08008ffc; default not recovered */
    board_speaker(true);
    s_running = true;

    ts_init();
    if (!ftx_rx_start(FTX_RX_FT8, RX_FS_OUT, 200.0f, 3000.0f)) rtt_printf("FT8 start failed (heap)\n");

    uint32_t rd = 0, last_report = 0, last_spec = 0, last_clock = 0, last_touch = 0, last_input = 0;
    bool was_down = false, status_dirty = true, pwr_prev = input_power_button();
    touch_t tp = {0};
    button_t btn = {0}, btn_vol = {0};
    char touch_txt[16] = "-";
    static float buf[1024];
    for (;;) {
        /* drain decoder ring */
        uint32_t seq, w; int64_t w_utc;
        do { seq = s_dw_seq; w = s_dw; w_utc = s_dw_utc; } while (seq != s_dw_seq || (seq & 1u));
        if (w - rd > DRING) rd = w - DRING;                  /* overrun: skip ahead */
        uint32_t avail = w - rd;
        if (avail) {
            uint32_t n = avail > 1024 ? 1024 : avail;
            for (uint32_t i = 0; i < n; ++i) buf[i] = s_dring[(rd + i) % DRING];
            int64_t t0 = w_utc - (int64_t)(w - rd) * 1000 / RX_FS_OUT;
            ftx_rx_push(buf, n, t0);
            rd += n;
        }
        if (ftx_rx_decode_pending()) {
            uint32_t c0 = board_millis();
            int k = ftx_rx_decode(on_decode, NULL, -24.0f);
            int32_t corr = ts_end_slot();
            rtt_printf("-- %d decodes in %lu ms, time sync %s, correction %+ld ms\n", k,
                       (unsigned long)(board_millis() - c0),
                       ts_state() == TS_LOCKED ? "LOCKED" : ts_state() == TS_ACQUIRING ? "acquiring" : "unsynced",
                       (long)corr);
        }

        /* display: panorama ~10 fps, clock 4 Hz, touch 50 Hz */
        uint32_t now_ms = board_millis();
        if (s_snap_ready) {
            static float cols[SPEC_COLS];
            spec_fft_columns(s_snap, s_rx.iq_swap, s_rx.q_invert, s_zoom, cols);
            s_snap_ready = false;
            spec_push(&s_spec, cols);
        }
        if (now_ms - last_spec >= 100) { last_spec = now_ms; screen_spectrum(&s_spec); s_snap_req = true; }
        if (now_ms - last_clock >= 250) {
            last_clock = now_ms;
            screen_clock(utc_now_ms(), (int)ts_state());
            __disable_irq(); float lvl = rx_take_level_db(&s_rx); __enable_irq();
            screen_smeter(lvl);
        }

        /* radio commands from the USB console (gain/att/lna/mixer/tune) */
        int rc; int32_t ra, ra2;
        if (usb_take_request(&rc, &ra, &ra2)) {
            switch (rc) {
            case CMD_GAIN:  s_gain.if_gain_db = (uint8_t)ra; tune(s_dial_hz); break;
            case CMD_LNA:   s_gain.lna_reduce = ra != 0;     tune(s_dial_hz); break;
            case CMD_MIXER: s_gain.mixer_reduce = ra != 0;   tune(s_dial_hz); break;
            case CMD_ATT:   s_att_db = (uint8_t)ra; fe_set_attenuator_db(s_att_db); break;
            case CMD_TUNE:  tune((uint32_t)ra * 1000u); screen_freq(s_dial_hz); break;
            case CMD_TONE:  s_tone = ra != 0; rtt_printf("tone %s (1 kHz, -6 dBFS)\n", ra ? "on" : "off"); break;
            case CMD_SPK:   board_speaker(ra != 0); rtt_printf("PE1 speaker enable %s\n", ra ? "high" : "low"); break;
            case CMD_CODEC: codec_write((uint8_t)ra, (uint16_t)ra2); rtt_printf("codec R%ld = 0x%03lx\n", (long)ra, (long)ra2); break;
            case CMD_UTC: {                     /* keep the date, nearest day to now */
                const int64_t DAY = 86400000;
                int64_t now = utc_now_ms(), t = now - now % DAY + ra;
                if (t - now >  DAY / 2) t -= DAY;
                if (now - t >  DAY / 2) t += DAY;
                if (t < 0) t += DAY;                /* clock had no date yet */
                utc_set_ms(t);
                rtt_printf("clock set from host (was %+ld ms off)\n", (long)(now - t)); break; }
            case CMD_PRESEL: fe_force_lf((uint8_t)ra); rtt_printf("preselector forced to 0x%02lx\n", (long)ra); break;
            case CMD_MODE:
                set_mode(ra == 0 ? RX_MODE_AM : ra == 1 ? RX_MODE_USB : RX_MODE_LSB);
                screen_mode_step(mode_name(s_mode), STEPS[step_i]);
                rtt_printf("mode %s\n", mode_name(s_mode)); break;
            case CMD_PREAMP: fe_preamp(ra != 0); rtt_printf("preamp %s\n", ra ? "on" : "off"); break;
            case CMD_OUT:   s_out = (codec_out_t)ra; codec_set_output(s_out); rtt_printf("audio output: %s\n", ra == 0 ? "headphones" : ra == 1 ? "speaker" : "both"); break;
            default: break;
            }
            if (rc == CMD_TONE || rc == CMD_SPK || rc == CMD_CODEC || rc == CMD_OUT || rc == CMD_PREAMP || rc == CMD_MODE || rc == CMD_UTC || rc == CMD_PRESEL) rtt_printf("> ");
            else rtt_printf("set: dial %lu Hz, IF gain %u dB, LNA reduce %s, mixer reduce %s, att %u dB\n> ",
                       (unsigned long)s_dial_hz, s_gain.if_gain_db, s_gain.lna_reduce ? "on" : "off",
                       s_gain.mixer_reduce ? "on" : "off", s_att_db);
        }

        /* encoders + button (20 ms) */
        if (now_ms - last_input >= 20) {
            last_input = now_ms;
            input_watch();
            int32_t d = input_take(&g_enc_tune);
            if (d) {
                int32_t mult = (d > 2 || d < -2) ? 10 : 1;          /* simple acceleration */
                int64_t f = (int64_t)s_dial_hz + (int64_t)d * mult * (int64_t)STEPS[step_i];
                f -= f % (int64_t)STEPS[step_i];                    /* snap to the step grid */
                tune((uint32_t)(f < 0 ? 0 : f));
                screen_freq(s_dial_hz);
            }
            int32_t v = input_take(&g_enc_vol);
            if (v) {
                vol += v; if (vol < 0) vol = 0; if (vol > 63) vol = 63;
                codec_set_volume((uint8_t)vol);
                status_dirty = true;
            }
            /* knob buttons: ADC ladder on PA1, stock codes (bench 2026-12-12):
             * 1 = tuning knob, 2 = volume knob, 3 = both. While both are down, the
             * single-knob events of that press are suppressed (stock: both = settings
             * reset, not implemented). */
            uint16_t kadc = knob_adc_read();
            int kc = knob_code(kadc);
            static int kc_prev;
            static bool both_seen;
            if (kc != kc_prev) { rtt_printf("knob: adc %u -> code %d\n", kadc, kc); kc_prev = kc; }
            if (kc == 3) both_seen = true;
            btn_event_t ev  = btn_update(&btn, kc == 1, now_ms);           /* tuning knob */
            btn_event_t evv = btn_update(&btn_vol, kc == 2, now_ms);       /* volume knob */
            if (both_seen) { ev = evv = BTN_NONE; if (kc == 0 && !btn.stable && !btn_vol.stable) both_seen = false; }
            if (evv == BTN_SHORT) {                                 /* cycle audio output */
                s_out = (codec_out_t)((s_out + 2) % 3);             /* SPK -> HP -> BOTH -> SPK */
                codec_set_output(s_out);
                rtt_printf("audio output: %s\n", s_out == CODEC_OUT_HP ? "headphones" : s_out == CODEC_OUT_SPK ? "speaker" : "both");
            }
            if (ev == BTN_SHORT) {                                  /* cycle tuning step */
                step_i = (step_i + 1) % (sizeof STEPS / sizeof STEPS[0]);
                screen_mode_step(mode_name(s_mode), STEPS[step_i]);
            } else if (ev == BTN_LONG) {                            /* AM -> USB -> LSB -> AM */
                set_mode(s_mode == RX_MODE_AM ? RX_MODE_USB : s_mode == RX_MODE_USB ? RX_MODE_LSB : RX_MODE_AM);
                screen_mode_step(mode_name(s_mode), STEPS[step_i]);
                rtt_printf("mode %s\n", mode_name(s_mode));
            }
            bool pwr = input_power_button();
            if (pwr != pwr_prev) { rtt_printf("power button (PC13) level %d\n", pwr); pwr_prev = pwr; }
        }

        /* touch (20 ms): stock tap grammar */
        if (tid && now_ms - last_touch >= 20) {
            last_touch = now_ms;
            /* a release counts only after 3 empty polls (60 ms), so a dropped
             * poll during a held touch is not read as a second tap */
            static int up_polls;
            bool raw = ft6x36_poll(&tp);
            up_polls = raw ? 0 : up_polls + 1;
            bool down = raw || (was_down && up_polls < 3);
            if (raw && !was_down) {
                screen_hit_t h = screen_hit(tp.x, tp.y);
                rtt_printf("touch %d,%d -> %s\n", tp.x, tp.y, h == HIT_SMETER ? "S-meter: clear decodes" :
                           h == HIT_SPECTRUM ? "spectrum: zoom" : h == HIT_CLOCK ? "clock: snap to minute" :
                           h == HIT_TEXT ? "decode area (no action)" : "no action");
                switch (h) {
                case HIT_SMETER: screen_clear_decodes(); break;                 /* stock: S-meter tap clears */
                case HIT_SPECTRUM:                                              /* stock: cycle 1x/2x/4x */
                    s_zoom = s_zoom == 4 ? 1 : s_zoom * 2;
                    tune(s_dial_hz);                                            /* recompute marker */
                    rtt_printf("zoom x%d\n", s_zoom);
                    break;
                case HIT_CLOCK: {
                    int64_t now = utc_now_ms(), m = (now + 30000) / 60000 * 60000;
                    utc_set_ms(m);
                    rtt_printf("clock set to top of minute (was %+ld ms off grid)\n", (long)(now - m));
                    break; }
                default: break;
                }
            }
            if (raw) snprintf(touch_txt, sizeof touch_txt, "%d,%d", tp.x, tp.y);
            if (down != was_down || down) status_dirty = true;
            was_down = down;
        }
        if (status_dirty) {
            char st[64];
            snprintf(st, sizeof st, "ZOOM x%d  VOL %d  %s  touch %s", s_zoom, vol, tid ? "" : "(no touch)", was_down ? touch_txt : "-");
            screen_status(st);
            status_dirty = false;
        }

        if (board_millis() - last_report >= 5000) {
            last_report = board_millis();
            uint32_t blocks = s_isr_blocks; uint32_t cyc = s_isr_cycles;
            s_isr_blocks = 0; s_isr_cycles = 0;
            float load = blocks ? (float)cyc / blocks / ((float)clock_cpu_hz() * SAI_FRAMES / HAL_SAI_FS_HZ) * 100.0f : 0.0f;
            int32_t opk = s_out_peak; s_out_peak = 0;
            rtt_printf("stat: SAI blocks %lu (expect %lu), DSP load %.1f%%, IQ peak %.1f dBFS, AGC %.1f dB, audio out peak %.1f dBFS, underruns %lu\n",
                       (unsigned long)blocks, (unsigned long)(5u * HAL_SAI_FS_HZ / SAI_FRAMES), (double)load,
                       (double)(20.0f * log10f(s_iq_peak + 1e-6f)), (double)(20.0f * log10f(s_aout.agc_gain)),
                       (double)(20.0f * log10f((float)opk / 32768.0f + 1e-6f)), (unsigned long)s_aout.underruns);
            s_iq_peak = 0;

            __disable_irq();
            iqstat_t q = s_iqs;
            s_iqs = (iqstat_t){ { 32767, 32767 }, { -32768, -32768 }, { 0, 0 }, { 0, 0 }, 0, 0 };
            __enable_irq();
            if (q.n) {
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
        }
    }
}
